// TEMP diagnostics: stack high-water mark and a watchdog thread that reports
// what the main thread is doing when frames stop (GIF DMA state, thread wait
// state, emulated unaligned accesses, heap).

#include <kernel.h>
#include <delaythread.h>
#include <malloc.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define STACK_PAINT 0x57AC57ACu

static uint32_t *g_paintLo, *g_paintHi;
static int g_mainThread;
static uint8_t g_wdStack[16 * 1024] __attribute__((aligned(16)));
extern void *_gp;

volatile const char *g_ps2Where = "start";   // breadcrumb set by hot paths
unsigned Ps2GsBatch(void);
void Ps2UnalignedStats(uint32_t *total, uint32_t *topPc, uint32_t *topCount);
void Ps2UnalignedDump(void);
void Ps2FnRingDump(void);

// Fills the unused part of the 128 KB main stack with a pattern. Called from
// main() with a shallow stack.
void Ps2StackPaint(void)
{
   uint32_t sp, *p;
   __asm__ volatile("move %0, $sp" : "=r"(sp));
   g_paintHi = (uint32_t *)((sp - 2048) & ~15u);
   g_paintLo = (uint32_t *)((sp - 0x1E000) & ~15u);
   for (p = g_paintLo; p < g_paintHi; ++p) *p = STACK_PAINT;
}

// Deepest stack use so far in bytes (below main's frame).
unsigned Ps2StackUsed(void)
{
   uint32_t *p = g_paintLo;
   if (!p) return 0;
   while (p < g_paintHi && *p == STACK_PAINT) ++p;
   return (unsigned)((uint8_t *)g_paintHi - (uint8_t *)p) + 2048;
}

static void watchdog(void *arg)
{
   unsigned lastBatch = Ps2GsBatch(), stalled = 0, ticks = 0;
   uint32_t lastUa = 0;
   (void)arg;
   for (;;) {
      unsigned b;
      DelayThread(1000 * 1000);
      b = Ps2GsBatch();
      ++ticks;
      if (b != lastBatch) { lastBatch = b; stalled = 0; continue; }
      // Loads stall for up to ~7 s; reporting then printed (stdout RPC,
      // mallinfo) while the game thread was inside file I/O, and twice the
      // mission load hung or crashed in the SIF RPC end handler right after
      // the first report.  Report only stalls longer than any load.
      ++stalled;
      if ((stalled >= 10 && stalled < 15) ||
          (stalled < 300 && stalled % 10 == 0)) {
         extern unsigned g_ps2TexFailed, g_ps2TexGiveUps, g_ps2TexUnbound, g_ps2TexDumps;
         ee_thread_status_t st;
         uint32_t ua, pc, c;
         struct mallinfo mi = mallinfo();
         memset(&st, 0, sizeof(st));
         ReferThreadStatus(g_mainThread, &st);
         Ps2UnalignedStats(&ua, &pc, &c);
         printf("[wd] stalled %us batch=%u where=%s main: status=%d wait=%u id=%u "
                "GIF_STAT=%08x D2_CHCR=%08x D2_QWC=%x ua=+%u stack=%u heap=%d brk=%p\n",
                stalled, b, g_ps2Where, st.status, (unsigned)st.waitType, (unsigned)st.waitId,
                (unsigned)*(volatile uint32_t *)0x10003020, (unsigned)*(volatile uint32_t *)0x1000A000,
                (unsigned)*(volatile uint32_t *)0x1000A020, (unsigned)(ua - lastUa),
                Ps2StackUsed(), mi.uordblks, sbrk(0));
         lastUa = ua;
         // VIF1 DMA (channel 1) and VIF1: the frame's chain to VU1 and the GS.
         printf("[wd] D1_CHCR=%08x D1_MADR=%08x D1_QWC=%x D1_TADR=%08x VIF1_STAT=%08x "
                "VIF1_ERR=%x VIF1_CODE=%08x tex failed=%u giveups=%u unbound=%u dumps=%u\n",
                (unsigned)*(volatile uint32_t *)0x10009000, (unsigned)*(volatile uint32_t *)0x10009010,
                (unsigned)*(volatile uint32_t *)0x10009020, (unsigned)*(volatile uint32_t *)0x10009030,
                (unsigned)*(volatile uint32_t *)0x10003C00, (unsigned)*(volatile uint32_t *)0x10003C20,
                (unsigned)*(volatile uint32_t *)0x10003C80, g_ps2TexFailed, g_ps2TexGiveUps,
                g_ps2TexUnbound, g_ps2TexDumps);
         if (stalled == 10) {
            Ps2UnalignedDump();
            Ps2FnRingDump();
         }
      }
   }
}

void Ps2WatchdogStart(void)
{
   ee_thread_t t;
   int id;
   g_mainThread = GetThreadId();
   memset(&t, 0, sizeof(t));
   t.func = (void *)watchdog;
   t.stack = g_wdStack;
   t.stack_size = sizeof(g_wdStack);
   t.gp_reg = &_gp;
   t.initial_priority = 16;     // above the mixer (32) and the game (64)
   id = CreateThread(&t);
   if (id >= 0) StartThread(id, NULL);
}

// -finstrument-functions hooks (TEMP, see src/CMakeLists.txt): ring of the
// last function entries (bit 0 clear) and exits (bit 0 set).
#define FN_RING 64
static volatile uint32_t g_fnRing[FN_RING];
static volatile uint32_t g_fnPos;

void __cyg_profile_func_enter(void *fn, void *site) __attribute__((no_instrument_function));
void __cyg_profile_func_exit(void *fn, void *site) __attribute__((no_instrument_function));

void __cyg_profile_func_enter(void *fn, void *site)
{
   (void)site;
   g_fnRing[g_fnPos++ & (FN_RING - 1)] = (uint32_t)fn;
}

void __cyg_profile_func_exit(void *fn, void *site)
{
   (void)site;
   g_fnRing[g_fnPos++ & (FN_RING - 1)] = (uint32_t)fn | 1u;
}

void Ps2FnRingDump(void)
{
   uint32_t pos = g_fnPos, i;
   printf("[fn] pos=%u:", (unsigned)pos);
   for (i = 0; i < FN_RING; ++i)
      printf(" %08x", (unsigned)g_fnRing[(pos + i) & (FN_RING - 1)]);
   printf("\n");
}

// TEMP: time per loop client (libsrc/darkloop/loopdisp.cpp), in EE cycles.
#define ZONES 512   // was full at 256 (new zones were silently dropped)
static struct { const char *key, *name; uint32_t cycles, calls, dmiss; } g_zones[ZONES];

int g_ps2ZoneOn = 1;

void Ps2ZoneAddDm(int slot, int dmiss)
{
   if (slot >= 0 && slot < ZONES && dmiss > 0)
      g_zones[slot].dmiss += (uint32_t)dmiss;
}

void Ps2ZoneAddN(const char *name, uint32_t cycles, uint32_t calls)
{
   int i;
   if (!g_ps2ZoneOn) return;
   for (i = 0; i < ZONES && g_zones[i].name; ++i)
      if (g_zones[i].key == name) goto found;
   for (i = 0; i < ZONES; ++i) {
      if (!g_zones[i].name || !strcmp(g_zones[i].name, name)) {
         if (!g_zones[i].name) g_zones[i].name = strdup(name);
         // Each loop mode has its own copy of a client's name: keep the
         // caller's pointer, else every call of the game mode's clients
         // scanned all ~360 entries (and the 8 KB D-cache) before strcmp.
         g_zones[i].key = name;
         goto found;
      }
   }
   return;
found:
   g_zones[i].cycles += cycles;
   g_zones[i].calls += calls;
}

void Ps2ZoneAdd(const char *name, uint32_t cycles) { Ps2ZoneAddN(name, cycles, 1); }

void Ps2ZoneAddAt(int *slot, const char *name, uint32_t cycles, uint32_t calls)
{
   int i = *slot;
   if (!g_ps2ZoneOn) return;
   if (i < 0) {
      for (i = 0; i < ZONES; ++i)
         if (!g_zones[i].name || !strcmp(g_zones[i].name, name)) {
            if (!g_zones[i].name) { g_zones[i].name = strdup(name); g_zones[i].key = name; }
            break;
         }
      if (i == ZONES) return;
      *slot = i;
   }
   g_zones[i].cycles += cycles;
   g_zones[i].calls += calls;
}

// Called once a second; prints the clients above 5 ms/s every 5 seconds.
void Ps2ZoneReport(void)
{
   static int tick;
   int i;
   if (++tick % 5) return;
   if (tick % 10 == 0) Ps2UnalignedDump();
   for (i = 0; i < ZONES && g_zones[i].name; ++i) {}
   printf("[zone] (%d zones) ms/s and calls/s:", i);
   for (i = 0; i < ZONES && g_zones[i].name; ++i) {
      unsigned ms = (unsigned)(g_zones[i].cycles / 294912u / 5);
      if (ms >= 2 || (g_zones[i].cycles == 0 && g_zones[i].calls)) printf(" %s=%u/%u", g_zones[i].name, ms, (unsigned)(g_zones[i].calls / 5));
      g_zones[i].cycles = g_zones[i].calls = 0;
   }
   printf("\n[zdm] D-cache misses/s:");
   for (i = 0; i < ZONES && g_zones[i].name; ++i) {
      if (g_zones[i].dmiss >= 5000) printf(" %s=%u", g_zones[i].name, (unsigned)(g_zones[i].dmiss / 5));
      g_zones[i].dmiss = 0;
   }
   printf("\n");
}

// TEMP: count SIF RPC calls per caller (linked with --wrap=sceSifCallRpc);
// printed once per second by Ps2RpcReport (gs_backend.c).
#include <sifrpc.h>
int __real_sceSifCallRpc(SifRpcClientData_t *cd, int rpc_number, int mode, void *sendbuf,
                         int ssize, void *recvbuf, int rsize, SifRpcEndFunc_t endfunc, void *efarg);
#define RPC_SLOTS 24
static struct { void *ra; unsigned calls, cycles; int fn; } g_rpc[RPC_SLOTS];

int __wrap_sceSifCallRpc(SifRpcClientData_t *cd, int rpc_number, int mode, void *sendbuf,
                         int ssize, void *recvbuf, int rsize, SifRpcEndFunc_t endfunc, void *efarg)
{
   void *ra = __builtin_return_address(0);
   uint32_t t0, t1;
   int i, r;
   __asm__ volatile("mfc0 %0, $9" : "=r"(t0));
   r = __real_sceSifCallRpc(cd, rpc_number, mode, sendbuf, ssize, recvbuf, rsize, endfunc, efarg);
   __asm__ volatile("mfc0 %0, $9" : "=r"(t1));
   for (i = 0; i < RPC_SLOTS; ++i)
      if (g_rpc[i].ra == ra || !g_rpc[i].ra)
      {
         g_rpc[i].ra = ra;
         g_rpc[i].fn = rpc_number;
         g_rpc[i].calls++;
         g_rpc[i].cycles += t1 - t0;
         break;
      }
   return r;
}

void Ps2RpcReport(void)
{
   int i;
   printf("[rpc]");
   for (i = 0; i < RPC_SLOTS && g_rpc[i].ra; ++i)
   {
      if (g_rpc[i].calls)
         printf(" %p/%d:%u:%uus", g_rpc[i].ra, g_rpc[i].fn, g_rpc[i].calls,
                (unsigned)(g_rpc[i].cycles / 295u));
      g_rpc[i].calls = g_rpc[i].cycles = 0;
   }
   printf(" ");
}
