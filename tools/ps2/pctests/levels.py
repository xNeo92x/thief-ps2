#!/usr/bin/env python3
"""Reads the levels of the user's own copy of the game (never commit the output).

levels.py dump MISSION OUT       cells and BSP in a flat form for the C++ tests
levels.py lightmaps MISSION      polygons that end on the border of their lightmap,
                                 and corners that are read from a neighbour's
levels.py big MISSION...         lightmaps over 64 texels
levels.py tjunctions MISSION     corners that lie on another polygon's edge"""
import collections, math, random, struct, sys

def toc(b):
    off, = struct.unpack_from('<I', b, 0); n, = struct.unpack_from('<I', b, off); r = {}
    for i in range(n):
        name, o, l = struct.unpack_from('<12sII', b, off + 4 + i * 20); r[name.split(b'\0')[0].decode('latin-1')] = (o, l)
    return r

def load(path):
    """The cells of a level (chunk WR 0.23): corners, polygons, planes, lightmaps."""
    b = open(path, 'rb').read(); o, l = toc(b)['WR']; p = o + 24
    size, n = struct.unpack_from('<Ii', b, p); p += 8; cells = []
    for ci in range(n):
        nv, np_, nr, npp, npl, med, fl, pvl, nvl, nal, mi, cx, cy, cz, rad = struct.unpack_from('<7BiHBB4f', b, p); p += 31
        c = dict(id=ci, medium=med, flags=fl, center=(cx, cy, cz), rad=rad)
        c['v'] = [struct.unpack_from('<3f', b, p + 12 * i) for i in range(nv)]; p += 12 * nv
        c['poly'] = [struct.unpack_from('<BBBBHBB', b, p + 8 * i) for i in range(np_)]; p += 8 * np_
        c['r'] = []
        for i in range(nr):
            f = struct.unpack_from('<6f2H2Bh4f', b, p); p += 48
            c['r'].append(dict(u=f[0:3], v=f[3:6], ub=f[6], vb=f[7], tex=f[8], anchor=f[9], mag=f[11], center=f[12:15]))
        k, = struct.unpack_from('<i', b, p); p += 4; vl = b[p:p + k]; p += k
        c['plane'] = [struct.unpack_from('<4f', b, p + 16 * i) for i in range(npl)]; p += 16 * npl
        c['anim'] = struct.unpack_from('<%dH' % nal, b, p); p += 2 * nal
        c['l'] = []
        for i in range(nr):
            bu, bv, row, h, w, d1, d2, mask = struct.unpack_from('<hhhBBIII', b, p); p += 20
            c['l'].append(dict(bu=bu, bv=bv, row=row, h=h, w=w, mask=mask))
        for q in c['l']:
            layers = 1 + bin(q['mask']).count('1'); m = q['h'] * q['row']
            q['layers'] = [b[p + m * i:p + m * i + m] for i in range(layers)]; p += m * layers
        k, = struct.unpack_from('<i', b, p); p += 4; c['lights'] = struct.unpack_from('<%dH' % k, b, p); p += 2 * k
        s = 0; c['idx'] = []; c['vl'] = vl
        for q in c['poly']: c['idx'].append(list(vl[s:s + q[1]])); s += q[1]
        c['np'], c['nr'], c['npp'] = np_, nr, npp; cells.append(c)
    return cells, b, p, o + 24 + l

def dump(path, out):
    cells, b, p, end = load(path); w = [struct.pack('<i', len(cells))]
    for c in cells:
        w.append(struct.pack('<8i4f', len(c['v']), c['np'], c['nr'], c['npp'], len(c['plane']), len(c['vl']), c['medium'], len(c['lights']), *c['center'], c['rad']))
        w += [struct.pack('<3f', *v) for v in c['v']] + [struct.pack('<BBBBHBB', *q) for q in c['poly']] + [struct.pack('<4f', *q) for q in c['plane']]
        w.append(c['vl'] + b'\0' * (-len(c['vl']) % 4) + struct.pack('<%di' % len(c['lights']), *c['lights']))
    ne, = struct.unpack_from('<i', b, p); ex = b[p:p + 4 + 16 * ne]; p += len(ex)
    nb, = struct.unpack_from('<i', b, p); bsp = b[p:p + 4 + 20 * nb]; p += len(bsp); w += [ex, bsp]
    n, dyn = struct.unpack_from('<ii', b, p) if p + 8 <= end else (0, 0); p += 8
    lights = [struct.unpack_from('<3f', b, p + 40 * i) for i in range(n)] if 0 < n < 5000 and p + 40 * n <= end else []
    w.append(struct.pack('<i', len(lights)) + b''.join(struct.pack('<3f', *x) for x in lights)); open(out, 'wb').write(b''.join(w))
    print(path.split('/')[-1], len(cells), 'cells', ne, 'extra planes', nb, 'bsp nodes', len(lights), 'lights')

def lightmaps(path):
    """The mapping of ps2wr_draw_cell and lm_inset (porthw.c) in single precision."""
    import numpy as np
    F = np.float32; random.seed(5); cells = load(path)[0]; lit = border = 0; st = [[0, 0], [0, 0]]
    t2 = lambda n: F(2.0 ** n)
    for c in cells:
        V = np.array(c['v'], F)
        for i, r in enumerate(c['r']):
            m = c['l'][i]
            if r['tex'] >= 249 or not m['w'] or not m['h'] or m['w'] > 64 or m['h'] > 64: continue
            P = V[c['idx'][i]]; u = np.array(r['u'], F); v = np.array(r['v'], F); D = P - P[r['anchor']]
            wl = random.choice((5, 6, 7, 8)); us = t2(6 - wl); uv = F(u @ v); u2 = F(u @ u); v2 = F(v @ v)
            ub = F(F(r['ub'] / 4096) * us); vb = F(F(r['vb'] / 4096) * us)
            if uv == 0: ue = u * F(us / u2); ve = v * F(us / v2)
            else:
                den = F(F(1) / F(F(u2 * v2) - F(uv * uv))); k = F(F(us * den) * uv)
                ue = F(F(v2 * us) * den) * u - k * v; ve = F(F(u2 * us) * den) * v - k * u
            tu = (D[:, 0] * ue[0] + D[:, 1] * ue[1] + D[:, 2] * ue[2] + ub).astype(F); tv = (D[:, 0] * ve[0] + D[:, 1] * ve[1] + D[:, 2] * ve[2] + vb).astype(F)
            lay = np.frombuffer(m['layers'][0], np.uint8); hit = False
            for ins in (0, 1):
                for t, n, b in ((tu, m['w'], m['bu']), (tv, m['h'], m['bv'])):
                    e0 = random.randint(0, 64 - n); s = F(1) - F(F(1 / 16) / F(n - 1)) if ins and n > 1 else F(1); o = F(1 / 16 if n > 1 else 1 / 32) if ins else F(0)
                    pos = ((t * F(t2(wl - 10) * s) + F(F(F(F(e0) + F(0.5) + o) - F(F(b) * s)) * t2(-6))).astype(np.float64) * 64) - 0.5 - e0
                    q = np.floor(pos * 16) / 16          # the GS filters in steps of 1/16 texel and rounds down
                    st[ins][0] += len(pos); st[ins][1] += int(((q < 0) | (q > n - 1)).sum()); hit |= not ins and bool(abs(pos.min()) < 0.004 or abs(pos.max() - (n - 1)) < 0.004)
            if int(lay.max()) - int(lay.min()) > 2 or m['mask']: lit += 1; border += hit
    print('%s: %d of %d lit polygons end on the border of their lightmap; corners read from outside: original %d, port %d of %d' % (path.split('/')[-1], border, lit, st[0][1], st[1][1], st[1][0]))
    return st[1][1] != 0

def big(paths):
    for path in paths:
        n = collections.Counter(r['tex'] for c in load(path)[0] for r, m in zip(c['r'], c['l']) if m['w'] > 64 or m['h'] > 64)
        print(path.split('/')[-1], 'lightmaps over 64 texels:', sum(n.values()), 'textures', dict(n))

def tjunctions(path, eps=0.02):
    cells = load(path)[0]; grid = collections.defaultdict(set); polys = []; cell = lambda v: tuple(math.floor(x / 4) for x in v); found = edges = 0
    for c in cells:
        for i in range(c['nr']):
            P = [c['v'][k] for k in c['idx'][i]]; polys.append(P)
            for v in P: grid[cell(v)].add(tuple(round(x, 3) for x in v))
    for P in polys:
        for a, b in zip(P, P[1:] + P[:1]):
            d = [b[k] - a[k] for k in range(3)]; L2 = sum(x * x for x in d); edges += 1
            if L2 < 1e-8: continue
            L = math.sqrt(L2); lo = cell([min(a[k], b[k]) - eps for k in range(3)]); hi = cell([max(a[k], b[k]) + eps for k in range(3)])
            for g in ((x, y, z) for x in range(lo[0], hi[0] + 1) for y in range(lo[1], hi[1] + 1) for z in range(lo[2], hi[2] + 1)):
                for v in grid.get(g, ()):
                    w = [v[k] - a[k] for k in range(3)]; t = sum(w[k] * d[k] for k in range(3)) / L2
                    if t * L > 2 * eps and (1 - t) * L > 2 * eps and sum((w[k] - t * d[k]) ** 2 for k in range(3)) < eps * eps: found += 1
    print(path.split('/')[-1], len(polys), 'polygons', edges, 'edges', found, 'T-junctions')

if __name__ == '__main__':
    a = sys.argv[1:]
    if len(a) < 2: sys.exit(__doc__)
    sys.exit({'dump': lambda: dump(a[1], a[2]), 'lightmaps': lambda: lightmaps(a[1]), 'big': lambda: big(a[1:]), 'tjunctions': lambda: tjunctions(a[1])}[a[0]]() or 0)
