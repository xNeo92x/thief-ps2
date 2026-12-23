// Host test of the archive code (real sources, PS2 code paths):
//  1. every entry of every .crf against its CRC, streams alive afterwards
//  2. mixed streaming/loading of snd.crf against pread, and the seek cost
#include <storeapi.h>
#include <resguid.h>
#include <storeman.h>
#include <zipstfct.h>
#include <filestrm.h>
#include <zlib.h>
#include <vector>
#include <string>
#include <random>
#include <map>
#include <fcntl.h>
#include <unistd.h>
#undef lseek
#undef read
#undef close

static unsigned g_ms = 5000;
static int g_open, g_openMax, g_limit = 1000;
static double g_walk; static long g_seeks, g_reads, g_readBytes;
static std::map<int, long> g_pos;
extern "C" int ShimOpen(const char* n, int f, ...) {
  if (g_open >= g_limit) return -1;
  int fd = open(n, f); if (fd >= 0) { if (++g_open > g_openMax) g_openMax = g_open; g_pos[fd] = 0; } return fd; }
extern "C" int ShimClose(int fd) { --g_open; g_pos.erase(fd); return close(fd); }
extern "C" off_t ShimLseek(int fd, off_t o, int w) {
  long to = w == SEEK_END ? lseek(fd, 0, SEEK_END) + o : o, from = g_pos[fd];
  if (w != SEEK_END) { g_walk += to >= from ? to - from : to; ++g_seeks; }
  g_pos[fd] = to; return lseek(fd, o, w); }
extern "C" ssize_t ShimRead(int fd, void* p, size_t n) {
  if ((uintptr_t)p & 63) { puts("ERROR: buffer not aligned"); exit(1); }
  if (g_pos[fd] & 4095) { puts("ERROR: file position not aligned"); exit(1); }
  if (n & 4095) { puts("ERROR: length not aligned"); exit(1); }
  ssize_t r = read(fd, p, n); ++g_reads; g_readBytes += r; g_pos[fd] += r; return r; }
extern "C" uint32 ShimMs(void) { return g_ms; }
extern "C" unsigned long Ps2PurgeResourceCache(unsigned long) { return 0; }
extern "C" void Ps2FsReport(void);

static std::string RES = std::string(getenv("THIEF_DATA")) + "/RES/";

struct sEnt { std::string store, name; };
static std::vector<sEnt> g_ents;

// central directory of an archive, read independently of the engine
struct sDir { std::string name; unsigned crc, csize, usize, hdr, method; };
static std::vector<sDir> ReadDir(const std::string& path) {
  std::vector<sDir> v; int fd = open(path.c_str(), O_RDONLY); long sz = lseek(fd, 0, SEEK_END);
  unsigned char e[22]; pread(fd, e, 22, sz - 22);
  unsigned n = e[10] | e[11] << 8, len = *(unsigned*)(e + 12), off = *(unsigned*)(e + 16);
  std::vector<unsigned char> d(len); pread(fd, d.data(), len, off); size_t p = 0;
  for (unsigned i = 0; i < n; ++i) { unsigned char* r = &d[p];
    unsigned fl = r[28] | r[29] << 8, xl = r[30] | r[31] << 8, cl = r[32] | r[33] << 8;
    sDir x{ std::string((char*)r + 46, fl), *(unsigned*)(r + 16), *(unsigned*)(r + 20), *(unsigned*)(r + 24), *(unsigned*)(r + 42), unsigned(r[10] | r[11] << 8) };
    if (x.name.size() && x.name.back() != '/') v.push_back(x); p += 46 + fl + xl + cl; }
  close(fd); return v; }

// Streams that read on in small parts plus sounds loaded in between.
static long Mixed(int nVoices, double loadsPerSec, int limit, unsigned seed) {
  g_limit = 1000; std::mt19937 rng(seed);
  auto* pMan = new cStorageManager{}; IStoreFactory* pFac = MakeZipStorageFactory(); pMan->RegisterFactory(pFac); pFac->Release();
  auto dir = ReadDir(RES + "snd.crf"); int raw = open((RES + "snd.crf").c_str(), O_RDONLY);
  auto dataAt = [&](const sDir& d) { unsigned char h[30]; pread(raw, h, 30, d.hdr); return (long)d.hdr + 30 + (h[26] | h[27] << 8) + (h[28] | h[29] << 8); };
  auto openIt = [&](const sDir& d) { std::string sub, nm = d.name; auto s = nm.find_last_of("/\\"); if (s != std::string::npos) { sub = nm.substr(0, s + 1); nm = nm.substr(s + 1); }
    IStore* st = pMan->GetStore((RES + "snd/" + sub).c_str(), FALSE); IStoreStream* p = st->OpenStream(nm.c_str(), 0); st->Release(); return p; };
  std::vector<const sDir*> big, small; for (auto& d : dir) (d.usize > 60000 ? big : small).push_back(&d);
  { auto* p = openIt(*small[0]); p->Close(); p->Release(); }   // mounts the archive
  g_limit = g_open + limit;
  struct V { const sDir* d; IStoreStream* p; long pos, base; double next; int rate; }; std::vector<V> v(nVoices);
  auto start = [&](V& x, double t) { x.d = big[rng() % big.size()]; x.p = openIt(*x.d); x.pos = 0; x.base = dataAt(*x.d); x.next = t; x.rate = (rng() % 3) ? 11000 : 44100; };
  for (auto& x : v) start(x, 0);
  std::vector<char> a(1 << 20), b(1 << 20); long bad = 0; double nextLoad = 0.1, t = 0;
  auto phase = [&](double dur, bool count) {
    if (count) { g_walk = 0; g_seeks = g_reads = g_readBytes = 0; }
    for (double end = t + dur; t < end; t += 0.016) { g_ms = 5000 + (unsigned)(t * 1000);
      for (auto& x : v) if (t >= x.next) { long n = x.rate * 64 / 1000, left = (long)x.d->usize - x.pos; if (n > left) n = left;
          if (x.p->GetPos() != x.pos) x.p->SetPos(x.pos);
          long g = x.p->Read(n, a.data()); pread(raw, b.data(), n, x.base + x.pos);
          if (g != n || memcmp(a.data(), b.data(), n)) ++bad;
          x.pos += n; x.next += 0.064;
          if (x.pos >= (long)x.d->usize) { if (rng() % 3) x.pos = 0; else { x.p->Close(); x.p->Release(); start(x, t); } } }
      while (loadsPerSec > 0 && t >= nextLoad) { auto& d = *small[rng() % small.size()]; auto* p = openIt(d); long n = p->Read(d.usize, a.data()); pread(raw, b.data(), d.usize, dataAt(d));
          if (n != (long)d.usize || memcmp(a.data(), b.data(), n)) ++bad; p->Close(); p->Release(); nextLoad += 1 / loadsPerSec * (0.5 + (rng() % 1000) / 1000.0); } } };
  phase(20, true); phase(200, true);
  // ~16 ms for the whole chain (run 328), plus the IOP call
  printf("streams=%d loads/s=%.0f files left=%-3d  wrong=%ld  seeks/s=%5.1f  way=%6.0f MB/s  => ~%5.1f ms/s seeking, reading %4.0f KB/s in %5.1f calls/s\n",
    nVoices, loadsPerSec, limit, bad, g_seeks / 200.0, g_walk / 200 / 1048576, g_walk / 200 / 172.76e6 * 16 + g_seeks / 200.0 * 0.2, g_readBytes / 200.0 / 1024, g_reads / 200.0);
  for (auto& x : v) { x.p->Close(); x.p->Release(); } close(raw); g_limit = 1000; pMan->Close(); pMan->Release(); return bad; }

int main(int argc, char** argv) {
  setvbuf(stdout, nullptr, _IOLBF, 0);
  if (argc > 1) { int lim = atoi(argv[1]), vo = atoi(argv[2]); double lo = atof(argv[3]); _exit(Mixed(vo, lo, lim, 7) != 0); }
  auto* pMan = new cStorageManager{};
  IStoreFactory* pFac = MakeZipStorageFactory(); pMan->RegisterFactory(pFac); pFac->Release();
  const char* arcs[] = { "strings", "pal", "editor", "default", "bitmap", "books", "fam", "obj", "mesh", "motions", "intrface", "snd" };
  int bad = 0; long total = 0;
  for (auto* a : arcs) {
    auto dir = ReadDir(RES + a + ".crf"); int n = 0, nbad = 0; long before = g_open;
    std::string base = RES + a + "/";
    for (auto& d : dir) {
      // the sound archive: every 7th entry (170 MB)
      if (!strcmp(a, "snd") && (n++ % 7)) continue;
      std::string sub, nm = d.name; auto s = nm.find_last_of("/\\"); if (s != std::string::npos) { sub = nm.substr(0, s + 1); nm = nm.substr(s + 1); }
      IStore* pStore = pMan->GetStore((base + sub).c_str(), FALSE);
      if (!pStore) { printf("no storage %s\n", (base + sub).c_str()); ++nbad; continue; }
      IStoreStream* p = pStore->OpenStream(nm.c_str(), 0); pStore->Release();
      if (!p) { printf("no stream %s\n", d.name.c_str()); ++nbad; continue; }
      std::vector<char> b(p->GetSize() + 1);
      long got = p->GetSize() ? p->Read(p->GetSize(), b.data()) : 0; p->Close(); p->Release(); ++total;
      if (got != (long)d.usize || crc32(0, (Bytef*)b.data(), d.usize) != d.crc) { printf("WRONG %s/%s got=%ld want=%u m=%u\n", a, d.name.c_str(), got, d.usize, d.method); ++nbad; }
    }
    printf("%-9s %5zu entries, %d wrong\n", a, dir.size(), nbad); bad += nbad;
  }
  printf("read: %ld, wrong: %d, open files: %d (most %d)\n", total, bad, g_open, g_openMax);
  Ps2FsReport();
  pMan->Close(); printf("after Close: open files %d\n", g_open); pMan->Release();
  return bad != 0; }
