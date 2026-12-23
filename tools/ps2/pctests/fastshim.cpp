// PC stand-ins for the IOP's "fast:" device. FASTFILE=1: it works,
// FASTFILE=2: it opens only every other time, otherwise it is missing.
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>
#include <string>
static long g_opens, g_reads, g_seeks, g_open;
static void report() { fprintf(stderr, "fast: %ld opens, %ld reads, %ld seeks, %ld still open\n", g_opens, g_reads, g_seeks, g_open); }
extern "C" int Ps2FastOpen(const char *path)
{
   static int mode = -1, n;
   if (mode < 0) { const char *e = getenv("FASTFILE"); mode = e ? atoi(e) : 0; atexit(report); }
   if (!mode || (mode == 2 && ++n % 2)) return -19;
   std::string p(path); for (char &c : p) if (c == '\\') c = '/';
   const int fd = open(p.c_str(), O_RDONLY);
   if (fd < 0) return -2;
   g_opens++; g_open++;
   return fd + 5000;      // must never reach the normal functions
}
extern "C" int Ps2FastRead(int fd, void *b, int n) { g_reads++; if (fd < 5000) abort(); return (int)read(fd - 5000, b, n); }
extern "C" int Ps2FastSeek(int fd, int o, int w) { g_seeks++; if (fd < 5000) abort(); return (int)lseek(fd - 5000, o, w); }
extern "C" int Ps2FastClose(int fd) { g_open--; if (fd < 5000) abort(); return close(fd - 5000); }
