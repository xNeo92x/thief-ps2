#pragma once
extern "C" { extern long g_exact_edges; }
#define PS2_ZONE_BEGIN(v)
#define PS2_ZONE_END(v, name)
#define PS2_ZONE_LAP(v, name)
#define PS2_ZONE_SLOW(v, name, func)
#define PS2_ZONE_COUNT(name, n) (g_exact_edges += (n))
