// TEMP (PS2 profiling): accumulate EE cycles per named zone; printed as
// "[zone] ms/s" lines by Ps2ZoneReport (src/entry/ps2_watchdog.c).
// Expands to nothing on other platforms.
#pragma once

#ifdef DARK_PLATFORM_PS2
#ifdef __cplusplus
extern "C" {
#endif
void Ps2ZoneAdd(const char *name, unsigned cycles);
void Ps2ZoneAddN(const char *name, unsigned cycles, unsigned calls);
// As Ps2ZoneAddN, but *slot remembers the table entry (start at -1): no
// search per call, so zones in tight loops cost almost nothing.
void Ps2ZoneAddAt(int *slot, const char *name, unsigned cycles, unsigned calls);
#ifdef __cplusplus
}
#endif

static inline unsigned Ps2ZoneNow(void)
{
   unsigned c;
   __asm__ volatile("mfc0 %0, $9" : "=r"(c));
   return c;
}

#define PS2_ZONE_BEGIN(v) unsigned v = Ps2ZoneNow()
#define PS2_ZONE_END(v, name) \
   do { static int zs_ = -1; Ps2ZoneAddAt(&zs_, (name), Ps2ZoneNow() - (v), 1); } while (0)
// End one zone and start the next with the same variable.
#define PS2_ZONE_LAP(v, name) \
   do { static int zs_ = -1; unsigned n_ = Ps2ZoneNow(); \
        Ps2ZoneAddAt(&zs_, (name), n_ - (v), 1); (v) = n_; } while (0)
// Count n events (no time).
#define PS2_ZONE_COUNT(name, n) \
   do { static int zs_ = -1; Ps2ZoneAddAt(&zs_, (name), 0, (n)); } while (0)
#else
#define PS2_ZONE_BEGIN(v)
#define PS2_ZONE_END(v, name)
#define PS2_ZONE_LAP(v, name)
#define PS2_ZONE_COUNT(name, n)
#endif
