// Per-frame render benchmark log for PC and PS2 verification.
// Enable with config "render_bench <path>" (e.g. render_bench bench.csv on
// PC, or render_bench mc0:THIEF/bench.csv / host:bench.csv on PS2).  The
// log is identical on every platform so before/after runs can be diffed
// with tools/ps2/bench_compare.py.
#pragma once
#ifndef __PTBENCH_H
#define __PTBENCH_H
#ifdef __cplusplus
extern "C" {
#endif
void portal_bench_frame_begin(int cell);
void portal_bench_shutdown(void);
#ifdef __cplusplus
}
#endif
#endif
