#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cstdint>
#include <vector>
#include <map>
#include <random>
typedef unsigned char uchar; typedef unsigned long ulong; typedef int BOOL;
#define TRUE 1
#define FALSE 0
#define Warning(x)
#define DARK_PLATFORM_PS2 1
extern "C" void ps2wr_world_freed(void) {}
// every block is tracked: a wrong delete[] or a leak shows
static std::map<void*, size_t> live; static long bad, big;
void *operator new[](size_t n) { void *p = malloc(n); live[p] = n; if (n > (64u << 10)) ++big; return p; }
void operator delete[](void *p) noexcept { if (!p) return; auto i = live.find(p); if (i == live.end()) { ++bad; return; } live.erase(i); free(p); }
void operator delete[](void *p, size_t) noexcept { operator delete[](p); }
#include "arena.inc"
int main(int argc, char **argv)
{
   std::mt19937 r(argc > 1 ? atoi(argv[1]) : 1); long allocs = 0, overlap = 0, misal = 0, chunksMax = 0, total = 0, inbig = 0;
   for (int round = 0; round < 200; ++round) {
      AllocMemBuf(1000000);
      struct B { uchar *p; ulong n; uchar v; }; std::vector<B> b;
      const int cells = 1 + r() % 3000;
      for (int c = 0; c < cells; ++c)
         for (int k = 0; k < 12; ++k) {
            ulong n = r() % 100 == 0 ? 0 : r() % 40 == 0 ? r() % 16500 : r() % 500 == 0 ? 16384 + r() % 60000 : r() % 700;
            uchar *p = (uchar *)wrAlloc(n); uchar v = (uchar)r();
            if ((uintptr_t)p & 7) ++misal; memset(p, v, n); b.push_back({ p, n, v }); ++allocs; total += n; if (n > 16384) ++inbig;
         }
      for (auto &x : b) for (ulong i = 0; i < x.n; ++i) if (x.p[i] != x.v) { ++overlap; break; }
      if (WrChunks.n > chunksMax) chunksMax = WrChunks.n;
      for (size_t i = b.size(); i > 1; --i) std::swap(b[i - 1], b[r() % i]);
      for (auto &x : b) wrFree(x.p);
      ClearMemBuf();
      if (live.size()) { printf("round %d: %zu blocks left\n", round, live.size()); return 1; }
      // after the world is freed the allocator hands out plain blocks (editor-like use)
      void *q = wrAlloc(100); wrFree(q); if (live.size()) { printf("plain block left\n"); return 1; }
   }
   printf("%ld allocations, %.1f MB, %ld over 16 KB; overlaps %ld, misaligned %ld, wrong frees %ld, blocks over 64 KB %ld, most chunks %ld\n", allocs, total / 1048576.0, inbig, overlap, misal, bad, big, chunksMax);
   return overlap || misal || bad;
}
