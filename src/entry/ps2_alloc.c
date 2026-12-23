// Small-block allocator for the PS2 (linked with --wrap=malloc,...).
//
// Loading a mission leaves ~165,000 blocks live, most of them a few bytes
// (hash set entries, links, strings). newlib's malloc rounds every block up
// to its minimum chunk and adds a header, which cost ~3 MB of the 32 MB.
// Requests up to kMaxSmall bytes are served from 8 KB pages, one size class
// per page (8-byte steps up to kMaxFine) and without per-block headers.
// Everything larger goes to newlib.
//
// The classes from 256 bytes to 1 KB keep small blocks (palettes, texture
// records, strings, lists) from lying between the large ones: after six
// minutes of a mission 1.5 MB were free in 1049 pieces, the largest 53 KB
// (run 328). In a simulation of such a mission (16 runs) the largest piece
// left after a cache purge grew from 102 to 146 KB on average, with 551
// instead of 1546 pieces and 220 KB less free in total. Classes up to 4 KB
// gave 159 KB, but cost 790 KB.
//
// Alignment: slots of a class that is a multiple of 16 are 16-byte
// aligned; other classes are 8-byte aligned, which is all a type of that
// size can require.
#include <malloc.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <reent.h>

void *__real_malloc(size_t);
void *__real_calloc(size_t, size_t);
void *__real_realloc(void *, size_t);
void __real_free(void *);
size_t __real_malloc_usable_size(void *);
void __malloc_lock(struct _reent *);
void __malloc_unlock(struct _reent *);

#define kPageShift 13
#define kPageSize (1u << kPageShift)
#define kMaxSmall 1024
#define kMaxFine 256
#define kFineClasses (kMaxFine / 8)
#define kMedClasses 9
#define kClasses (kFineClasses + kMedClasses)
#define kRamPages ((32u << 20) >> kPageShift)   // pages covering EE main RAM

// Multiples of 16 of which 25, 21, 18, 16, 14, 12, 10, 9 and 8 fit a page.
static const uint16_t g_medSize[kMedClasses] = { 320, 384, 448, 512, 576, 672, 816, 896, 1024 };
static uint8_t g_medClass[kMaxSmall / 16];   // by (bytes - 1) / 16; set on first use

typedef struct sPage
{
   void *freeList;       // free slots
   uint16_t used;        // slots in use
   uint8_t cls;          // class index + 1 (0: not a slab page)
   uint8_t inPartial;
   uint16_t next;        // next page of the class with free slots (0: none);
   uint16_t prev;        // for an empty page: links in the free page list
   uint16_t chunk;       // first page of the chunk this page belongs to
   uint8_t chunkPages;   // on the first page: pages in the chunk
   uint8_t chunkFree;    // on the first page: pages of the chunk now empty
} sPage;

// Pages come from newlib in chunks of kChunkPages.  One memalign per page
// left the slop of every aligned allocation and an 8 KB hole for every page
// given back all over the heap; after a mission load 3 MB were free but not
// 300 KB in one piece (the in-game menu's SIM.PCX failed, 2026-12-18).
// Empty pages go to a free list and are reused by any class; a chunk goes
// back to newlib once all its pages are empty.
#define kChunkPages 32
// A heap without room for one gives smaller chunks. Not the largest it has:
// that piece is what the next texture or sound needs.
static const uint8_t g_chunkPages[] = { kChunkPages, 4, 1 };
static uint16_t g_freePages;   // head of the free page list (0: none)
static unsigned g_freePageCount;

static sPage g_pages[kRamPages];
static uint16_t g_partial[kClasses];   // head page per class (0: none)
static unsigned g_slabPages, g_slabUsedBytes;

static inline unsigned page_of(const void *p) { return ((uintptr_t)p & 0x01FFFFFFu) >> kPageShift; }
static inline unsigned class_size(unsigned cls)
{
   return cls < kFineClasses ? (cls + 1) * 8 : g_medSize[cls - kFineClasses];
}

// The class of a request of n <= kMaxSmall bytes.
static inline unsigned class_of(size_t n)
{
   if (n <= kMaxFine)
      return n ? (unsigned)((n - 1) >> 3) : 0;
   if (!g_medClass[kMaxSmall / 16 - 1])
   {
      unsigned i, c = 0;
      for (i = kMaxFine / 16; i < kMaxSmall / 16; i++)
      {
         if ((i + 1) * 16 > g_medSize[c]) c++;
         g_medClass[i] = (uint8_t)(kFineClasses + c);
      }
   }
   return g_medClass[(n - 1) >> 4];
}

static void partial_push(unsigned cls, unsigned pg)
{
   sPage *p = &g_pages[pg];
   p->prev = 0;
   p->next = g_partial[cls];
   if (p->next) g_pages[p->next].prev = (uint16_t)pg;
   g_partial[cls] = (uint16_t)pg;
   p->inPartial = 1;
}

static void partial_remove(unsigned cls, unsigned pg)
{
   sPage *p = &g_pages[pg];
   if (p->prev) g_pages[p->prev].next = p->next;
   else g_partial[cls] = p->next;
   if (p->next) g_pages[p->next].prev = p->prev;
   p->next = p->prev = 0;
   p->inPartial = 0;
}

static void free_page_push(unsigned pg)
{
   sPage *p = &g_pages[pg];
   p->prev = 0;
   p->next = g_freePages;
   if (p->next) g_pages[p->next].prev = (uint16_t)pg;
   g_freePages = (uint16_t)pg;
   g_freePageCount++;
}

static void free_page_remove(unsigned pg)
{
   sPage *p = &g_pages[pg];
   if (p->prev) g_pages[p->prev].next = p->next;
   else g_freePages = p->next;
   if (p->next) g_pages[p->next].prev = p->prev;
   p->next = p->prev = 0;
   g_freePageCount--;
}

// An empty page: take it from the free list, or get a new chunk.
static uint8_t *page_get(void)
{
   unsigned pg = g_freePages, i, n = 0;
   uint8_t *mem = 0;
   if (!pg)
   {
      for (i = 0; !mem && i < sizeof(g_chunkPages); i++)
      {
         n = g_chunkPages[i];
         mem = (uint8_t *)memalign(kPageSize, (size_t)n * kPageSize);
      }
      if (!mem) return 0;
      pg = page_of(mem);
      if (!pg) { __real_free(mem); return 0; }   // page 0 is the "none" marker
      g_pages[pg].chunkPages = (uint8_t)n;
      g_pages[pg].chunkFree = (uint8_t)n;
      for (i = 0; i < n; i++)
      {
         g_pages[pg + i].chunk = (uint16_t)pg;
         g_pages[pg + i].cls = 0;
         free_page_push(pg + i);
      }
      pg = g_freePages;
   }
   free_page_remove(pg);
   g_pages[g_pages[pg].chunk].chunkFree--;
   return (uint8_t *)(uintptr_t)(pg << kPageShift);
}

// A page became empty: back to the free list; a fully empty chunk goes
// back to newlib.
static void page_put(unsigned pg)
{
   const unsigned base = g_pages[pg].chunk;
   sPage *b = &g_pages[base];
   unsigned i;
   free_page_push(pg);
   if (++b->chunkFree < b->chunkPages)
      return;
   for (i = 0; i < b->chunkPages; i++)
      free_page_remove(base + i);
   __real_free((void *)(uintptr_t)(base << kPageShift));
}

static void *slab_alloc(size_t n)
{
   const unsigned cls = class_of(n);
   const unsigned size = class_size(cls);
   unsigned pg = g_partial[cls];
   sPage *p;
   void *slot;

   if (!pg)
   {
      // New page: thread its slots into a free list.
      uint8_t *mem = page_get();
      unsigned count, i;
      if (!mem) return 0;
      pg = page_of(mem);
      p = &g_pages[pg];
      count = kPageSize / size;
      for (i = 0; i < count - 1; i++)
         *(void **)(mem + i * size) = mem + (i + 1) * size;
      *(void **)(mem + (count - 1) * size) = 0;
      p->freeList = mem;
      p->used = 0;
      p->cls = (uint8_t)(cls + 1);
      partial_push(cls, pg);
      g_slabPages++;
   }

   p = &g_pages[pg];
   slot = p->freeList;
   p->freeList = *(void **)slot;
   p->used++;
   if (!p->freeList)
      partial_remove(cls, pg);
   g_slabUsedBytes += size;
   return slot;
}

static void slab_free(void *ptr, unsigned pg)
{
   sPage *p = &g_pages[pg];
   const unsigned cls = p->cls - 1u;
   *(void **)ptr = p->freeList;
   p->freeList = ptr;
   p->used--;
   g_slabUsedBytes -= class_size(cls);
   if (!p->inPartial)
      partial_push(cls, pg);
   else if (!p->used && g_partial[cls] != pg)
   {
      // Empty and not the class's current page: give it back.
      partial_remove(cls, pg);
      p->cls = 0;
      p->freeList = 0;
      g_slabPages--;
      page_put(pg);
   }
}

static inline unsigned slab_page(const void *ptr)
{
   unsigned pg;
   if (!ptr || (uintptr_t)ptr >= 0x02000000u) return 0;
   pg = page_of(ptr);
   return g_pages[pg].cls ? pg : 0;
}

// TEMP: leak finder (!leakcls N, ps2_cmdchan.cpp). While it is on, every
// slab block of the size class of N bytes is remembered with the code that
// allocated it until it is freed; the census lists the callers that hold
// the most. operator new passes its own caller (Ps2MallocFrom).
#define kLeakSlots 8192u
typedef struct { void *p, *ra; } sLeak;
static sLeak *g_leak;   // 64 KB, only while the finder is on
static unsigned g_leakCls = 0xffffffffu, g_leakLive, g_leakDropped;

static inline unsigned leak_hash(const void *p)
{
   return ((unsigned)((uintptr_t)p >> 3) * 2654435761u) >> 19;   // 13 bits
}

static void leak_add(void *p, void *ra)
{
   unsigned i = leak_hash(p);
   if (g_leakLive >= kLeakSlots * 3u / 4u) { g_leakDropped++; return; }
   while (g_leak[i].p) i = (i + 1u) & (kLeakSlots - 1u);
   g_leak[i].p = p;
   g_leak[i].ra = ra;
   g_leakLive++;
}

static void leak_remove(void *p)
{
   unsigned i = leak_hash(p), j, k;
   while (g_leak[i].p != p)
   {
      if (!g_leak[i].p) return;   // allocated before the finder was on
      i = (i + 1u) & (kLeakSlots - 1u);
   }
   g_leak[i].p = 0;
   g_leakLive--;
   // Linear probing: shift later entries of the cluster back.
   for (j = (i + 1u) & (kLeakSlots - 1u); g_leak[j].p; j = (j + 1u) & (kLeakSlots - 1u))
   {
      k = leak_hash(g_leak[j].p);
      if (i <= j ? (i < k && k <= j) : (i < k || k <= j)) continue;
      g_leak[i] = g_leak[j];
      g_leak[j].p = 0;
      i = j;
   }
}

// bytes: a block size of the class to watch; 0 turns the finder off.
void Ps2LeakSetClass(unsigned bytes)
{
   __malloc_lock(_REENT);
   g_leakCls = 0xffffffffu;
   if (bytes && bytes <= kMaxSmall && !g_leak)
      g_leak = (sLeak *)__real_malloc(kLeakSlots * sizeof(sLeak));
   if (g_leak)
   {
      memset(g_leak, 0, kLeakSlots * sizeof(sLeak));
      if (bytes && bytes <= kMaxSmall)
         g_leakCls = class_of(bytes);
      else
      {
         __real_free(g_leak);
         g_leak = 0;
      }
   }
   g_leakLive = g_leakDropped = 0;
   __malloc_unlock(_REENT);
   printf("[mem] leak finder %s (class %u bytes)\n", g_leakCls != 0xffffffffu ? "on" : "off",
          g_leakCls != 0xffffffffu ? class_size(g_leakCls) : 0u);
}

static void leak_report(void)
{
   enum { kTop = 64 };
   void *ra[kTop];
   unsigned n[kTop], used = 0, i, k, other = 0;
   if (g_leakCls == 0xffffffffu) return;
   for (i = 0; i < kLeakSlots; ++i)
   {
      if (!g_leak[i].p) continue;
      for (k = 0; k < used && ra[k] != g_leak[i].ra; ++k) ;
      if (k == used)
      {
         if (used == kTop) { other++; continue; }
         ra[used] = g_leak[i].ra; n[used] = 0; used++;
      }
      n[k]++;
   }
   printf("[mem] leak cls=%u live=%u dropped=%u other=%u:", class_size(g_leakCls), g_leakLive,
          g_leakDropped, other);
   for (i = 0; i < 10 && i < used; ++i)
   {
      unsigned best = i;
      for (k = i + 1; k < used; ++k) if (n[k] > n[best]) best = k;
      { void *t = ra[i]; unsigned c = n[i]; ra[i] = ra[best]; n[i] = n[best]; ra[best] = t; n[best] = c; }
      printf(" %p:%u", ra[i], n[i]);
   }
   printf("\n");
}

// Out of heap: let the renderer drop its optional buffers and retry; then
// release unused cached resources (namedres, defresm.cpp) and retry. In a
// mission the heap swings between 17.6 and 18 MB of ~20 MB, and a peak made
// a 4 KB lightmap allocation fail (crash in porthw.c init_texture).
void Ps2LowMemory(void);
unsigned long Ps2PurgeResourceCache(unsigned long nBytes);

static int g_inLowMemory;

static int low_memory(size_t n, int round)
{
   int ok = 0;
   if (g_inLowMemory) return 0;
   g_inLowMemory = 1;
   if (round == 0) { Ps2LowMemory(); ok = 1; }
   else ok = Ps2PurgeResourceCache((unsigned long)n + (256u << 10)) != 0;
   g_inLowMemory = 0;
   return ok;
}

static void *big_malloc(size_t n, void *ra)
{
   void *p = __real_malloc(n);
   int round;
   for (round = 0; !p && n && round < 2; ++round)
      if (low_memory(n, round)) p = __real_malloc(n);
   if (n >= (128u << 10))   // TEMP: who holds the big blocks ([mem] census)
      printf("[mem] big %u at %p from %p\n", (unsigned)n, p, ra);
   return p;
}

static void *malloc_from(size_t n, void *ra)
{
   void *p;
   if (n > kMaxSmall) return big_malloc(n, ra);
   __malloc_lock(_REENT);
   p = slab_alloc(n);
   if (p && class_of(n) == g_leakCls) leak_add(p, ra);
   __malloc_unlock(_REENT);
   return p ? p : big_malloc(n, ra);
}

void *__wrap_malloc(size_t n)
{
   return malloc_from(n, __builtin_return_address(0));
}

// operator new (ps2_cmdchan.cpp) passes the code that called it.
void *Ps2MallocFrom(size_t n, void *ra)
{
   return malloc_from(n, ra);
}

void *__wrap_calloc(size_t a, size_t b)
{
   const size_t n = a * b;
   void *p;
   if (b && n / b != a) return 0;
   if (n > kMaxSmall)
   {
      p = __real_calloc(a, b);
      int round;
      for (round = 0; !p && round < 2; ++round)
         if (low_memory(n, round)) p = __real_calloc(a, b);
      return p;
   }
   p = malloc_from(n, __builtin_return_address(0));
   if (p) memset(p, 0, n);
   return p;
}

void __wrap_free(void *ptr)
{
   unsigned pg;
   if (!ptr) return;
   __malloc_lock(_REENT);
   pg = slab_page(ptr);
   if (pg)
   {
      if (g_pages[pg].cls - 1u == g_leakCls) leak_remove(ptr);
      slab_free(ptr, pg);
      __malloc_unlock(_REENT);
      return;
   }
   __malloc_unlock(_REENT);
   __real_free(ptr);
}

size_t __wrap_malloc_usable_size(void *ptr)
{
   const unsigned pg = slab_page(ptr);
   return pg ? class_size(g_pages[pg].cls - 1u) : __real_malloc_usable_size(ptr);
}

void *__wrap_realloc(void *ptr, size_t n)
{
   unsigned pg;
   size_t old;
   void *q;
   if (!ptr) return __wrap_malloc(n);
   if (!n) { __wrap_free(ptr); return 0; }
   pg = slab_page(ptr);
   if (!pg)
   {
      q = __real_realloc(ptr, n);
      int round;
      for (round = 0; !q && n && round < 2; ++round)
         if (low_memory(n, round)) q = __real_realloc(ptr, n);
      return q;
   }
   old = class_size(g_pages[pg].cls - 1u);
   if (n <= old && class_of(n) == g_pages[pg].cls - 1u) return ptr;   // same class
   q = malloc_from(n, __builtin_return_address(0));
   if (!q) return n <= old ? ptr : 0;   // no room for a smaller copy: keep it
   memcpy(q, ptr, old < n ? old : n);
   __wrap_free(ptr);
   return q;
}

void Ps2AllocStats(unsigned *pages, unsigned *usedBytes)
{
   if (pages) *pages = g_slabPages + (g_freePageCount << 16);   // TEMP: free pages in the high half
   if (usedBytes) *usedBytes = g_slabUsedBytes;
}

// TEMP: [mem] census every 10 s (perf_report, gs_backend.c). newlib's heap
// is walked chunk by chunk (mallocr.c: prev_size, size with the
// predecessor's in-use flag in bit 0; 4-byte sizes, 16-byte aligned user
// data), then the slab classes with their change since the last census,
// the resource manager's loaded data by type and the sound objects.
extern char *__malloc_sbrk_base;
extern void *__malloc_av_[];
void Ps2ResCensus(void);
void Ps2SndCensus(void);
void Ps2FsReport(void);

static unsigned g_censusPrevUsed[kClasses];

// A slab chunk (memalign'ed pages): its first page is marked in g_pages.
static int slab_chunk_at(const void *mem)
{
   const unsigned pg = page_of((const char *)mem + kPageSize - 1u);   // the aligned start
   return pg && g_pages[pg].chunk == pg && g_pages[pg].chunkPages;
}

void Ps2MemCensus(void)
{
   static const unsigned kLim[6] = { 1024, 4096, 16384, 65536, 262144, 0xffffffffu };
   unsigned usedN[6] = { 0 }, usedB[6] = { 0 };
   unsigned freeB = 0, freeN = 0, largest = 0, second = 0, free64 = 0, topSize = 0, ok = 1;
   enum { kBig = 12 };
   char *bigAt[kBig];
   unsigned bigSz[kBig], nBig = 0;
   unsigned clsPages[kClasses] = { 0 }, clsUsed[kClasses] = { 0 };
   char *p, *top, *end;
   unsigned i, b, t0, t1;

   __asm__ volatile("mfc0 %0, $9" : "=r"(t0));
   __malloc_lock(_REENT);
   top = (char *)__malloc_av_[2];
   end = (char *)sbrk(0);
   p = __malloc_sbrk_base;
   if (!p || p == (char *)-1 || !top)
      ok = 0;
   else
   {
      while (((uintptr_t)p + 8) & 15) ++p;   // first chunk: user data 16-byte aligned
      while (p < top)
      {
         const unsigned sz = *(unsigned *)(p + 4) & ~3u;
         char *next = p + sz;
         if (sz < 16 || next > top) { ok = 0; break; }
         if (*(unsigned *)(next + 4) & 1u)
         {
            for (b = 0; sz > kLim[b]; ++b) ;
            usedN[b]++; usedB[b] += sz;
            if (sz >= (96u << 10) && !(g_pages[page_of(p + 8)].cls) && !slab_chunk_at(p + 8))
            {
               unsigned at = nBig < kBig ? nBig++ : kBig;
               if (at == kBig)   // replace the smallest kept
               {
                  unsigned m = 0, q;
                  for (q = 1; q < kBig; ++q) if (bigSz[q] < bigSz[m]) m = q;
                  if (bigSz[m] < sz) at = m;
               }
               if (at < kBig) { bigAt[at] = p + 8; bigSz[at] = sz; }
            }
         }
         else
         {
            freeN++; freeB += sz;
            if (sz >= 65536) free64++;
            if (sz > largest) { second = largest; largest = sz; }
            else if (sz > second) second = sz;
         }
         p = next;
      }
      if (top < end) topSize = *(unsigned *)(top + 4) & ~3u;
   }
   for (i = 1; i < kRamPages; ++i)
      if (g_pages[i].cls)
      {
         clsPages[g_pages[i].cls - 1u]++;
         clsUsed[g_pages[i].cls - 1u] += g_pages[i].used;
      }
   __malloc_unlock(_REENT);

   printf("[mem] heap walk=%s free=%uK in %u (>=64K: %u) largest=%uK second=%uK top=%uK end=%p\n",
          ok ? "ok" : "BROKEN", freeB >> 10, freeN, free64, largest >> 10, second >> 10, topSize >> 10, end);
   printf("[mem] used <1K %u/%uK <4K %u/%uK <16K %u/%uK <64K %u/%uK <256K %u/%uK big %u/%uK\n",
          usedN[0], usedB[0] >> 10, usedN[1], usedB[1] >> 10, usedN[2], usedB[2] >> 10,
          usedN[3], usedB[3] >> 10, usedN[4], usedB[4] >> 10, usedN[5], usedB[5] >> 10);
   printf("[mem] slab");
   for (i = 0; i < kClasses; ++i)
   {
      const int d = (int)clsUsed[i] - (int)g_censusPrevUsed[i];
      if (clsUsed[i] * class_size(i) >= (64u << 10) || d > 64 || d < -64 || (i >= kFineClasses && clsUsed[i]))
         printf(" %u:%u%+d", class_size(i), clsUsed[i], d);
      g_censusPrevUsed[i] = clsUsed[i];
   }
   printf(" freePages=%u\n", g_freePageCount);
   printf("[mem] biggest (not slab):");
   for (i = 0; i < nBig; ++i) printf(" %p:%uK", bigAt[i], bigSz[i] >> 10);
   printf("\n");
   leak_report();
   Ps2ResCensus();
   Ps2SndCensus();
   Ps2FsReport();
   __asm__ volatile("mfc0 %0, $9" : "=r"(t1));
   printf("[mem] census took %u us\n", (t1 - t0) / 295u);
}
