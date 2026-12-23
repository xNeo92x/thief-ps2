#!/bin/bash
# cc.sh OUT SOURCE [flags]: one engine source for the PC with the PS2 code paths.
# PRE: flags before the include folders, POSIX=1: without DARK_PLATFORM_PS2
T=$(cd "$(dirname "$0")" && pwd); ROOT=$(cd "$T/../../.." && pwd)
OUT=$1; SOURCE=$2; shift 2
case "$SOURCE" in *.c) CC="gcc -std=gnu17";; *) CC="g++ -std=gnu++17";; esac
PLATFORM=-DDARK_PLATFORM_PS2; [ -n "$POSIX" ] && PLATFORM=
INC="-I$T/shim -I$ROOT/build-ps2/src/generated -I$ROOT/build-ps2/dark_ogg/include"
for d in src h src/{actreact,ai,csg,editor,engfeat,framewrk,motion,object,physics,portal,render,script,sim,sound,shock,ui,dark,deepc,deepc/motion} \
  libsrc libsrc/{platform,actmovie,appcore,compapis,comtools,config,cpptools,darkloop,dev2d,dispdev,dstruct,dump,fix,font,g2,gadget,gameshel,gfile,input,inputbnd,lg,lgalloc,lgd3d,matrix,md,mm,mp,mprintf,namedres,net,object,object/property,prof,r3d,random,recorder,ref,res,rnd,script,script/squirrel,sdesc,skel,sndsrc,sndutil,sound,star,tagfile,templgen,timer,ui,vec2} \
  3rdparty/{vorbis,ogg}/include 3rdparty/zlib/contrib/blast; do INC="$INC -I$ROOT/$d"; done
mkdir -p "$(dirname "$OUT")"
exec $CC -g $PRE $PLATFORM -DBIG_LIGHTMAPS -DNEW_NETWORK_ENABLED -DPLAYTEST -DPROPERTY_BLAME -DRGB_LIGHTING -DSCHEMA_LOADING \
  -DSTRICT=1 -DTHIEF -DTHIEF2_GAME -DNDEBUG -DNO_DB_MEM -D_DEFAULT_SOURCE $INC -include types.h -include platform_io.h -w -c -o "$OUT" "$SOURCE" "$@"
