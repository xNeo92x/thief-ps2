#!/usr/bin/env python3
"""Reads objects of the user's own copy of the game: a mission together with DARK.GAM.

objects.py MISSION chunks              the parts of the file and their sizes
objects.py MISSION tree [NAME|ID]      archetypes below one (default: all roots)
objects.py MISSION find TEXT           objects and archetypes whose name contains the text
objects.py MISSION show ID...          name, place, model, scripts ... with everything inherited

DARK.GAM is looked up next to the mission. Archetypes have negative numbers."""
import os, struct, sys

def toc(b):
    off, = struct.unpack_from('<I', b, 0); n, = struct.unpack_from('<I', b, off); r = {}
    for i in range(n):
        name, o, l = struct.unpack_from('<12sII', b, off + 4 + i * 20); r[name.split(b'\0')[0].decode('latin-1')] = (o, l)
    return r

class Data:
    def __init__(s, path):
        s.b = open(path, 'rb').read(); s.t = toc(s.b); s.cache = {}; s.par = {}; s.kids = {}
        c = s.chunk('L$MetaProp')
        for i in range(0, len(c) - 13, 14):
            _, a, b, _ = struct.unpack_from('<IiiH', c, i); s.par.setdefault(a, []).append(b); s.kids.setdefault(b, []).append(a)
    def chunk(s, name):
        if name not in s.t: return b''
        o, l = s.t[name]; return s.b[o + 24:o + 24 + l]
    def props(s, name):
        if name not in s.cache:
            c = s.chunk(name); d = s.cache[name] = {}; p = 0
            while p + 8 <= len(c): o, l = struct.unpack_from('<iI', c, p); d[o] = c[p + 8:p + 8 + l]; p += 8 + l
        return s.cache[name]

def text(v): return v.split(b'\0')[0].decode('latin-1')
def floats(v, n, o=0): return ' '.join('%.2f' % x for x in struct.unpack_from('<%df' % n, v, o))
DECODE = {
    'P$ModelName': lambda v: text(v), 'P$Scripts': lambda v: ' '.join(x.decode('latin-1') for x in v.split(b'\0') if len(x) > 1), 'P$Scale': lambda v: floats(v, 3),
    'P$Position': lambda v: 'at %s cell %d facing %s' % (floats(v, 3), struct.unpack_from('<h', v, 12)[0], ' '.join('%.0f' % (x * 360 / 65536) for x in struct.unpack_from('<3H', v, 16))),
    'P$PhysDims': lambda v: 'radius %s offset %s size %s' % (floats(v, 2), floats(v, 6, 8), floats(v, 3, 32)), 'P$PhysType': lambda v: ' '.join(map(str, struct.unpack('<%dI' % (len(v) // 4), v[:len(v) // 4 * 4]))),
    'P$PhysAttr': lambda v: 'gravity %s %% ...' % floats(v, 1), 'P$RenderTyp': lambda v: str(struct.unpack_from('<I', v)[0])}

def main(path, what, *args):
    m = Data(path); g = next((Data(os.path.join(os.path.dirname(path) or '.', f)) for f in os.listdir(os.path.dirname(path) or '.') if f.lower() == 'dark.gam'), m)
    def name(o):
        v = m.props('P$SymName').get(o) or g.props('P$SymName').get(o); return v[4:].split(b'\0')[0].decode('latin-1') if v else '?'
    ids = set(m.props('P$SymName')) | set(g.props('P$SymName')); parents = lambda o: (m.par.get(o, []) + g.par.get(o, []))
    if what == 'chunks':
        for k, (o, l) in sorted(m.t.items()): print('%-12s %9d' % (k, l))
    elif what == 'find':
        for o in sorted(ids):
            if args[0].lower() in name(o).lower(): print(o, name(o))
    elif what == 'tree':
        def tree(o, d=0):
            print('  ' * d + '%s (%d)' % (name(o), o))
            for k in sorted(set(k for k in g.kids.get(o, []) + m.kids.get(o, []) if k < 0), reverse=True): tree(k, d + 1)
        for o in ([o for o in ids if args and (str(o) == args[0] or name(o).lower() == args[0].lower())] if args else sorted((o for o in ids if o < 0 and not parents(o)), reverse=True)): tree(o)
    elif what == 'show':
        for a in args:
            todo, seen = [(int(a), 0)], set()
            while todo:
                o, d = todo.pop(0)
                if o in seen: continue
                seen.add(o); print('  ' * d + '%s (%d)' % (name(o), o))
                for p in sorted(set(m.t) | set(g.t)):
                    v = m.props(p).get(o) or g.props(p).get(o) if p.startswith('P$') else None
                    if v and p != 'P$SymName': print('  ' * d + '    %-12s %s' % (p, DECODE[p](v) if p in DECODE else v[:32].hex() + ('...' if len(v) > 32 else '')))
                todo = [(x, d + 1) for x in parents(o)] + todo
    else: sys.exit(__doc__)

if __name__ == '__main__':
    if len(sys.argv) < 3: sys.exit(__doc__)
    try: main(*sys.argv[1:])
    except BrokenPipeError: pass
