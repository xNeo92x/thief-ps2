// TEMP (PS2 profiling): accumulate EE cycles per named zone; printed as
// "[zone] ms/s" lines by Ps2ZoneReport (src/entry/ps2_watchdog.c).
// Expands to nothing on other platforms.
#pragma once

#ifdef DARK_PLATFORM_PS2
#ifdef __cplusplus
extern "C" {
#endif
// !diag 0: zones and the per-second reports off, to see the frame rate
// without the instrumentation (ps2_watchdog.c).
extern int g_ps2ZoneOn;
void Ps2ZoneAdd(const char *name, unsigned cycles);
void Ps2ZoneAddN(const char *name, unsigned cycles, unsigned calls);
// As Ps2ZoneAddN, but *slot remembers the table entry (start at -1): no
// search per call, so zones in tight loops cost almost nothing.
void Ps2ZoneAddAt(int *slot, const char *name, unsigned cycles, unsigned calls);
// D-cache misses (EE performance counter 1, running only inside the
// portal.c pc_begin/pc_end sections; printed as "[zdm]").
void Ps2ZoneAddDm(int slot, int dmiss);
// Only what took 0.25 ms and more, for calls through tables (properties when
// an object is created, listeners): under the name, or without one as
// "cb:<address>" of the function.
void Ps2ZoneSlow(const char *name, const void *func, unsigned cycles);
#ifdef __cplusplus
}
#endif

static inline unsigned Ps2ZoneNow(void)
{
   unsigned c;
   __asm__ volatile("mfc0 %0, $9" : "=r"(c));
   return c;
}

static inline int Ps2ZoneDm(void)
{
   int c;
   __asm__ volatile("mfpc %0, 1" : "=r"(c));
   return c;
}

#define PS2_ZONE_BEGIN(v) unsigned v = Ps2ZoneNow(); int v##_dm = Ps2ZoneDm()
#define PS2_ZONE_END(v, name) \
   do { if (g_ps2ZoneOn) { static int zs_ = -1; \
        Ps2ZoneAddAt(&zs_, (name), Ps2ZoneNow() - (v), 1); \
        Ps2ZoneAddDm(zs_, Ps2ZoneDm() - v##_dm); } } while (0)
// End one zone and start the next with the same variable.
#define PS2_ZONE_LAP(v, name) \
   do { unsigned n_ = Ps2ZoneNow(); int d_ = Ps2ZoneDm(); \
        if (g_ps2ZoneOn) { static int zs_ = -1; \
           Ps2ZoneAddAt(&zs_, (name), n_ - (v), 1); Ps2ZoneAddDm(zs_, d_ - v##_dm); } \
        (v) = n_; v##_dm = d_; } while (0)
#define PS2_ZONE_SLOW(v, name, func) \
   do { if (g_ps2ZoneOn) Ps2ZoneSlow((name), (const void *)(func), Ps2ZoneNow() - (v)); } while (0)
// Count n events (no time).
#define PS2_ZONE_COUNT(name, n) \
   do { if (g_ps2ZoneOn) { static int zs_ = -1; Ps2ZoneAddAt(&zs_, (name), 0, (n)); } } while (0)
#else
#define PS2_ZONE_BEGIN(v)
#define PS2_ZONE_END(v, name)
#define PS2_ZONE_LAP(v, name)
#define PS2_ZONE_SLOW(v, name, func)
#define PS2_ZONE_COUNT(name, n)
#endif
