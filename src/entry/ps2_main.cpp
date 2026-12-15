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

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>
#include <sys/stat.h>
#include <dirent.h>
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

#include <lg.h>
#include <platform_services.h>

extern "C" int LGAPI _AppMain(int argc, const char *argv[]);
extern "C" int _g_referenceEntryPoint = 0;

extern "C" char g_ps2DataRoot[256] = "";
extern "C" char g_ps2ExecutableDir[256] = "";

// IRX images embedded by bin2c (see src/entry/ps2_irx.cmake).
#define IRX(name) extern "C" unsigned char name##_irx[]; extern "C" unsigned int size_##name##_irx;
IRX(ps2dev9) IRX(bdm) IRX(bdmfs_fatfs) IRX(ata_bd) IRX(usbd) IRX(usbmass_bd)
IRX(sio2man) IRX(padman) IRX(libsd) IRX(audsrv)
#undef IRX

namespace
{
void LoadIrx(const char *name, unsigned char *data, unsigned int size)
{
   int result = 0;
   int id = SifExecModuleBuffer(data, size, 0, nullptr, &result);
   if (id < 0 || result == 1)
      std::printf("[ps2] module %s failed (%d/%d)\n", name, id, result);
}

void InitIop()
{
   SifInitRpc(0);
   while (!SifIopReset("", 0)) {}
   while (!SifIopSync()) {}
   SifInitRpc(0);
   sbv_patch_enable_lmb();
   sbv_patch_disable_prefix_check();

#define LOAD(name) LoadIrx(#name, name##_irx, size_##name##_irx)
   LOAD(sio2man);
   LOAD(padman);
   LOAD(libsd);
   LOAD(audsrv);
   LOAD(ps2dev9);
   LOAD(bdm);
   LOAD(bdmfs_fatfs);
   LOAD(ata_bd);       // internal SATA/IDE (your SSD)
   LOAD(usbd);
   LOAD(usbmass_bd);   // USB fallback
#undef LOAD
   // BDM enumerates block devices asynchronously.
   DelayThread(500 * 1000);
}

bool HasGameData(const char *dir)
{
   static const char *markers[] = { "DARK.GAM", "dark.gam", "THIEF2.GAM", "thief2.gam" };
   char path[300];
   struct stat st;
   for (const char *marker : markers)
   {
      const size_t len = std::strlen(dir);
      const char *sep = (len && (dir[len - 1] == ':' || dir[len - 1] == '/')) ? "" : "/";
      std::snprintf(path, sizeof(path), "%s%s%s", dir, sep, marker);
      if (stat(path, &st) == 0)
         return true;
   }
   return false;
}

bool FindDataRoot(const char *requested)
{
   std::vector<const char *> candidates;
   if (requested && *requested) candidates.push_back(requested);
   candidates.push_back("mass0:/THIEF");
   candidates.push_back("mass1:/THIEF");
   candidates.push_back("mass2:/THIEF");
   candidates.push_back("mass3:/THIEF");
   candidates.push_back("host:");
   candidates.push_back("cdrom0:");
   for (int attempt = 0; attempt < 6; ++attempt)
   {
      for (const char *dir : candidates)
         if (HasGameData(dir))
         {
            std::snprintf(g_ps2DataRoot, sizeof(g_ps2DataRoot), "%s", dir);
            return true;
         }
      DelayThread(500 * 1000);   // SSD may still be spinning up / enumerating
   }
   return false;
}
}

int main(int argc, char *argv[])
{
   // Run the game below the audio mixer thread (priority 32) so mixing
   // preempts long frames instead of underrunning.
   ChangeThreadPriority(GetThreadId(), 64);
   InitIop();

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
      else
         arguments.push_back(argv[i]);
   }

   if (!FindDataRoot(requested))
   {
      std::printf("[ps2] no game data found (copy your Thief install to mass0:/THIEF)\n");
      SleepThread();
   }
   std::printf("[ps2] game data: %s\n", g_ps2DataRoot);
   {
      // Report what the data device supports; host:, cdfs and BDM differ.
      const char *sep = g_ps2DataRoot[std::strlen(g_ps2DataRoot) - 1] == ':' ? "" : "/";
      const char *names[] = { "DARK.GAM", "RES", "" };
      for (const char *name : names)
      {
         char path[300];
         std::snprintf(path, sizeof(path), "%s%s%s", g_ps2DataRoot, *name ? sep : "", name);
         struct stat st;
         const int rs = stat(path, &st);
         DIR *dir = opendir(path);
         std::printf("[ps2] probe '%s': stat=%d mode=%o opendir=%s\n", path, rs,
                     rs == 0 ? (unsigned)st.st_mode : 0u, dir ? "ok" : "fail");
         if (dir) closedir(dir);
         std::error_code fsError;
         const bool fsDir = std::filesystem::is_directory(std::filesystem::path(path), fsError);
         std::printf("[ps2]   std::filesystem is_directory=%d error=%d (%s)\n", fsDir ? 1 : 0,
                     fsError.value(), fsError.message().c_str());
      }
   }
   chdir(g_ps2DataRoot);
   {
      char cwd[256] = "";
      getcwd(cwd, sizeof(cwd));
      struct stat st;
      std::error_code fsError;
      std::printf("[ps2] cwd '%s' relative stat(DARK.GAM)=%d stat(RES)=%d fs::is_directory(RES)=%d\n", cwd,
                  stat("DARK.GAM", &st), stat("RES", &st),
                  std::filesystem::is_directory("RES", fsError) ? 1 : 0);
   }
   setenv("DARK_CONTENT_MODE", "vanilla", 1);

   PlatformDiagnosticsStartSession(arguments[0], (int)arguments.size(), arguments.data());
   return _AppMain((int)arguments.size(), arguments.data());
}

#endif // _EE || DARK_PLATFORM_PS2
