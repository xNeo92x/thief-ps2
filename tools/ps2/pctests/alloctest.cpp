// PC test of src/entry/ps2_alloc.c on a simulated 32 MB heap whose "newlib"
// part has the layout of the real one (the census walks it).
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <random>
#include <set>
#include <vector>
#include <sys/mman.h>
typedef unsigned U;
extern "C" {
void *__wrap_malloc(size_t); void *__wrap_calloc(size_t, size_t); void *__wrap_realloc(void *, size_t); void __wrap_free(void *);
size_t __wrap_malloc_usable_size(void *);
void Ps2AllocStats(unsigned *, unsigned *); void Ps2LeakSetClass(unsigned); void Ps2MemCensus(void);
U T_class_bytes(size_t n); U T_max(void); U T_leak_live(void);
char *__malloc_sbrk_base; void *__malloc_av_[4];
}
static char *g_base, *g_top, *g_end; static std::set<std::pair<U, char *>> g_free; static long g_liveReal; static U g_minTop;
static U &F(char *p, int o) { return *(U *)(p + o); }
static U Sz(char *p) { return F(p, 4) & ~3u; }
static void HeapInit(size_t bytes)
{
   static char *map = 0;
   if (!map) { map = (char *)mmap((void *)0x00400000, 0x01C00000, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0); if (map != (char *)0x00400000) { puts("mmap"); exit(1); } }
   g_free.clear(); g_base = map + 8; g_top = g_base; g_end = map + bytes; g_liveReal = 0;
   F(g_top, 4) = (U)(g_end - g_top) | 1; __malloc_sbrk_base = map; __malloc_av_[2] = g_top;
}
static char *Take(U need)   // best fit, else from the top; returns a chunk of exactly need
{
   auto it = g_free.lower_bound({ need, 0 });
   if (it != g_free.end())
   {
      char *p = it->second; U s = it->first; g_free.erase(it);
      if (s - need >= 16) { char *r = p + need; F(r, 4) = (s - need) | 1; F(r + (s - need), 0) = s - need; g_free.insert({ s - need, r }); F(p, 4) = need | (F(p, 4) & 1); }
      else F(p + s, 4) |= 1;
      return p;
   }
   if (g_top + need + 16 > g_end) return 0;
   char *p = g_top; F(p, 4) = need | (F(p, 4) & 1); g_top += need; F(g_top, 4) = (U)(g_end - g_top) | 1; __malloc_av_[2] = g_top;
   return p;
}
static void Give(char *p)
{
   U s = Sz(p); char *n = p + s;
   if (!(F(p, 4) & 1)) { U q = F(p, 0); p -= q; g_free.erase({ q, p }); s += q; }
   if (n == g_top) { g_top = p; F(p, 4) = (U)(g_end - p) | 1; __malloc_av_[2] = g_top; return; }
   if (!(F(n + Sz(n), 4) & 1)) { g_free.erase({ Sz(n), n }); s += Sz(n); }
   F(p, 4) = s | (F(p, 4) & 1); F(p + s, 0) = s; F(p + s, 4) &= ~1u; g_free.insert({ s, p });
}
static U Need(size_t n) { U s = (U)((n + 4 + 15) & ~15u); return s < 16 ? 16 : s; }
extern "C" {
void *__real_malloc(size_t n) { if (n > 0x02000000) return 0; char *p = Take(Need(n)); if (!p) return 0; ++g_liveReal; return p + 8; }
void __real_free(void *q) { if (q) { --g_liveReal; Give((char *)q - 8); } }
size_t __real_malloc_usable_size(void *q) { return Sz((char *)q - 8) - 4; }
void *__real_calloc(size_t a, size_t b) { void *p = __real_malloc(a * b); if (p) memset(p, 0, a * b); return p; }
void *__real_realloc(void *q, size_t n) { size_t o = __real_malloc_usable_size(q); if (n <= o) return q; void *r = __real_malloc(n); if (!r) return 0; memcpy(r, q, o); __real_free(q); return r; }
void *t_memalign(size_t al, size_t n)
{
   char *p = Take(Need(n + al + 16)); if (!p) return 0;
   ++g_liveReal; U tot = Sz(p), pi = F(p, 4) & 1; char *u = (char *)(((uintptr_t)p + 8 + al - 1) & ~(al - 1)), *c = u - 8;
   if (c != p) { if (c - p < 16) { u += al; c += al; } U lead = (U)(c - p); F(c, 4) = (tot - lead) | 1; F(p, 4) = lead | pi; Give(p); tot -= lead; }
   U want = Need(n); if (tot - want >= 16) { char *r = c + want; F(c, 4) = want | (F(c, 4) & 1); F(r, 4) = (tot - want) | 1; Give(r); }
   return u;
}
void *t_sbrk(int) { return g_end; }
void __malloc_lock(struct _reent *) {} void __malloc_unlock(struct _reent *) {}
void Ps2ResCensus(void) {} void Ps2SndCensus(void) {} void Ps2FsReport(void) {}
}
struct B { unsigned char *p; U n; unsigned char s; bool cache; };
static std::vector<B> g_b; static std::mt19937 g_r(3); static long g_bad, g_low, g_purge, g_null;
static U R(U k) { return g_r() % k; }
static void Fill(const B &b, U from = 0) { for (U i = from; i < b.n; ++i) b.p[i] = (unsigned char)(b.s + i * 7); }
static bool Ok(const B &b, U n) { for (U i = 0; i < n; ++i) if (b.p[i] != (unsigned char)(b.s + i * 7)) return false; return true; }
static void Bad(const char *w, U n) { if (g_bad++ < 10) printf("ERROR %s (%u bytes)\n", w, n); }
static void Drop(size_t i) { if (!Ok(g_b[i], g_b[i].n)) Bad("content damaged", g_b[i].n); __wrap_free(g_b[i].p); g_b[i] = g_b.back(); g_b.pop_back(); }
extern "C" void Ps2LowMemory(void) { ++g_low; }
extern "C" unsigned long Ps2PurgeResourceCache(unsigned long n)   // frees cached blocks from inside malloc
{ unsigned long f = 0; ++g_purge; for (size_t i = g_b.size(); i-- > 0 && f < n;) if (g_b[i].cache) { f += g_b[i].n; Drop(i); } return f; }
static U Size() { switch (R(20)) { case 0: return R(9); case 1: return 256 + R(3); case 2: return 4094 + R(5); case 3: return 4097 + R(60000); case 4: return R(2) ? 1024 : 1040; case 5: case 6: case 7: case 8: return 257 + R(3840); default: return R(257); } }
static void Check(void *p, U n)
{
   const uintptr_t a = (uintptr_t)p; const U c = n <= T_max() ? T_class_bytes(n) : 0;
   if (a & 7 || ((n > 256 || (c && c % 16 == 0)) && a & 15)) Bad("alignment", n);
   if (__wrap_malloc_usable_size(p) < n) Bad("usable size", n);
}
static void Random(size_t heap, long ops, size_t target, bool leak)
{
   HeapInit(heap); g_b.clear(); g_low = g_purge = g_null = 0;
   for (long k = 0; k < ops; ++k)
   {
      const bool grow = g_b.size() < target ? R(10) < 7 : R(10) < 3; const U n = Size();
      if (leak && k == ops / 3) Ps2LeakSetClass(1024);
      if (R(8) == 0 && !g_b.empty())
      {
         size_t i = R(g_b.size()); B b = g_b[i]; g_b[i] = g_b.back(); g_b.pop_back();   // out of the purge's reach
         void *q = __wrap_realloc(b.p, n ? n : 1); const U m = n ? n : 1;
         if (!q) { ++g_null; if (m <= b.n) Bad("shrinking failed", m); g_b.push_back(b); continue; }
         B c = b; c.p = (unsigned char *)q; if (!Ok(c, std::min(b.n, m))) Bad("content after realloc", m);
         Check(q, m); c.n = m; Fill(c); g_b.push_back(c);
      }
      else if (grow || g_b.empty())
      {
         const bool z = R(4) == 0; B b{ (unsigned char *)(z ? __wrap_calloc(n ? n : 1, 1) : __wrap_malloc(n)), n, (unsigned char)R(256), R(6) == 0 };
         if (!b.p) { ++g_null; continue; }
         if (z) for (U i = 0; i < n; ++i) if (b.p[i]) { Bad("calloc not zero", n); break; }
         Check(b.p, n); Fill(b); g_b.push_back(b);
      }
      else Drop(R(g_b.size()));
   }
   if (leak) Ps2MemCensus();
   while (!g_b.empty()) Drop(g_b.size() - 1);
   U pg, used; Ps2AllocStats(&pg, &used); if (used) Bad("bytes still in use", used);
   const U live = leak ? T_leak_live() : 0; if (live) Bad("leak finder not empty", live); if (leak) Ps2LeakSetClass(0);
   printf("heap %zuK, %ld steps: NULL %ld, LowMemory %ld, purge %ld, pages left %u, real blocks %ld\n", heap >> 10, ops, g_null, g_low, g_purge, pg & 0xffff, g_liveReal);
}
// A mission with the block mix measured in run 328: the state after the load, then 4.5 minutes in which
// textures stay, sounds are cached (purged when memory is short) and lists and strings come and go.
static void Report(const char *w, int sec)
{
   U fr = 0, n = 0, n64 = 0; for (auto &x : g_free) { fr += x.first; ++n; n64 += x.first >= 65536; }
   const U top = (U)(g_end - g_top), L = std::max(top, g_free.empty() ? 0 : g_free.rbegin()->first);
   U pg, used; Ps2AllocStats(&pg, &used);
   printf("%s %3d s: %5uK free in %4u pieces, largest %4uK, >=64K: %2u, empty pages %3u, slab %4u pages/%5uK, purge %ld, NULL %ld\n", w, sec, (fr + top) >> 10, n + 1, L >> 10, n64, pg >> 16, pg & 0xffff, used >> 10, g_purge, g_null);
}
static void Mission(U seed)
{
   g_r.seed(seed); HeapInit(20960 << 10); g_b.clear(); g_null = g_low = g_purge = 0;
   struct T { void *p; int until; }; std::vector<T> tmp; int now = 0;
   auto Keep = [&](U n) { if (!__wrap_malloc(n)) ++g_null; };
   auto Temp = [&](U n, int life) { void *p = __wrap_malloc(n); if (p) tmp.push_back({ p, now + life }); else ++g_null; };
   auto Cache = [&](U n) { B b{ (unsigned char *)__wrap_malloc(n), n, 0, true }; if (b.p) { Fill(b); g_b.push_back(b); } else ++g_null; };
   const U big[] = { 600, 256, 256, 600, 128, 128, 100, 144, 1473, 104, 133 }; for (U b : big) __wrap_malloc(b << 10);
   for (int i = 0; i < 215000; ++i)
   {
      const U k = R(100); Keep(k < 38 ? 8 : k < 64 ? 16 : k < 81 ? 24 : k < 95 ? 32 : k < 98 ? 40 : 48 + R(150));
      if (i % 73 == 0) Keep(257 + R(220)); if (i % 515 == 0) Keep(1024 + R(1150)); if (i % 530 == 0) Keep(4097 + R(2600)); if (i % 1780 == 0) Keep(16384 + R(21000)); if (i % 21500 == 0) Keep(80000 + R(20000));
      if (i % 50 == 0) Temp(20000 + R(50000), 0);   // loader buffers between the blocks that stay
      if (tmp.size() > 6) { __wrap_free(tmp[0].p); tmp.erase(tmp.begin()); }
   }
   for (auto &x : tmp) __wrap_free(x.p); tmp.clear(); Report("mission", 0);
   for (now = 1; now <= 270 * 20; ++now)
   {
      if (now % 8 == 0 && now < 200 * 20) { Keep(1024); Keep(272 + R(100)); Keep(1 << (8 + R(6))); }   // a texture
      if (now % 10 == 0) Cache(4000 + R(R(4) ? 20000 : 44000));   // a sound
      for (int k = 0; k < 6; ++k) Temp(R(3) ? 260 + R(800) : 1100 + R(3000), 1 + R(R(8) ? 40 : 900));
      if (R(6) == 0) Temp(4200 + R(12000), 1 + R(60)); if (R(20) == 0) Temp(22528, 20 + R(200));
      for (size_t i = tmp.size(); i-- > 0;) if (tmp[i].until <= now) { __wrap_free(tmp[i].p); tmp[i] = tmp.back(); tmp.pop_back(); }
      if (now % (90 * 20) == 0) Report("mission", now / 20);
   }
   Ps2PurgeResourceCache(~0ul); for (auto &x : tmp) __wrap_free(x.p); Report("purged", now / 20);
}
int main(int c, char **v)
{
   U last = 0; for (U n = 0; n <= T_max(); ++n) { U s = T_class_bytes(n); if (s < n || s < last || (n > 256 && s % 16)) Bad("class", n); if (n > 256 && n > 1 && T_class_bytes(n - 1) != s && T_class_bytes(n - 1) != n - 1) Bad("class not fully used", n); last = s; }
   const int part = c > 1 ? atoi(v[1]) : 0;
   // one heap per process: the allocator keeps its pages when the test starts a new one
   if (part == 0) Random(0x01C00000, 3000000, 9000, true);
   if (part == 1) Random(3 << 20, 3000000, 6000, false);
   if (part == 2) Random(700 << 10, 2000000, 2000, true);
   if (part >= 10) Mission(part);
   printf("part %d: %ld errors\n", part, g_bad); return g_bad != 0;
}
