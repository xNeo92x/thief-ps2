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
#define ZONES 768   // ~470 used; a full table drops new zones silently
static struct { const char *key, *name; uint32_t cycles, calls, dmiss; } g_zones[ZONES];

int g_ps2ZoneOn = 1;

// TEMP: the values at the end of the last frame (Ps2ZoneFrame).
static uint32_t g_zoneLast[ZONES][2];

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

void Ps2ZoneSlow(const char *name, const void *func, uint32_t cycles)
{
   static struct { const void *func; char name[12]; } funcs[64];
   int i;
   if (cycles < 294912u / 4) return;
   if (!name) {
      for (i = 0; i < 64 && funcs[i].func && funcs[i].func != func; ++i) ;
      if (i == 64) return;
      if (!funcs[i].func) {
         funcs[i].func = func;
         sprintf(funcs[i].name, "cb:%x", (unsigned)func);
      }
      name = funcs[i].name;
   }
   Ps2ZoneAdd(name, cycles);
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
   memset(g_zoneLast, 0, sizeof(g_zoneLast));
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
static uint32_t g_rpcLast[RPC_SLOTS][2];
// Files opened (9) and looked for (16, fileXioGetStat) in this frame.
#define PATHS 12
static struct { char text[36]; uint32_t cycles; int fn; } g_path[PATHS];
static unsigned g_paths;

int __wrap_sceSifCallRpc(SifRpcClientData_t *cd, int rpc_number, int mode, void *sendbuf,
                         int ssize, void *recvbuf, int rsize, SifRpcEndFunc_t endfunc, void *efarg)
{
   void *ra = __builtin_return_address(0);
   uint32_t t0, t1;
   int i, r;
   int at = -1;
   if ((rpc_number == 9 || rpc_number == 16) && ssize >= 512 && sendbuf)
   {
      // Before the call: the answer lands in the same buffer as the path.
      if (g_paths < PATHS)
      {
         const char *path = (const char *)sendbuf;
         size_t n = strnlen(path, 511);
         if (n > sizeof(g_path[0].text) - 1) { path += n - (sizeof(g_path[0].text) - 1); n = sizeof(g_path[0].text) - 1; }
         at = (int)g_paths;
         memcpy(g_path[at].text, path, n);
         g_path[at].text[n] = 0;
         g_path[at].fn = rpc_number;
      }
      ++g_paths;
   }
   __asm__ volatile("mfc0 %0, $9" : "=r"(t0));
   r = __real_sceSifCallRpc(cd, rpc_number, mode, sendbuf, ssize, recvbuf, rsize, endfunc, efarg);
   __asm__ volatile("mfc0 %0, $9" : "=r"(t1));
   if (at >= 0)
      g_path[at].cycles = t1 - t0;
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
   memset(g_rpcLast, 0, sizeof(g_rpcLast));
   printf(" ");
}

// TEMP: what a long frame was spent on (name=ms/calls, biggest first; the
// zones nest). Called at every present with the frame's length.
int g_ps2HitchMs = 50;   // !hitch ms; 0 = off

void Ps2ZoneFrame(unsigned ms)
{
   static uint8_t shown[ZONES];
   int i, n;
   if (!g_ps2ZoneOn || !g_ps2HitchMs) { g_paths = 0; return; }
   if (ms >= (unsigned)g_ps2HitchMs)
   {
      memset(shown, 0, sizeof(shown));
      printf("[hitch] %u ms:", ms);
      for (n = 0; n < 30; ++n)
      {
         uint32_t most = 2u * 294912u;
         int at = -1;
         for (i = 0; i < ZONES && g_zones[i].name; ++i)
         {
            const uint32_t c = g_zones[i].cycles - g_zoneLast[i][0];
            if (!shown[i] && c >= most && c < 0x80000000u) { most = c; at = i; }
         }
         if (at < 0) break;
         shown[at] = 1;
         printf(" %s=%u/%u", g_zones[at].name, (unsigned)(most / 294912u),
                (unsigned)(g_zones[at].calls - g_zoneLast[at][1]));
      }
      for (i = 0; i < RPC_SLOTS && g_rpc[i].ra; ++i)
      {
         const uint32_t c = g_rpc[i].cycles - g_rpcLast[i][0];
         if (c >= 2u * 294912u && c < 0x80000000u)
            printf(" rpc%p/%d=%u/%u", g_rpc[i].ra, g_rpc[i].fn, (unsigned)(c / 294912u),
                   (unsigned)(g_rpc[i].calls - g_rpcLast[i][1]));
      }
      if (g_paths) printf(" files=%u", g_paths);
      for (i = 0; i < (int)g_paths && i < PATHS; ++i)
         printf(" %s%s:%u", g_path[i].fn == 16 ? "?" : "", g_path[i].text,
                (unsigned)(g_path[i].cycles / 294912u));
      printf("\n");
   }
   for (i = 0; i < ZONES && g_zones[i].name; ++i)
   {
      g_zoneLast[i][0] = g_zones[i].cycles;
      g_zoneLast[i][1] = g_zones[i].calls;
   }
   for (i = 0; i < RPC_SLOTS && g_rpc[i].ra; ++i)
   {
      g_rpcLast[i][0] = g_rpc[i].cycles;
      g_rpcLast[i][1] = g_rpc[i].calls;
   }
   g_paths = 0;
}
