#!/usr/bin/env python3
"""mesh.py MESH.CRF NAME...: the parts of creature meshes in the user's own mesh.crf:
materials, per joint segment its rigid (R) or stretchy (S) pieces with their number of
polygons, vertices and different weights. Without a name: the list of the meshes."""
import struct, sys, zipfile
def parse(data, name):
    h = struct.unpack_from('<4sIfIIBBBBHHHH9I', data, 0)
    (mid, ver, rad, flags, app, layout, segs, smatrs, smatsegs, pgons, verts, weights, pad,
     map_off, seg_off, smatr_off, smatseg_off, pgon_off, norm_off, vv_off, uvn_off, w_off) = h
    print(f'== {name}: ver {ver} layout {layout} segs {segs} smatrs {smatrs} smatsegs {smatsegs} pgons {pgons} verts {verts} weights {weights}')
    mapping = data[map_off:map_off+256]
    smsz = 40 if ver == 1 else 56
    mats = []
    for i in range(smatrs):
        o = smatr_off + i*smsz
        nm = data[o:o+16].split(b'\0')[0].decode('latin1')
        if ver == 1:
            handle, uv, typ, nss, ms, fl = struct.unpack_from('<IIBBBB', data, o+16)
        else:
            caps, alpha, illum, rent, handle, uv, typ, nss, ms, fl = struct.unpack_from('<IffIIIBBBB', data, o+16)
        mats.append((nm, typ))
    print('  mats', mats)
    ss = []
    for i in range(smatsegs):
        o = smatseg_off + i*16
        ss.append(struct.unpack_from('<6HHH', data, o))  # pgons, pgon_start, verts, vert_start, wstart, pad, smatr, seg
    pg = [struct.unpack_from('<3HHfHH', data, pgon_off + i*16) for i in range(pgons)]
    wts = [struct.unpack_from('<f', data, w_off + 4*i)[0] for i in range(weights)]
    vert_seg = {}
    tot_dw = 0; nstr = 0
    for s in range(segs):
        o = seg_off + s*20
        bbox, joint, nss, ms, fl = struct.unpack_from('<IBBBB', data, o)
        d = struct.unpack_from('<6H', data, o+8)
        chunks = [ss[mapping[ms+k]] for k in range(nss)]
        desc = []
        for c in chunks:
            np_, ps, nv, vs, ws, _, smatr, segid = c
            for v in range(vs, vs+nv): vert_seg[v] = (s, fl & 1)
            dw = ''
            if fl & 1:
                ww = [round(wts[ws+i], 4) for i in range(nv)]
                dws = sorted(set(ww)); tot_dw += len(dws); nstr += 1
                dw = f' w{len(dws)}:{dws[:6]}'
            desc.append(f'[m{smatr} p{np_} v{nv}{dw}]')
        print(f'  seg {s:2d} joint {joint:2d} {"S" if fl&1 else "R"} ' + ' '.join(desc))
    # polygon order and cross-segment use
    order = [p[3] for p in pg]
    runs = 1 + sum(1 for i in range(1, len(order)) if order[i] != order[i-1])
    cross = sum(1 for p in pg if len({vert_seg.get(v, (-1,0))[0] for v in p[:3]}) > 1)
    print(f'  material runs in pgon order: {runs}; pgons spanning segments: {cross}; stretchy chunks {nstr}, distinct weights total {tot_dw}')
    norms_used = len({p[5] for p in pg})
    print(f'  distinct norm idx {norms_used}, norm==index {sum(1 for i,p in enumerate(pg) if p[5]==i)}')
if __name__ == '__main__':
    if len(sys.argv) < 2: sys.exit(__doc__)
    z = zipfile.ZipFile(sys.argv[1])
    if len(sys.argv) == 2: print(' '.join(n for n in z.namelist() if n.lower().endswith('.bin')))
    for n in sys.argv[2:]: parse(z.read(n), n)
