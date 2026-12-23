// PlayStation 2 entry point: IOP setup, storage discovery, then the engine.
//
// Storage search order (first one holding DARK.GAM or THIEF2.GAM wins):
//   1. game_path=<dir> argument
//   2. mass0:/THIEF .. mass3:/THIEF  internal SATA/IDE SSD or USB (BDM, exFAT/FAT32)
//   3. host:                          ps2link development host
//   4. cdrom0:\                       burned disc
//
// STATUS: written against ps2sdk headers; not yet compiled with the EE
// toolchain or run on hardware.
#if defined(_EE) || defined(DARK_PLATFORM_PS2)

#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>
#include <sys/stat.h>
#include <dirent.h>
#include <fcntl.h>
#include <filesystem>
#include <unistd.h>

#define Exit ps2_kernel_Exit   // avoid clash with lg's Exit(int, const char*)
#include <kernel.h>
#undef Exit
#include <delaythread.h>
#include <sifrpc.h>
#include <loadfile.h>
#include <iopcontrol.h>
#include <sbv_patches.h>
// Only the init: after it libcglue's open/stat/... use fileXio themselves.
extern "C" int fileXioInit(void);
extern "C" void Ps2UnalignedInstall(void);
extern "C" void Ps2StackPaint(void);
extern "C" void Ps2WatchdogStart(void);
extern "C" {
#include <debug.h>
}

#include <lg.h>
#include <platform_services.h>

extern "C" int LGAPI _AppMain(int argc, const char *argv[]);
extern "C" int _g_referenceEntryPoint = 0;

extern "C" char g_ps2DataRoot[256] = "";
extern "C" char g_ps2ExecutableDir[256] = "";

// IRX images embedded by bin2c (see src/entry/ps2_irx.cmake).
#define IRX(name) extern "C" unsigned char name##_irx[]; extern "C" unsigned int size_##name##_irx;
IRX(ps2dev9) IRX(bdm) IRX(bdmfs_fatfs) IRX(ata_bd) IRX(usbd) IRX(usbmass_bd)
IRX(sio2man) IRX(padman) IRX(libsd) IRX(audsrv) IRX(iomanX) IRX(fileXio)
IRX(fastfile)
#undef IRX

// Ps2FastOpen (platform_ps2.cpp) works only with the fastfile module.
extern "C" bool g_ps2FastFile;

namespace
{
// stdout goes to <data root>/ps2-stdout.log, one open/append/close per
// write: FAT on BDM only commits the file size on close, and the console is
// usually switched off with the game still running.
char g_stdoutLogPath[300];

ssize_t StdoutLogWrite(void *, const char *buffer, size_t size)
{
   const int fd = open(g_stdoutLogPath, O_WRONLY | O_CREAT | O_APPEND, 0644);
   if (fd >= 0)
   {
      write(fd, buffer, size);
      close(fd);
   }
   return (ssize_t)size;
}

// Boot status on a text screen (ps2sdk debug lib) and on stdout. Without it a
// failure before the engine's GS init is just a black screen on hardware.
bool g_statusScreen = false;

void Status(const char *format, ...)
{
   char line[256];
   va_list args;
   va_start(args, format);
   std::vsnprintf(line, sizeof(line), format, args);
   va_end(args);
   std::printf("[ps2] %s\n", line);
   if (g_statusScreen)
      scr_printf("%s\n", line);
}

bool LoadIrx(const char *name, unsigned char *data, unsigned int size)
{
   int result = 0;
   int id = SifExecModuleBuffer(data, size, 0, nullptr, &result);
   const bool ok = id >= 0 && result != 1;
   Status("module %-12s %s (id %d, result %d)", name, ok ? "ok" : "FAILED", id, result);
   return ok;
}

// Started by ps2link (argv[0] "host:..."): its IOP modules carry host:,
// the udptty console and "ps2client reset", so the IOP must not be reset.
bool g_launchedFromHost = false;

void InitIop()
{
   SifInitRpc(0);
   if (g_launchedFromHost)
      Status("launched from host:, keeping ps2link's IOP modules");
   else
   {
      while (!SifIopReset("", 0)) {}
      while (!SifIopSync()) {}
      SifInitRpc(0);
      Status("IOP reset done");
   }
   sbv_patch_enable_lmb();
   sbv_patch_disable_prefix_check();
   // The ROM FILEIO falls through from remove into mkdir, so every remove()
   // leaves an empty directory with the file's name behind.
   sbv_patch_fileio();

#define LOAD(name) LoadIrx(#name, name##_irx, size_##name##_irx)
   LOAD(sio2man);
   LOAD(padman);
   LOAD(libsd);
   LOAD(audsrv);
   // File I/O goes through fileXio, not the ROM FILEIO: the old path reports
   // BDM/FAT entries with iomanX mode bits that libcglue reads as the old
   // FIO_SO_* ones, so stat() shows no directory (and no regular file).
   LOAD(iomanX);
   LOAD(fileXio);
   if (!g_launchedFromHost)
      LOAD(ps2dev9);  // ps2link has its own DEV9 driver loaded
   LOAD(bdm);
   LOAD(bdmfs_fatfs);
   LOAD(ata_bd);       // internal SATA/IDE (your SSD)
   g_ps2FastFile = LOAD(fastfile);   // big archives without FAT seeks
#undef LOAD
   const int fileXioResult = fileXioInit();
   Status("fileXioInit %s (%d)", fileXioResult >= 0 ? "ok" : "FAILED", fileXioResult);
   // BDM enumerates block devices asynchronously.
   Status("waiting for block devices...");
   DelayThread(500 * 1000);
}

// A marker file only counts if it can be opened and read: cdvdman answers
// stat() on cdrom0: with success even when no disc is inserted.
bool HasGameData(const char *dir)
{
   static const char *markers[] = { "DARK.GAM", "dark.gam", "THIEF2.GAM", "thief2.gam" };
   char path[300];
   for (const char *marker : markers)
   {
      const size_t len = std::strlen(dir);
      const char *sep = (len && (dir[len - 1] == ':' || dir[len - 1] == '/')) ? "" : "/";
      std::snprintf(path, sizeof(path), "%s%s%s", dir, sep, marker);
      const int fd = open(path, O_RDONLY);
      if (fd < 0)
         continue;
      char head[4];
      const int got = read(fd, head, sizeof(head));
      close(fd);
      if (got == (int)sizeof(head))
         return true;
   }
   return false;
}

bool TryCandidates(const std::vector<const char *> &candidates, bool report)
{
   for (const char *dir : candidates)
   {
      const bool found = HasGameData(dir);
      if (report)
      {
         struct stat st;
         Status("  %-14s %s", dir, found ? "GAME DATA" : (stat(dir, &st) == 0 ? "exists" : "-"));
      }
      if (found)
      {
         std::snprintf(g_ps2DataRoot, sizeof(g_ps2DataRoot), "%s", dir);
         return true;
      }
   }
   return false;
}

// USB is loaded only when the internal drive holds no game data: a USB stick
// being mounted by BDM while the game writes its first file to the SSD hung
// the console once (2026-12-18, exFAT partition of a PSBBN drive).
bool g_usbLoaded = false;

void LoadUsb()
{
   if (g_usbLoaded) return;
   g_usbLoaded = true;
#define LOAD(name) LoadIrx(#name, name##_irx, size_##name##_irx)
   LOAD(usbd);
   LOAD(usbmass_bd);
#undef LOAD
}

bool FindDataRoot(const char *requested, const char *executableDir)
{
   // Storage that is ours: the requested path, the folder thief.elf was
   // started from, then every BDM unit. USB sticks can take seconds to
   // enumerate after the IOP reset, so keep retrying these before falling
   // back to host: and cdrom0:.
   std::vector<const char *> primary;
   if (requested && *requested) primary.push_back(requested);
   if (executableDir && *executableDir && std::strncmp(executableDir, "cdrom", 5) != 0
       && std::strncmp(executableDir, "host", 4) != 0)
      primary.push_back(executableDir);
   primary.push_back("mass0:/THIEF");
   primary.push_back("mass1:/THIEF");
   primary.push_back("mass2:/THIEF");
   primary.push_back("mass3:/THIEF");
   // The internal drive first (ata_bd is up after InitIop's wait), then USB.
   if (TryCandidates(primary, true))
      return true;
   Status("no game data on the internal drive, loading USB");
   LoadUsb();
   const int attempts = 20;
   for (int attempt = 0; attempt < attempts; ++attempt)
   {
      const bool report = attempt == 0 || attempt % 5 == 4;
      if (report)
         Status("searching game data, attempt %d/%d", attempt + 1, attempts);
      if (TryCandidates(primary, report))
         return true;
      DelayThread(500 * 1000);
   }
   Status("no game data on USB/BDM, trying host: and cdrom0:");
   return TryCandidates({ "host:", "cdrom0:" }, true);
}
}

int main(int argc, char *argv[])
{
   // Performance counters left running by an earlier program (they survive
   // a ps2link restart) raise an unhandled exception when they overflow.
   __asm__ volatile("mtps $0, 0\n sync.p\n mtpc $0, 0\n mtpc $0, 1\n sync.p");
   // Run the game below the audio mixer thread (priority 32) so mixing
   // preempts long frames instead of underrunning.
   ChangeThreadPriority(GetThreadId(), 64);
   init_scr();
   g_statusScreen = true;
   Status("Thief PS2 boot (" __DATE__ " " __TIME__ ")");
   Status("argv[0] = %s", argc > 0 && argv[0] ? argv[0] : "(none)");
   g_launchedFromHost = argc > 0 && argv[0] && std::strncmp(argv[0], "host", 4) == 0;
   // "iopreset": started by ps2link but reset the IOP as on a stand-alone
   // boot (ps2link's network and host: are gone afterwards).  For tests
   // that must rule out ps2link's IOP modules, such as sound.
   for (int i = 1; i < argc; ++i)
      if (argv[i] && std::strcmp(argv[i], "iopreset") == 0)
         g_launchedFromHost = false;
   InitIop();
   Ps2UnalignedInstall();   // packed x86 structures (ps2_unaligned.c)
   Ps2StackPaint();         // TEMP diagnostics (ps2_watchdog.c)
   Ps2WatchdogStart();

   if (argc > 0 && argv[0])
   {
      std::snprintf(g_ps2ExecutableDir, sizeof(g_ps2ExecutableDir), "%s", argv[0]);
      if (char *slash = std::strrchr(g_ps2ExecutableDir, '/'))
         *slash = 0;
      else if (char *colon = std::strchr(g_ps2ExecutableDir, ':'))
         colon[1] = 0;
   }

   const char *requested = nullptr;
   std::vector<const char *> arguments;
   arguments.push_back(argc > 0 ? argv[0] : "thief.elf");
   for (int i = 1; i < argc; ++i)
   {
      if (std::strncmp(argv[i], "game_path=", 10) == 0)
         requested = argv[i] + 10;
      else if (std::strcmp(argv[i], "iopreset") == 0)
         continue;
      else
         arguments.push_back(argv[i]);
   }

   if (!FindDataRoot(requested, g_ps2ExecutableDir))
   {
      Status("NO GAME DATA FOUND. Copy your Thief install to <usb>/THIEF.");
      SleepThread();
   }
   Status("game data: %s", g_ps2DataRoot);
   if (!g_launchedFromHost)   // with ps2link, stdout already reaches ps2client
   {
      // Mirror stdout into the data root so a hang leaves a trace on the stick.
      const size_t len = std::strlen(g_ps2DataRoot);
      std::snprintf(g_stdoutLogPath, sizeof(g_stdoutLogPath), "%s%sps2-stdout.log", g_ps2DataRoot,
                    (len && (g_ps2DataRoot[len - 1] == ':' || g_ps2DataRoot[len - 1] == '/')) ? "" : "/");
      remove(g_stdoutLogPath);
      cookie_io_functions_t functions = {};
      functions.write = StdoutLogWrite;
      FILE *log = fopencookie(nullptr, "w", functions);
      const int fd = open(g_stdoutLogPath, O_WRONLY | O_CREAT | O_TRUNC, 0644);
      if (log && fd >= 0)
      {
         close(fd);
         std::setvbuf(log, nullptr, _IOLBF, 0);
         stdout = log;
         std::printf("[ps2] boot: data root %s\n", g_ps2DataRoot);
         scr_printf("stdout -> %s\n", g_stdoutLogPath);
      }
      else
         scr_printf("could not open %s\n", g_stdoutLogPath);
   }
   Status("chdir %s", g_ps2DataRoot);
   chdir(g_ps2DataRoot);
   setenv("DARK_CONTENT_MODE", "vanilla", 1);

   Status("writing darkengine-diagnostics.log");
   PlatformDiagnosticsStartSession(arguments[0], (int)arguments.size(), arguments.data());
   Status("starting engine (screen switches to the game's video mode)");
   g_statusScreen = false;
   return _AppMain((int)arguments.size(), arguments.data());
}

#endif // _EE || DARK_PLATFORM_PS2

// The last words of a game that cannot go on (out of memory): readable on the
// screen for half a minute, then the program ends.  No heap is used.
extern "C" void Ps2FatalScreen(const char *what, unsigned bytes)
{
   std::printf("[fatal] %s (%u bytes)\n", what, bytes);
   init_scr();
   scr_clear();
   scr_printf("\n\n\n   Thief cannot go on: %s (%u bytes).\n\n"
              "   The game ends in 30 seconds.\n", what, bytes);
   DelayThread(30 * 1000 * 1000);
}

// For the development command channel (ps2_cmdchan.cpp).
extern "C" int Ps2LaunchedFromHost(void) { return g_launchedFromHost; }
