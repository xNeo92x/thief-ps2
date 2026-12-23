#!/usr/bin/env python3
"""rep.py FILE EDITS.txt: exact replacements that keep the file's line ends.

Most of the engine's sources have CRLF, some LF; git shows a whole file as changed when an
editor flips them. EDITS.txt holds blocks of this form, each old text has to occur once:

<<<<
old
====
new
>>>>"""
import sys,re
if len(sys.argv)!=3: sys.exit(__doc__)
path,edits=sys.argv[1],sys.argv[2]
raw=open(path,'rb').read()
crlf=raw.count(b'\r\n')
lf=raw.count(b'\n')-crlf
if crlf and lf: print(f'note: mixed line ends crlf={crlf} lf={lf}')
use=crlf>lf
text=raw.decode('latin-1')
norm=text.replace('\r\n','\n')
if use and lf:
    # remember lines that had a bare LF
    bare={i for i,l in enumerate(text.split('\n')[:-1]) if not l.endswith('\r')}
blocks=re.findall(r'<<<<\n(.*?)\n====\n(.*?)\n?>>>>',open(edits,encoding='utf-8').read(),re.S)
if not blocks: sys.exit('no edit blocks')
for old,new in blocks:
    new_l=new.encode('utf-8').decode('latin-1')
    old_l=old.encode('utf-8').decode('latin-1')
    n=norm.count(old_l)
    if n!=1: sys.exit(f'ERROR: {n} matches for:\n{old[:300]}')
    norm=norm.replace(old_l,new_l)
out=norm.replace('\n','\r\n') if use else norm
if use and lf: print('note: all line ends now CRLF')
open(path,'wb').write(out.encode('latin-1'))
print(f'{path}: {len(blocks)} edit(s) ok ({"CRLF" if use else "LF"})')
