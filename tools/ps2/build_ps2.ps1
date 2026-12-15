# Builds thief.elf for the PlayStation 2 on Windows.
#
# Expects a toolchain folder (-Toolchain) containing:
#   ps2dev\                     ps2dev v2.0.0 "windows-latest" release
#   msys2rt\                    32-bit MSYS2 runtime DLLs the ps2dev tools need
#                               (gmp, mpfr, mpc, isl, iconv, winpthread, zstd,
#                               libgcc_s_dw2-1, libstdc++-6)
#   cmake-*-windows-x86_64\     CMake 3.24+
#   ninja.exe
#   winflexbison\win_bison.exe  bison 3.x for the engine's grammars
#
# Paths containing spaces break make/ps2sdk tooling, so everything is passed
# as 8.3 short paths.
param(
   [Parameter(Mandatory)] [string] $Toolchain,
   [string] $BuildDir,
   [ValidateSet('Release', 'Debug', 'RelWithDebInfo')] [string] $Config = 'Release',
   [switch] $Reconfigure
)
$ErrorActionPreference = 'Stop'

function Get-ShortPath([string] $Path) {
   $fso = New-Object -ComObject Scripting.FileSystemObject
   if (Test-Path $Path -PathType Container) { return $fso.GetFolder($Path).ShortPath }
   return $fso.GetFile($Path).ShortPath
}

$source = Get-ShortPath (Resolve-Path "$PSScriptRoot\..\..")
$tc = Get-ShortPath (Resolve-Path $Toolchain)
if (-not $BuildDir) { $BuildDir = Join-Path (Split-Path $source) 'build-ps2' }
New-Item -ItemType Directory -Force $BuildDir | Out-Null
$build = Get-ShortPath $BuildDir

$cmake = Get-ChildItem "$tc" -Directory -Filter 'cmake-*' | Select-Object -First 1
if (-not $cmake) { throw "No cmake-* folder in $tc" }

$env:PS2DEV = ("$tc\ps2dev" -replace '\\', '/')
$env:PS2SDK = "$($env:PS2DEV)/ps2sdk"
$env:GSKIT = "$($env:PS2DEV)/gsKit"
$env:PATH = "$tc\msys2rt;$tc\ps2dev\ee\bin;$tc\ps2dev\bin;$tc\ps2dev\ps2sdk\bin;$tc\winflexbison;$tc;$($cmake.FullName)\bin;$env:PATH"

$cache = Join-Path $build 'CMakeCache.txt'
if ($Reconfigure -or -not (Test-Path $cache)) {
   & cmake -S $source -B $build -G Ninja `
      "-DCMAKE_TOOLCHAIN_FILE=$source/cmake/ps2.toolchain.cmake" `
      "-DCMAKE_BUILD_TYPE=$Config" `
      "-DCMAKE_MAKE_PROGRAM=$tc/ninja.exe" `
      "-DBISON_EXECUTABLE=$tc/winflexbison/win_bison.exe"
   if ($LASTEXITCODE) { throw "CMake configure failed ($LASTEXITCODE)" }
}
& cmake --build $build --target thief2 -- -k 0
if ($LASTEXITCODE) { throw "Build failed ($LASTEXITCODE)" }
Get-Item (Join-Path $build 'thief.elf')
