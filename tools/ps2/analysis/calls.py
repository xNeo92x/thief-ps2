#!/usr/bin/env python3
"""Looks through the code of a PS2 program (build-ps2/thief.elf); PS2DEV as for the build.

calls.py doubles ELF [COUNT]    functions that call the software routines for doubles, most calls first
calls.py who ELF NAME...        which functions call these (names as nm -C prints them, without arguments)"""
import collections, os, re, subprocess, sys

BIN = os.path.join(os.environ.get('PS2DEV', os.path.expanduser('~/ps2dev')), 'ee/bin/mips64r5900el-ps2-elf-')
DOUBLE = ['__%s' % x for x in 'adddf3 subdf3 muldf3 divdf3 negdf2 extendsfdf2 truncdfsf2 fixdfsi fixunsdfsi floatsidf floatunsidf floatdidf floatundidf fixdfdi fixunsdfdi gtdf2 gedf2 ltdf2 ledf2 eqdf2 nedf2 unorddf2'.split()]

def out(*a): return subprocess.run([BIN + a[0], *a[1:]], capture_output=True, text=True, errors='replace').stdout.splitlines()

def calls(elf, want):
    names, target = {}, {}
    for l in out('nm', '-C', elf):
        p = l.split(' ', 2)
        if len(p) == 3 and p[1] in 'tTwW':
            names.setdefault(int(p[0], 16), p[2])
            for w in want:
                if p[2] == w or p[2].startswith(w + '('): target[int(p[0], 16)] = w
    cur, count = None, collections.defaultdict(collections.Counter); p = subprocess.Popen([BIN + 'objdump', '-d', '--no-show-raw-insn', elf], stdout=subprocess.PIPE, text=True, errors='replace')
    for l in p.stdout:
        if m := re.match(r'([0-9a-f]{8}) <', l): cur = int(m[1], 16)
        elif (m := re.search(r'\t(?:jal|j|bal)\s+(?:0x)?([0-9a-f]+)\b', l)) and int(m[1], 16) in target: count[names.get(cur, hex(cur or 0))][target[int(m[1], 16)]] += 1
    return count

if __name__ == '__main__':
    a = sys.argv[1:]
    if len(a) < 2 or a[0] not in ('doubles', 'who') or (a[0] == 'who' and len(a) < 3): sys.exit(__doc__)
    c = calls(a[1], DOUBLE if a[0] == 'doubles' else a[2:]); rows = sorted(c.items(), key=lambda x: -sum(x[1].values()))
    print(len(c), 'functions,', sum(sum(x.values()) for x in c.values()), 'calls')
    for f, x in rows[:int(a[2]) if a[0] == 'doubles' and len(a) > 2 else 60]: print('%4d  %s  (%s)' % (sum(x.values()), f[:100], ' '.join('%s %d' % (k.strip('_'), n) for k, n in x.most_common(5))))
