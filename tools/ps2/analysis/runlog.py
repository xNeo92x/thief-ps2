#!/usr/bin/env python3
"""Evaluates the console output of a run on the PS2. The lines need the time in front:

  tools/ps2/run_ps2link.sh 2>&1 | awk '{print strftime("%T"), $0; fflush()}' > run.log

runlog.py sum LOG [FROM]              one line per 10 s: frame rate, worst frame, sound, files, heap
runlog.py stat LOG FROM TO            average, worst tenth, frames of 50 ms and more ("hitches")
runlog.py zones LOG FROM TO [NAME...] ms per second / calls per second of the zones, biggest first
runlog.py hitch LOG FROM [TO]         what the long frames consist of (needs [hitch] lines)

FROM and TO are times as in the log, e.g. 15:22:00."""
import collections, re, sys

def lines(f, a='00:00:00', b='99'):
    for l in open(f, errors='replace'):
        if re.match(r'\d\d:\d\d:\d\d', l) and a <= l[:8] <= b: yield l[:8], l

def summary(f, a='00:00:00'):
    d = collections.OrderedDict()
    for t, l in lines(f, a):
        x = d.setdefault(t[:7] + '0', dict(fps=[], mx=0, h=0, mix=[], v=0, st=0, fail=0, fs='', snd='', heap=''))
        if m := re.search(r'\[gs\] frames=(\d+).*max=(\d+)ms hitches=(\d+)', l): x['fps'].append(int(m[1])); x['mx'] = max(x['mx'], int(m[2])); x['h'] += int(m[3])
        if m := re.search(r'voices avg=(\d+) max=(\d+).*mixus=(\d+)', l): x['mix'].append(int(m[3]) / 1000); x['v'] = max(x['v'], int(m[2]))
        x['st'] += 'stream from disc' in l; x['fail'] += bool(re.search(r'fail |no memory|failed \(', l))
        if m := re.search(r'heap walk=(\w+) free=(\d+)K in (\d+).*largest=(\d+)K.*end=(\S+)', l): x['heap'] = f'{m[1]} free {m[2]}K in {m[3]}, largest {m[4]}K'
        if m := re.search(r'\[fs\] reads=(\d+) bytes=(\d+)K bufhits=\d+ seeks=(\d+) walked=(\d+)MB', l): x['fs'] = f'reads {m[1]} {m[2]}K seeks {m[3]} way {m[4]}M'
        if m := re.search(r'slots=(\d+) max=(\d+) of \d+, heap blocks=(\d+)', l): x['snd'] = f'slots {m[2]} heap {m[3]}'
    for k, x in d.items():
        if not x['fps']: continue
        s = sorted(x['fps'])
        print(f"{k} fps {sum(s) / len(s):4.0f} min {s[0]:2d} | max {x['mx']:5d} ms, hitches {x['h']:3d} | voices {x['v']:2d} mix {sum(x['mix']) / max(1, len(x['mix'])):4.1f} ms/s streams {x['st']:2d} | {x['fs']:34} | {x['snd']:15} | {x['heap']} {'FAILED ' + str(x['fail']) if x['fail'] else ''}")

def stat(f, a, b):
    fps, mx, h = [], [], 0
    for t, l in lines(f, a, b):
        if m := re.search(r'\[gs\] frames=(\d+) async=\d+ avgwork=\d+ms max=(\d+)ms hitches=(\d+)', l): fps.append(int(m[1])); mx.append(int(m[2])); h += int(m[3])
    n = len(fps); s = sorted(fps)
    if not n: sys.exit('no [gs] frames lines in that time')
    print('%d s: average %.1f fps, worst tenth under %d, under 30: %d s; hitches %d = %.0f per minute, seconds with one over 100 ms: %d, longest %d ms' % (n, sum(fps) / n, s[n // 10], sum(x < 30 for x in fps), h, h * 60 / n, sum(x > 100 for x in mx), max(mx)))

def zones(f, a, b, *want):
    acc = collections.defaultdict(lambda: [0.0, 0]); ts = set()
    for t, l in lines(f, a, b):
        if '[zone]' not in l: continue
        ts.add(t)
        for m in re.finditer(r'([A-Za-z][\w:+.\- /]*?)=(\d+(?:\.\d+)?)/(\d+)', l.split('[zone]')[1]): z = acc[m[1].strip()]; z[0] += float(m[2]); z[1] += int(m[3])
    n = max(1, len(ts)); rows = sorted(((v[0] / n, v[1] / n, k) for k, v in acc.items() if not want or any(w in k for w in want)), reverse=True)
    print(f'{n} reports'); print('  '.join(f'{k}={ms:.0f}/{c:.0f}' for ms, c, k in rows[:60]))

def hitch(f, a, b='99'):
    H = []
    for t, l in lines(f, a, b):
        if m := re.search(r'\[hitch\] (\d+) ms:(.*)', l): H.append((int(m[1]), {k.strip(): int(v) for k, v, c in re.findall(r' ([^=]+?)=(\d+)/(\d+)', m[2])}))
    n = collections.Counter('50-59' if x < 60 else '60-69' if x < 70 else '70-99' if x < 100 else '100-149' if x < 150 else '150 and more' for x, z in H)
    print(len(H), 'long frames, together', sum(x for x, z in H), 'ms', dict(n)); s = collections.defaultdict(list)
    for x, z in H:
        for k, v in z.items(): s[k].append(v)
    for k, v in sorted(s.items(), key=lambda x: -sum(x[1]))[:46]: print('%-32s in %3d frames  sum %6d ms  mean %5.1f  most %4d' % (k, len(v), sum(v), sum(v) / len(v), max(v)))

if __name__ == '__main__':
    run = {'sum': summary, 'stat': stat, 'zones': zones, 'hitch': hitch}.get(sys.argv[1] if len(sys.argv) > 2 else '')
    if not run: sys.exit(__doc__)
    try: run(*sys.argv[2:])
    except TypeError: sys.exit(__doc__)
