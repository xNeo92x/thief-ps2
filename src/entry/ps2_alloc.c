// Small-block allocator for the PS2 (linked with --wrap=malloc,...).
//
// Loading a mission leaves ~165,000 blocks live, most of them a few bytes
// (hash set entries, links, strings). newlib's malloc rounds every block up
// to its minimum chunk and adds a header, which cost ~3 MB of the 32 MB.
// Requests up to kMaxSmall bytes are served from 8 KB pages, one size class
// per page, in 8-byte steps and without per-block headers. Everything
// larger goes to newlib.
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
#define kMaxSmall 256
#define kClasses (kMaxSmall / 8)
#define kRamPages ((32u << 20) >> kPageShift)   // pages covering EE main RAM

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
static uint16_t g_freePages;   // head of the free page list (0: none)
static unsigned g_freePageCount;

static sPage g_pages[kRamPages];
static uint16_t g_partial[kClasses];   // head page per class (0: none)
static unsigned g_slabPages, g_slabUsedBytes;

static inline unsigned page_of(const void *p) { return ((uintptr_t)p & 0x01FFFFFFu) >> kPageShift; }
static inline unsigned class_size(unsigned cls) { return (cls + 1) * 8; }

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
   unsigned pg = g_freePages, i, n;
   uint8_t *mem;
   if (!pg)
   {
      n = kChunkPages;
      mem = (uint8_t *)memalign(kPageSize, (size_t)n * kPageSize);
      if (!mem) { n = 1; mem = (uint8_t *)memalign(kPageSize, kPageSize); }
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
   const unsigned cls = n ? (unsigned)((n - 1) >> 3) : 0;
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

static void *big_malloc(size_t n)
{
   void *p = __real_malloc(n);
   int round;
   for (round = 0; !p && n && round < 2; ++round)
      if (low_memory(n, round)) p = __real_malloc(n);
   return p;
}

void *__wrap_malloc(size_t n)
{
   void *p;
   if (n > kMaxSmall) return big_malloc(n);
   __malloc_lock(_REENT);
   p = slab_alloc(n);
   __malloc_unlock(_REENT);
   return p ? p : big_malloc(n);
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
   p = __wrap_malloc(n);
   if (p) memset(p, 0, n);
   return p;
}

void __wrap_free(void *ptr)
{
   unsigned pg;
   if (!ptr) return;
   __malloc_lock(_REENT);
   pg = slab_page(ptr);
   if (pg) { slab_free(ptr, pg); __malloc_unlock(_REENT); return; }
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
   if (n <= old && n > old - 8) return ptr;   // same class
   q = __wrap_malloc(n);
   if (!q) return 0;
   memcpy(q, ptr, old < n ? old : n);
   __wrap_free(ptr);
   return q;
}

void Ps2AllocStats(unsigned *pages, unsigned *usedBytes)
{
   if (pages) *pages = g_slabPages + (g_freePageCount << 16);   // TEMP: free pages in the high half
   if (usedBytes) *usedBytes = g_slabUsedBytes;
}
