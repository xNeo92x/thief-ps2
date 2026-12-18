# PlayStation 2 (Emotion Engine) cross toolchain for ps2dev/ps2sdk.
#
# STATUS: all platform layers have PS2 implementations (GS renderer,
# libpad input, audsrv mixer, BDM/newlib file I/O; see docs/ps2-port.md), but
# the tree has never been built with this toolchain.  Expect a first round of
# compile fixes.  Mission scripts (.osm) still need native replacements (P4).
#
#   cmake -B build-ps2 -G Ninja -DCMAKE_TOOLCHAIN_FILE=cmake/ps2.toolchain.cmake
set(CMAKE_SYSTEM_NAME Generic)
set(CMAKE_SYSTEM_PROCESSOR mips64r5900el)

if(NOT DEFINED ENV{PS2DEV})
  message(FATAL_ERROR "PS2DEV is not set; install ps2dev (https://github.com/ps2dev/ps2dev)")
endif()
set(PS2DEV $ENV{PS2DEV})
set(PS2SDK ${PS2DEV}/ps2sdk)

if(CMAKE_HOST_WIN32)
  set(_ps2_exe .exe)
endif()
set(CMAKE_C_COMPILER   ${PS2DEV}/ee/bin/mips64r5900el-ps2-elf-gcc${_ps2_exe})
set(CMAKE_CXX_COMPILER ${PS2DEV}/ee/bin/mips64r5900el-ps2-elf-g++${_ps2_exe})
set(CMAKE_ASM_COMPILER ${PS2DEV}/ee/bin/mips64r5900el-ps2-elf-gcc${_ps2_exe})

set(CMAKE_FIND_ROOT_PATH ${PS2DEV}/ee ${PS2SDK}/ee ${PS2SDK}/ports ${PS2DEV}/gsKit)
set(CMAKE_FIND_ROOT_PATH_MODE_PROGRAM NEVER)
set(CMAKE_FIND_ROOT_PATH_MODE_LIBRARY ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_INCLUDE ONLY)

# EE FPU is single precision only: any double is soft-float emulated (~20-50x
# slower).  -fsingle-precision-constant stops literals like 0.5 promoting
# float expressions to double; -Wdouble-promotion flags the rest.
# -G0: the engine's globals exceed the 64 KB $gp small-data window.
# -fno-math-errno: sqrtf becomes the FPU's sqrt.s instead of newlib's
# bit-by-bit software loop (the engine never reads errno after math calls).
set(_ps2_flags "-D_EE -DDARK_PLATFORM_PS2 -D_GNU_SOURCE -G0 -O2 -fsingle-precision-constant -fno-math-errno -Wdouble-promotion -ffunction-sections -fdata-sections")
set(CMAKE_C_FLAGS_INIT   "${_ps2_flags}")
# The engine uses C++ exceptions (dbmod, lgd3d legacy paths), so keep them.
set(CMAKE_CXX_FLAGS_INIT "${_ps2_flags}")
# Release: -Os, not CMake's -O3. The EE has 32 MB for code, data and heap;
# -O3 made the code 7.8 MB, -Os 5.2 MB (-O2: 7.1 MB).
set(CMAKE_C_FLAGS_RELEASE_INIT   "-Os -DNDEBUG")
set(CMAKE_CXX_FLAGS_RELEASE_INIT "-Os -DNDEBUG")
set(CMAKE_EXE_LINKER_FLAGS_INIT "-T${PS2SDK}/ee/startup/linkfile -L${PS2SDK}/ee/lib -L${PS2SDK}/ports/lib -L${PS2DEV}/gsKit/lib -Wl,--gc-sections")

include_directories(SYSTEM ${PS2SDK}/ee/include ${PS2SDK}/common/include ${PS2SDK}/ports/include ${PS2DEV}/gsKit/include)
set(DARK_PLATFORM_PS2 ON CACHE BOOL "Building for PlayStation 2" FORCE)
