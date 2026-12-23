// TEMP: who calculates in double precision? The EE has no hardware for it;
// every operation is a call into libgcc of ~100-600 cycles, and a square root
// ~2000. Linked with --wrap for these routines: counts the calls per return
// address and prints the busiest ones every five seconds, for addr2line:
//   [dbl] calls/s: <all> | <address>:<calls/s> ...
// `!diag 0` switches the counting off.
#include <stdint.h>
#include <stdio.h>
#include <string.h>

extern int g_ps2ZoneOn;

#define SLOTS 512
static struct { const void *ra; uint32_t n; } g_dbl[SLOTS];
static uint32_t g_dblAll, g_dblLost;

static inline void note(const void *ra)
{
   unsigned i, k;
   if (!g_ps2ZoneOn) return;
   ++g_dblAll;
   i = (unsigned)((uintptr_t)ra >> 3);
   for (k = 0; k < 8; ++k)
   {
      const unsigned at = (i + k) & (SLOTS - 1);
      if (g_dbl[at].ra == ra) { ++g_dbl[at].n; return; }
      if (!g_dbl[at].ra) { g_dbl[at].ra = ra; g_dbl[at].n = 1; return; }
   }
   ++g_dblLost;
}

#define TWO(type, name) \
   type __real_##name(double, double); \
   type __wrap_##name(double a, double b) { note(__builtin_return_address(0)); return __real_##name(a, b); }
#define ONE(type, name, arg) \
   type __real_##name(arg); \
   type __wrap_##name(arg a) { note(__builtin_return_address(0)); return __real_##name(a); }

TWO(double, __adddf3)
TWO(double, __subdf3)
TWO(double, __muldf3)
TWO(double, __divdf3)
TWO(int, __eqdf2)
TWO(int, __nedf2)
TWO(int, __gtdf2)
TWO(int, __gedf2)
TWO(int, __ltdf2)
TWO(int, __ledf2)
TWO(double, atan2)
TWO(double, pow)
ONE(double, __extendsfdf2, float)
ONE(float, __truncdfsf2, double)
ONE(int, __fixdfsi, double)
ONE(double, __floatsidf, int)
ONE(double, sqrt, double)
ONE(double, floor, double)

void Ps2DblReport(void)
{
   static int tick;
   int n, i;
   if (++tick % 5) return;
   printf("[dbl] calls/s: %u (%u not listed) |", (unsigned)(g_dblAll / 5), (unsigned)(g_dblLost / 5));
   for (n = 0; n < 24; ++n)
   {
      int at = -1;
      uint32_t most = 5 * 20;   // 20 per second
      for (i = 0; i < SLOTS; ++i)
         if (g_dbl[i].n >= most) { most = g_dbl[i].n; at = i; }
      if (at < 0) break;
      printf(" %x:%u", (unsigned)(uintptr_t)g_dbl[at].ra, (unsigned)(most / 5));
      g_dbl[at].n = 0;
   }
   printf("\n");
   memset(g_dbl, 0, sizeof(g_dbl));
   g_dblAll = g_dblLost = 0;
}
