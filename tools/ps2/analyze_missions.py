#!/usr/bin/env python3
"""PS2 budget analyzer for Dark Engine missions (.mis).

Reads the user's own mission files and reports, per mission, the data that
drives PS2 cost: world-rep cell/poly counts, lightmap texel volume (static +
animated layers), texture-set size, and tag-block memory.  Output is a JSON
report plus a console table; nothing from the game data is copied out.

usage: analyze_missions.py <thief_install_dir> [-o report.json]
"""
import argparse, json, os, struct, sys, collections

# PS2 budgets used for flagging (see docs/ps2-port.md)
EE_RAM = 32 * 1024 * 1024
GS_VRAM = 4 * 1024 * 1024
GS_TEX_BUDGET = 4 * 1024 * 1024 - 2 * 640 * 448 * 4 // 2 - 640 * 448 * 3  # ~2.3MB after fb/zb

def read_tags(path):
    with open(path, 'rb') as f:
        data = f.read()
    table_off = struct.unpack_from('<I', data, 0)[0]
    n = struct.unpack_from('<I', data, table_off)[0]
    tags = {}
    for i in range(n):
        lab, off, size = struct.unpack_from('<12sIi', data, table_off + 4 + i * 20)
        tags[lab.split(b'\0')[0].decode('latin1')] = (off, size)
    return data, tags

class R:
    def __init__(self, b, o): self.b, self.o = b, o
    def u(self, fmt):
        v = struct.unpack_from('<' + fmt, self.b, self.o); self.o += struct.calcsize('<' + fmt); return v
    def skip(self, n): self.o += n

UNIFORM_TOL = 2      # 8-bit levels; below visible banding after GS modulate
BILINEAR_TOL = 3

def classify_lightmap(data, off, w, h, stride):
    """'uniform'  -> replace with constant vertex colour (no texture)
    'bilinear' -> reproducible by Gouraud colours at the 4 corners
    'textured' -> needs a real lightmap texel page"""
    rows = [data[off + y * stride: off + y * stride + w] for y in range(h)]
    lo = min(min(r) for r in rows); hi = max(max(r) for r in rows)
    if hi - lo <= UNIFORM_TOL:
        return 'uniform'
    if w >= 2 and h >= 2:
        c00, c10, c01, c11 = rows[0][0], rows[0][w-1], rows[h-1][0], rows[h-1][w-1]
        err = 0
        for y in range(h):
            fy = y / (h - 1)
            a = c00 + (c01 - c00) * fy; b = c10 + (c11 - c10) * fy
            row = rows[y]
            for x in range(w):
                e = abs(a + (b - a) * (x / (w - 1)) - row[x])
                if e > err:
                    err = e
                    if err > BILINEAR_TOL:
                        return 'textured'
        return 'bilinear'
    return 'textured'

def parse_wr(data, off, kind):
    r = R(data, off + 24)  # skip block header
    if kind == 'WREXT':
        # WREXT: unk(4) version(4) flags(4) lm_format(4) lm_scale(4)
        r.skip(4); _, flags, lmfmt, lmscale = r.u('iIii')
        lm_bpp = 4 if lmfmt else 2
        rinfo = 52
    else:
        lm_bpp = 1 if kind == 'WR' else 2
        rinfo = 48
    minor = struct.unpack_from('<I', data, off + 16)[0]
    if minor >= 23 or kind == 'WREXT':
        r.skip(4)  # serialized size header (kSizeHeader)
    ncells, = r.u('i')
    st = collections.Counter()
    tex_use = collections.Counter()
    lm_dims = collections.Counter()
    anim_cells = 0
    for _ in range(ncells):
        nv, npoly, nrend, nport, nplane, medium, flags, pvl, nvlist, nanim, motion = r.u('BBBBBBBiHBB')
        r.skip(16)  # sphere
        r.skip(nv * 12)
        polys = [r.u('BBBBHBB') for _ in range(npoly)]
        for i in range(nrend):
            if kind == 'WREXT':
                rec = r.u('3f3f ff H H f 3f'.replace(' ', ''))
                tex_use[rec[8]] += 1
            else:
                rec = r.u('3f3fHHBBhf3f')
                tex_use[rec[8]] += 1
        nvl, = r.u('i'); r.skip(nvl)
        r.skip(nplane * 16)
        if nanim: r.skip(nanim * 2); anim_cells += 1
        lms = [r.u('hhhBBIII') for _ in range(nrend)]
        for (bu, bv, row, h, w, _, _, mask) in lms:
            layers = 1 + bin(mask).count('1')
            stride = w if kind == 'WREXT' else row
            if lm_bpp == 1 and h and w:
                cls = classify_lightmap(data, r.o, w, h, stride)
                st['lm_' + cls] += 1
                st['lm_texels_' + cls] += h * w
                if cls == 'uniform' and mask == 0:
                    # exactly what the engine fast path (ptflatlm.c) skips
                    st['lm_engine_fastpath'] += 1
                    st['lm_texels_engine_fastpath'] += h * w
            r.skip(h * stride * layers * lm_bpp)
            st['lm_texels_static'] += h * w
            st['lm_texels_anim'] += h * w * (layers - 1)
            st['lm_polys_animated'] += 1 if layers > 1 else 0
            lm_dims[(max(w, h) + 7) // 8 * 8] += 1
        nli, = r.u('i'); r.skip(nli * 2)
        st['cells'] += 1
        st['polys'] += npoly
        st['portals'] += nport
        st['render_polys'] += nrend
        st['vertices'] += nv
        st['tris_est'] += sum(max(p[1] - 2, 0) for p in polys[:nrend])
        if medium == 2: st['water_cells'] += 1
        if flags & 64: st['fog_cells'] += 1
    st['anim_light_cells'] = anim_cells
    st['lightmap_bpp_disk'] = lm_bpp
    st['textures_used'] = len(tex_use)
    st['lm_size_hist'] = dict(sorted(lm_dims.items()))
    return dict(st)

def analyze(path):
    data, tags = read_tags(path)
    out = {'file': os.path.basename(path), 'bytes': len(data)}
    kind = next((k for k in ('WREXT', 'WRRGB', 'WR') if k in tags), None)
    out['wr_kind'] = kind
    if kind:
        out.update(parse_wr(data, tags[kind][0], kind))
    big = sorted(((s, t) for t, (o, s) in tags.items()), reverse=True)[:12]
    out['largest_tags'] = {t: s for s, t in big}
    # PS2 derived numbers
    st = out.get('lm_texels_static', 0); an = out.get('lm_texels_anim', 0)
    out['ps2'] = {
        # 8-bit luminance (Thief 1 lightmaps are mono) as PSMT8 w/ grey CLUT
        'lightmap_bytes_psmt8': st,
        'anim_lightmap_bytes_psmt8': an,
        # baked: anim layers folded into per-light 4-bit intensity masks
        'anim_lightmap_bytes_psmt4': an // 2,
        'tris_per_frame_est_visible_10pct': out.get('tris_est', 0) // 10,
    }
    return out

def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('install'); ap.add_argument('-o', default='ps2_mission_report.json')
    a = ap.parse_args()
    files = sorted(f for f in os.listdir(a.install) if f.lower().endswith('.mis'))
    rep = []
    hdr = f"{'mission':12}{'MB':>6}{'cells':>7}{'rpoly':>7}{'tris':>7}{'tex':>5}{'LM KB':>8}{'animLM KB':>10}{'anim%':>6}{'flat%':>7}{'bilin%':>7}{'LM KB baked':>12}{'engine skip%':>13}"
    print(hdr); print('-' * len(hdr))
    for f in files:
        try:
            m = analyze(os.path.join(a.install, f))
        except Exception as e:
            print(f, 'ERROR', e); continue
        rep.append(m)
        st, an = m.get('lm_texels_static', 0), m.get('lm_texels_anim', 0)
        print(f"{f:12}{m['bytes']/2**20:6.1f}{m.get('cells',0):7}{m.get('render_polys',0):7}{m.get('tris_est',0):7}"
              f"{m.get('textures_used',0):5}{st/1024:8.0f}{an/1024:10.0f}{100*an/max(st+an,1):6.1f}"
              f"{100*m.get('lm_uniform',0)/max(m.get('render_polys',1),1):7.1f}"
              f"{100*m.get('lm_bilinear',0)/max(m.get('render_polys',1),1):7.1f}"
              f"{m.get('lm_texels_textured',st)/1024:12.0f}"
              f"{100*m.get('lm_engine_fastpath',0)/max(m.get('render_polys',1),1):13.1f}")
    json.dump(rep, open(a.o, 'w'), indent=1)
    print('\nreport written to', a.o)

if __name__ == '__main__':
    main()
