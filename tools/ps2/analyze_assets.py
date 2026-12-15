#!/usr/bin/env python3
"""PS2 budget analyzer for Thief resource archives (RES/*.crf).

Reports texture dimensions/formats (PSMT8/PSMT4 candidates, mip budget),
sound volume (PCM vs SPU-ADPCM), and movie volume.  Statistics only.

usage: analyze_assets.py <thief_install_dir> [-o report.json]
"""
import argparse, collections, json, os, struct, zipfile

def pcx_info(b):
    if len(b) < 128 or b[0] != 0x0A: return None
    bpp, = b[3:4]; x0, y0, x1, y1 = struct.unpack_from('<4H', b, 4); planes = b[65]
    w, h = x1 - x0 + 1, y1 - y0 + 1
    pal_used = None
    if bpp == 8 and planes == 1:
        # decode RLE to count palette entries actually used (PSMT4 candidates)
        out = bytearray(); i = 128; n = w * h
        while len(out) < n and i < len(b):
            c = b[i]; i += 1
            if c >= 0xC0 and i < len(b):
                out += bytes([b[i]]) * (c & 0x3F); i += 1
            else:
                out.append(c)
        pal_used = len(set(out[:n]))
    return w, h, bpp * planes, pal_used

def gif_info(b):
    if b[:3] != b'GIF': return None
    w, h, flags = struct.unpack_from('<HHB', b, 6)
    return w, h, 8, None

def wav_info(b):
    if b[:4] != b'RIFF' or b[8:12] != b'WAVE': return None
    i = 12; fmt = None; data = 0
    while i + 8 <= len(b):
        cid, sz = b[i:i+4], struct.unpack_from('<I', b, i + 4)[0]
        if cid == b'fmt ': fmt = struct.unpack_from('<HHIIHH', b, i + 8)
        if cid == b'data': data = sz
        i += 8 + sz + (sz & 1)
    return fmt, data

def pow2(n):
    p = 1
    while p < n: p <<= 1
    return p

def tex_vram(w, h, bits):
    # GS needs power-of-two TW/TH; mip chain adds 1/3
    base = pow2(w) * pow2(h) * bits // 8
    return base, base * 4 // 3

def main():
    ap = argparse.ArgumentParser(); ap.add_argument('install'); ap.add_argument('-o', default='ps2_asset_report.json')
    a = ap.parse_args(); res = os.path.join(a.install, 'RES')
    rep = {}
    for crf in ('fam.crf', 'obj.crf', 'mesh.crf', 'intrface.crf', 'books.crf', 'bitmap.crf'):
        z = zipfile.ZipFile(os.path.join(res, crf))
        st = collections.Counter(); sizes = collections.Counter(); npot = 0; p4 = 0
        for i in z.infolist():
            ext = os.path.splitext(i.filename)[1].lower()
            if ext not in ('.pcx', '.gif'): continue
            b = z.read(i)
            info = pcx_info(b) if ext == '.pcx' else gif_info(b)
            if not info: continue
            w, h, bits, used = info
            st['count'] += 1
            st['rgba32_bytes'] += w * h * 4
            p8, p8m = tex_vram(w, h, 8); st['psmt8_bytes'] += p8; st['psmt8_mip_bytes'] += p8m
            if used is not None and used <= 16:
                p4 += 1; st['psmt4_bytes_saved'] += p8 // 2
            if pow2(w) != w or pow2(h) != h: npot += 1
            sizes[f'{w}x{h}'] += 1
        st['non_pow2'] = npot; st['psmt4_candidates'] = p4
        rep[crf] = dict(st, top_sizes=dict(sizes.most_common(8)))
    # sound
    z = zipfile.ZipFile(os.path.join(res, 'snd.crf'))
    s = collections.Counter(); fmts = collections.Counter()
    for i in z.infolist():
        if not i.filename.lower().endswith('.wav'): continue
        b = z.read(i); w = wav_info(b)
        if not w or not w[0]: continue
        (tag, ch, rate, _, _, bps), data = w
        fmts[f'tag{tag}/{ch}ch/{rate}Hz/{bps}bit'] += 1
        if tag == 1:
            samples = data // (ch * bps // 8)
        else:  # IMA ADPCM ~4 bits/sample
            samples = data * 2 // ch
        s['files'] += 1; s['seconds'] += samples / rate; s['bytes_disk'] += len(b)
        s['spu_adpcm_bytes'] += ch * ((samples + 27) // 28) * 16
        s['pcm16_bytes'] += samples * ch * 2
    rep['snd.crf'] = dict(s, formats=dict(fmts.most_common(10)))
    mv = os.path.join(a.install, 'MOVIES')
    rep['movies'] = {'files': len(os.listdir(mv)), 'bytes': sum(os.path.getsize(os.path.join(mv, f)) for f in os.listdir(mv))}
    json.dump(rep, open(a.o, 'w'), indent=1)
    for k, v in rep.items():
        print(k, {kk: (round(vv / 2**20, 2) if isinstance(vv, (int, float)) and 'bytes' in kk else vv) for kk, vv in v.items()})

if __name__ == '__main__':
    main()
