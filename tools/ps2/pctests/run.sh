#!/bin/bash
# run.sh [test...]: builds the PC tests in build-ps2-tests/ and runs them (all
# of them without a name). See ../README.md.
T=$(cd "$(dirname "$0")" && pwd)
set -o pipefail   # a test whose output goes through grep must still fail
export LC_ALL=C ASAN_OPTIONS=detect_leaks=0:alloc_dealloc_mismatch=0
export ROOT=$(cd "$T/../../.." && pwd); export B=${BUILD:-$ROOT/build-ps2-tests} THIEF_DATA=${THIEF_DATA:-$HOME/thief_gold}
JOBS=${JOBS:-8}
OLD=8ed88d8      # the last commit before builds 371-376, for old against new
SAN="-O1 -fsanitize=address,undefined -fno-sanitize=alignment,vptr"
L=$ROOT/libsrc; O=$ROOT/src
FREE="aim sky fastfile mixer alloc levelmem widen donors fuzz input dirs"   # need no game data
DATA="archive sound scripts rays cracks lightmaps"                         # read the user's own copy

die() { echo "ERROR: $*"; exit 2; }
# compile: lines "OUT SOURCE [flags]" on stdin, several at a time
compile() { xargs -P "$JOBS" -I{} sh -c "bash '$T/cc.sh' {} || echo 'failed: {}'" 2>&1 | grep -E 'error|failed:' | cut -c1-300 | head -n 12 > "$B/$1.err"; [ -s "$B/$1.err" ] && { cat "$B/$1.err"; exit 2; }; return 0; }
# old FOLDER PATH...: files as they were before builds 371-376
old() { local d=$B/$1 f; shift; mkdir -p "$d"; for f in "$@"; do git -C "$ROOT" show "$OLD:$f" > "$d/$(basename "$f")" || die "git show $OLD:$f"; done; }
# side by side: wait for every background job, fail if one failed
all() { local r=0 p; for p in $(jobs -p); do wait "$p" || r=1; done; return $r; }
levels() { mkdir -p "$B/levels"; for m in "$@"; do local f; f=$(find "$THIEF_DATA" -maxdepth 1 -iname "$m.mis" | head -n 1); [ "$f" ] || die "$m.mis not found"; [ -s "$B/levels/$m.bin" ] || python3 -I "$T/levels.py" dump "$f" "$B/levels/$m.bin" > /dev/null || die "$m.mis"; done; }

# The parts of the engine the archive, folder, input and sound tests link.
engine() {
   mkdir -p "$B/engine"
   { for f in storezip zipstrm storbase zipstfct pathutil resstr storedir storeman search defstfct resutil; do echo "$B/engine/$f.o $L/namedres/$f.cpp $SAN"; done
     echo "$B/engine/filestrm.o $L/namedres/filestrm.cpp $SAN -include $T/shim/io.h"; echo "$B/engine/fastshim.o $T/fastshim.cpp $SAN"
     for f in "$L"/cpptools/{str,hashset,filesystem,growblk,hashpp,dynarray,dynfunc,dynarsrv,pdynarr,dlist}.cpp "$L"/comtools/*.cpp "$L"/lgalloc/*.c* \
       "$L"/lg/{appagg,coremutx,crc32,datapath,hashfns,lgassert,lglog,memreq,timings}.cpp "$L"/lg/{bugtrak,dbg,dbgcfg,dpathdir,exit,lgprntf,lgsprntf,memstat,stack,tmpalloc}.c \
       "$L"/dstruct/*.c "$L"/compapis/genguid1.c "$L"/mprintf/mprintf.c "$O"/camguids.c "$ROOT"/3rdparty/zlib/contrib/blast/blast.c; do b=$(basename "$f"); echo "$B/engine/${b%.*}.o $f $SAN"; done
   } | compile engine || exit 2
   POSIX=1 bash "$T/cc.sh" "$B/engine/platform_posix.o" "$L/platform/platform_posix.cpp" $SAN || exit 2
   rm -f "$B/libengine.a"; ar rcs "$B/libengine.a" "$B"/engine/*.o
}

t_aim() { g++ -O2 -w -fsanitize=address,undefined -I"$O/dark" "$T/aimtest.cpp" -o "$B/aim" && "$B/aim"; }
t_sky() { gcc -O1 -w -fsanitize=address,undefined -I"$O/portal" "$T/skytest.c" -o "$B/sky" -lm || return 2; for s in 1 2 3; do "$B/sky" 40000 $s & done; all; }
t_fastfile() { gcc -g -O1 -w -fsanitize=address,undefined -fno-sanitize=alignment -I"$O/entry/iop" -o "$B/fastfile" "$T/fastfiletest.c" && "$B/fastfile"; }
t_mixer() {
   local s='s/IMAADPCM/OldIMAADPCM/g; s/DecompressIMABlockPartial/OldDecompressPartial/g; s/DecompressIMABlock\b/OldDecompressBlock/g'
   old mixer libsrc/sndutil/imaadpcm.cpp libsrc/sndutil/imaadpcm.h; cd "$B/mixer" || return 2
   tr -d '\r' < imaadpcm.cpp | sed -e "$s" -e 's/#include "imaadpcm.h"/#include "old_imaadpcm.h"/' > old_imaadpcm.cpp; tr -d '\r' < imaadpcm.h | sed -e "$s" -e 's/IMAADPCM_H/OLD_IMAADPCM_H/g' > old_imaadpcm.h; rm imaadpcm.*
   g++ -std=c++17 -O2 -w -include "$T/shim/lgstub.h" -I. -I"$T/shim" -I"$L/sound" -I"$L/sndutil" "$T/mixtest.cpp" old_imaadpcm.cpp "$L/sndutil/imaadpcm.cpp" -o mixer && ./mixer
}
t_alloc() {   # the allocator on a simulated heap; the cycle counter is taken out
   mkdir -p "$B/alloc"; { echo 'void *t_sbrk(int);'; sed 's/__asm__ volatile("mfc0 %0, $9" : "=r"(\(t[01]\)));/\1 = 0;/' "$O/entry/ps2_alloc.c"
   echo 'unsigned T_max(void) { return kMaxSmall; } unsigned T_class_bytes(size_t n) { return class_size(class_of(n)); } unsigned T_leak_live(void) { return g_leakLive; }'; } > "$B/alloc/alloc.c"
   gcc -std=gnu11 -O2 -g -w -I"$T/shim" -Dmemalign=t_memalign -Dsbrk=t_sbrk -fsanitize=undefined -c -o "$B/alloc/alloc.o" "$B/alloc/alloc.c" && g++ -std=c++17 -O2 -g -o "$B/alloc/test" "$T/alloctest.cpp" "$B/alloc/alloc.o" -fsanitize=undefined || return 2
   for part in 0 1 2 11 12; do "$B/alloc/test" $part & done; all
}
cut_out() { python3 -I - "$1" "$2" "$3" "$4" <<'P'
import sys
t=open(sys.argv[1],encoding='latin-1').read().replace('\r',''); a=t.index(sys.argv[2]); open(sys.argv[4],'w',encoding='latin-1').write(t[a:t.index(sys.argv[3],a)])
P
}
t_levelmem() { mkdir -p "$B/levelmem"; cut_out "$O/sim/wrloop.cpp" 'static struct sMemBuffer' $'#ifndef SHIP\nstatic void wrAllocPrintOverflow' "$B/levelmem/arena.inc" || return 2
   g++ -O1 -g -w -fsanitize=address,undefined -I"$B/levelmem" -o "$B/levelmem/test" "$T/worldmemtest.cpp" || return 2; for s in 1 2 3 4; do "$B/levelmem/test" $s & done; all; }
t_widen() { mkdir -p "$B/widen"; cut_out "$O/portal/ptdrawhw.c" 'int g_ps2Widen = 1;' '// ---- Deferred world polygons' "$B/widen/widen.inc" || return 2
   g++ -O2 -w -I"$B/widen" -o "$B/widen/test" "$T/widentest.cpp" || return 2; for s in 1 2 3 4; do "$B/widen/test" $s & done; all; }
t_donors() {   # the donor cache against a plain search
   { for f in trait trcache traitqdb donorq objquery querynul traisrch traitnul traitq lnkquery; do echo "$B/donors/$f.o $O/object/$f.cpp -O2"; done
     for f in "$L"/cpptools/{hashset,dynarsrv,hashpp,dlist}.cpp "$L"/compapis/genguid1.c "$O"/object/{traitiid,linkguid}.c; do b=$(basename "$f"); echo "$B/donors/${b%.*}.o $f -O2"; done
     echo "$B/donors/test.o $T/donortest.cpp -O2 -DNEW_CODE"; echo "$B/donors/stubs.o $T/donorstubs.cpp -O2"; } | compile donors || return 2
   g++ "$B"/donors/*.o -o "$B/donors/test" || return 2; for i in 1 2 3; do "$B/donors/test" $((i*10000)) 1000 0 & "$B/donors/test" $((i*10000+5000)) 1000 1 & done; all
}
osm() { g++ -std=gnu++17 -O2 -w -pthread -I"$T/shim" -I"$L/script" "$T/osm/$1.cpp" "$L"/script/osm_emu/osm32{cpu,fast,abi,bridge,env,img,imports,rt}.cpp -o "$B/osm_$1"; }
t_fuzz() { osm fuzz || return 2; for i in 1 2 3 4; do "$B/osm_fuzz" $((i*1000000)) 150000 & done; all; }
t_scripts() { osm cmp || return 2; find "$THIEF_DATA" -maxdepth 1 -iname '*.osm' -print0 | xargs -0 -P "$JOBS" -n 1 "$B/osm_cmp" 1; }
t_input() {   # the input binder, old against new
   old input libsrc/inputbnd/{ibvarman.cpp,ibvarman.h,ibmapper.cpp,inputbnd.cpp}
   { for f in ibvarman ibmapper inputbnd inpbnd_i; do echo "$B/input/new_$f.o $L/inputbnd/$f.cpp $SAN"; done; echo "$B/input/test.o $T/inputtest.cpp $SAN"; } | compile input || return 2
   for f in ibvarman ibmapper inputbnd; do echo "$B/input/old_$f.o $B/input/$f.cpp $SAN"; done | PRE="-I$B/input" compile input || return 2
   cd "$B/input" && gcc -std=gnu17 -w -g -c -o stubs.o "$T/inputstubs.c" && g++ -fsanitize=address,undefined -o test_new test.o stubs.o new_*.o "$B/libengine.a" -lz -lSDL3 && g++ -fsanitize=address,undefined -o test_old test.o stubs.o old_*.o new_inpbnd_i.o "$B/libengine.a" -lz -lSDL3 || return 2
   local r=0 s v n=0
   for s in 1 2 3 4 5 6; do timeout 60 ./test_new $s > new.$s.txt 2> new.$s.err & (timeout 60 ./test_old $s > old.$s.txt 2> old.$s.err; echo $? > old.$s.end) & timeout 90 ./test_new $s wild > wild.$s.txt 2> wild.$s.err & done; all || { echo "the new code failed"; r=1; }
   for s in 1 2 3 4 5 6; do   # the old code dies on some inputs (endless aliases): then its text is the beginning of the new one's
      if [ "$(cat old.$s.end)" = 0 ]; then n=$((n+1)); cmp old.$s.txt new.$s.txt || r=1; else cmp -n "$(stat -c %s old.$s.txt)" old.$s.txt new.$s.txt || r=1; fi; done
   # keys, mouse and pad buttons with the game's layout: here both have to live to the end
   for s in 1 2 3 4 5 6; do for v in new old; do timeout 60 ./test_$v $s buttons > buttons_$v.$s.txt 2> buttons_$v.$s.err & done; done; all || { echo "the button test died"; r=1; }
   for s in 1 2 3 4 5 6; do cmp buttons_old.$s.txt buttons_new.$s.txt || r=1; done
   echo "6 seeds, $n with the old code alive to the end, $(cat new.*.txt | wc -l) lines, buttons $(cat buttons_new.*.txt | wc -l) lines: $([ $r = 0 ] && echo same || echo DIFFERENT)"; return $r
}
t_dirs() {   # folder lists: same answers as before, fewer questions to the disc
   local D=$B/dirs/data; mkdir -p "$D"/{RES/tief,SAVES,LEER}; printf dark > "$D/DARK.GAM"; printf foo > "$D/Foo.wav"; printf ab > "$D/a b.txt"; printf x > "$D/noext"; printf crf > "$D/RES/snd.crf"; printf w > "$D/RES/windlp1.wav"; printf drin > "$D/RES/tief/drin.wav"
   old dirs libsrc/namedres/storedir.cpp libsrc/namedres/storedir.h libsrc/cpptools/filesystem.cpp
   sed -i -E '/::Refresh\(/,/^}/s/for \(auto\* (pStream|pSubstorage) = (\w+)->GetFirst\(hs\);.*$/while (auto* \1 = \2->GetFirst(hs))/' "$B/dirs/storedir.cpp"   # an error of its own, fixed since
   echo "$B/dirs/test.o $T/dirtest.cpp $SAN" | compile dirs || return 2
   { echo "$B/dirs/o/storedir.o $B/dirs/storedir.cpp $SAN"; echo "$B/dirs/o/filesystem.o $B/dirs/filesystem.cpp $SAN"; for f in storeman zipstfct; do echo "$B/dirs/o/$f.o $L/namedres/$f.cpp $SAN"; done; } | PRE="-I$B/dirs" compile dirs || return 2
   cd "$B/dirs" && g++ -rdynamic -fsanitize=address,undefined -o test_new test.o "$B/libengine.a" -lz -lSDL3 && g++ -rdynamic -fsanitize=address,undefined -o test_old test.o o/*.o "$B/libengine.a" -lz -lSDL3 || return 2
   for v in new old; do ./test_$v "$D" > $v.txt 2> $v.err || return 1; echo "$v: $(tail -n 1 $v.err)"; done
   for v in new old; do grep -v '^\[dir\]\|^path' $v.txt > $v.files; grep '^path' $v.txt | tr '\\' '/' > $v.paths; done
   diff old.files new.files > diff.txt; diff old.paths new.paths > paths.txt; local f p; f=$(grep -c '^>' diff.txt); p=$(grep -c '^>' paths.txt)
   # Paths are converted as text now, not by asking the disc: two of the ten differ on purpose, "res/" (its case is no longer looked up;
   # the PS2's file systems do not care) and "../RES" (the full path is resolved).
   echo "$f of $(wc -l < new.files) answers and $p of $(wc -l < new.paths) paths differ (2 paths expected)"; [ "$f" = 0 ] && [ "$p" = 2 ]
}
t_archive() {   # every entry of every .crf; the drive module missing, working, failing at times
   echo "$B/archive.o $T/archivetest.cpp $SAN" | compile archive || return 2
   g++ -fsanitize=address,undefined -o "$B/archive" "$B/archive.o" "$B/libengine.a" -lz -lSDL3 || return 2
   for m in 0 1 2; do FASTFILE=$m "$B/archive" > "$B/archive.$m.txt" 2>&1 & done; all; local r=$?; for m in 0 1 2; do echo "module $m: $(grep -a '^read:' "$B/archive.$m.txt")"; done
   # streams that read on in small parts, with sounds loaded in between: files left for more read cursors, streams, loads per second
   for a in "20 5 4" "8 5 4" "2 5 4"; do FASTFILE=0 "$B/archive" $a 2>&1 | grep -a '^streams' & done; all || r=1; return $r
}
t_sound() {   # archive -> stream -> decoder -> ring -> mixer, against a plain decoder
   local X="$SAN -I$T/shim/sound"
   { for f in fade lgsndid mixer sample sndfmt timelog volconv platform_ps2; do echo "$B/sound/s_$f.o $L/sound/$f.cpp $X"; done
     for f in fileseg memseg playlist refill rezseg sndseg sndsrc sndsrcid; do echo "$B/sound/r_$f.o $L/sndsrc/$f.cpp $X"; done
     echo "$B/sound/imaadpcm.o $L/sndutil/imaadpcm.cpp $X"; echo "$B/sound/auxsnd.o $O/sound/auxsnd.cpp $X"; echo "$B/sound/test.o $T/soundtest.cpp $X -Wno-narrowing"; echo "$B/sound/stubs.o $T/soundstubs.cpp $X"; } | compile sound || return 2
   g++ -g -O1 -c -o "$B/sound/more.o" "$T/soundmore.cpp" && g++ -fsanitize=address,undefined -o "$B/sound/test" "$B"/sound/*.o -lz -lSDL3 -lvorbisfile && "$B/sound/test" 60
}
t_rays() {   # ray and sphere casts, old against new, in the user's own levels
   local F="-O2 -fsingle-precision-constant -frounding-math -ffp-contract=off" f b
   levels miss1 miss2 miss5 miss9 miss12 miss15; old rays src/portal/{wrcast.c,wrfunc.c,wrfunc.h,bspsphr.c} src/render/sphrcst.cpp
   sed -i 's/memset(&plane_near_point\[0\], 0, num_planes);/memset(\&plane_near_point[0], 0, num_planes * sizeof(plane_near_point[0]));/' "$B/rays/sphrcst.cpp"   # an error of its own, fixed since
   { for f in portal/wrcast.c portal/wrfunc.c portal/bspsphr.c render/sphrcst.cpp; do b=$(basename $f); echo "$B/rays/new/${b%.*}.o $O/$f $F"; echo "$B/rays/old/${b%.*}.o $B/rays/$b $F"; done
     for f in vecvec vecvecd scavec scavecd; do [ -f "$L/matrix/$f.c" ] && echo "$B/rays/mx_$f.o $L/matrix/$f.c $F"; done; echo "$B/rays/test.o $T/raytest.cpp $F"; echo "$B/rays/stubs.o $T/raystubs.c $F"; } | PRE="-I$T/shim/ray" compile rays || return 2
   cd "$B/rays" || return 2; nm -g --defined-only old/{wrcast,wrfunc,bspsphr,sphrcst}.o | awk 'NF==3{print $3, "old_"$3}' | sort -u > ren.txt
   for f in wrcast wrfunc bspsphr sphrcst; do objcopy --redefine-syms=ren.txt old/$f.o ren_$f.o; done
   g++ test.o stubs.o mx_*.o new/*.o ren_*.o -o test || return 2; f=0; for m in "$B"/levels/*.bin; do f=$((f+1)); ./test 1000 200000 1 $f "$m" | grep -aE '^sphere casts|rays' | cut -c1-230 & done; all
}
t_cracks() {   # pixels where a surface behind shows between two polygons (a measurement, never fails)
   levels miss1 miss2 miss5 miss9; g++ -O2 -w -frounding-math -ffp-contract=off -o "$B/cracks" "$T/cracktest.cpp" || return 2
   for m in miss1 miss2 miss5 miss9; do "$B/cracks" 60 3 "$B/levels/$m.bin" 0 2 | grep -a 'leaks per frame' & done; all
}
t_lightmaps() { for m in miss1 miss2 miss5 miss9; do python3 -I "$T/levels.py" lightmaps "$(find "$THIEF_DATA" -maxdepth 1 -iname "$m.mis" | head -n 1)" & done; all; }

one() { local s=$SECONDS; ( "t_$1" ) > "$B/$1.log" 2>&1; local r=$?; printf '%-10s %-6s %3d s  %s\n' "$1" "$([ $r = 0 ] && echo ok || echo FAILED)" $((SECONDS-s)) "$(grep -av '^\[' "$B/$1.log" | tail -n 1 | cut -c1-150)"; return $r; }
mkdir -p "$B"; [ -d "$ROOT/build-ps2/src/generated" ] || die "build the port first (tools/ps2/build_ps2.sh), two headers are generated there"
if [ "$1" = --one ]; then one "$2"; exit; fi
want=${*:-$FREE $DATA}
[ -d "$THIEF_DATA/RES" ] || { for t in $DATA; do want=$(echo " $want " | sed "s/ $t / /g"); done; echo "no game data in $THIEF_DATA: $DATA are skipped"; }
case " $want " in *" archive "*|*" input "*|*" dirs "*) ( engine ) || die "the engine parts do not compile";; esac
echo $want | tr ' ' '\n' | xargs -P "${TESTS:-4}" -I{} bash "$0" --one {} && echo "all fine (logs in $B)" || { echo "something failed, see the logs in $B"; exit 1; }
