#!/usr/bin/env python3
"""Compare two render_bench CSV logs (see src/portal/ptbench.h).

usage: bench_compare.py baseline.csv optimized.csv [--warmup 120]

Run the same demo route twice (e.g. flat_lightmaps 0 vs 1, or old vs new
build) and compare.  Reports mean/p50/p95/p99 frame time, frames over the
16.7 ms (60 Hz) and 33.3 ms (30 Hz) budgets, and lightmap draw counts.
"""
import argparse, csv, statistics

def load(path, warmup):
    meta, rows = '', []
    with open(path) as f:
        for line in f:
            if line.startswith('#'): meta = line.strip(); continue
            if line.startswith('frame'): continue
            v = [int(x) for x in line.strip().split(',')]
            v += [0] * (8 - len(v))
            fr, us, cell, lm, flat, up, draws, flushes = v
            if fr > warmup: rows.append((us, lm, flat, up, draws, flushes))
    return meta, rows

def pct(v, p):
    v = sorted(v); return v[min(len(v) - 1, int(len(v) * p))]

def summary(rows):
    us = [r[0] for r in rows]
    return {
        'frames': len(rows),
        'mean_ms': statistics.mean(us) / 1000, 'p50_ms': pct(us, .5) / 1000,
        'p95_ms': pct(us, .95) / 1000, 'p99_ms': pct(us, .99) / 1000,
        'over_16.7ms_%': 100 * sum(u > 16667 for u in us) / len(us),
        'over_33.3ms_%': 100 * sum(u > 33333 for u in us) / len(us),
        'lightmap_draws/frame': statistics.mean(r[1] for r in rows),
        'flat_draws/frame': statistics.mean(r[2] for r in rows),
        'gs_upload_KB/frame': statistics.mean(r[3] for r in rows) / 1024,
        'gs_upload_KB_p95': pct([r[3] for r in rows], .95) / 1024,
        'gs_draws/frame': statistics.mean(r[4] for r in rows),
        'gs_queue_flushes/frame': statistics.mean(r[5] for r in rows),
    }

def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('baseline'); ap.add_argument('optimized'); ap.add_argument('--warmup', type=int, default=120)
    a = ap.parse_args()
    (mb, rb), (mo, ro) = load(a.baseline, a.warmup), load(a.optimized, a.warmup)
    if not rb or not ro:
        raise SystemExit('not enough frames after warmup')
    sb, so = summary(rb), summary(ro)
    print('baseline :', mb); print('optimized:', mo)
    print(f"{'metric':24}{'baseline':>12}{'optimized':>12}{'change':>10}")
    for k in sb:
        b, o = sb[k], so[k]
        ch = '' if not b else f"{100 * (o - b) / b:+.1f}%"
        print(f"{k:24}{b:12.2f}{o:12.2f}{ch:>10}")

if __name__ == '__main__':
    main()
