// Minimal audsrv check (TEMP): plays a 440 Hz tone for 20 s through the same
// libsd + audsrv modules the game uses, and prints how fast audsrv takes
// data.  Start with ps2client execee host:audio_test.elf (the .irx files
// are loaded from host:, next to the ELF).
#include <audsrv.h>
#include <kernel.h>
#include <loadfile.h>
#include <math.h>
#include <sifrpc.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <libpad.h>
extern int fileXioInit(void);

static char padBuf[256] __attribute__((aligned(64)));

static short chunk[512 * 2];

static int fill(void *arg)
{
   iSignalSema((int)arg);
   return 0;
}

int main(int argc, char **argv)
{
   int usePad = 0;
   SifInitRpc(0);
   // Extra modules named on the command line are loaded first (host:<name>.irx),
   // "pad" opens pad port 0 and polls it, "fxio" starts fileXio.
   for (int i = 1; i < argc; ++i)
   {
      if (!strcmp(argv[i], "pad")) { usePad = 1; continue; }
      if (!strcmp(argv[i], "fxio")) { printf("fileXioInit %d\n", fileXioInit()); continue; }
      char path[64];
      snprintf(path, sizeof(path), "host:%s.irx", argv[i]);
      int r = 0;
      printf("%s id %d result %d\n", argv[i], SifExecModuleFile(path, 0, NULL, &r), r);
   }
   if (usePad)
   {
      printf("padInit %d\n", padInit(0));
      printf("padPortOpen %d\n", padPortOpen(0, 0, padBuf));
   }
   printf("libsd %d\n", SifLoadModule("host:libsd.irx", 0, NULL));
   printf("audsrv %d\n", SifLoadModule("host:audsrv.irx", 0, NULL));
   if (audsrv_init() != 0)
   {
      printf("audsrv_init failed: %s\n", audsrv_get_error_string());
      return 1;
   }
   struct audsrv_fmt_t fmt = {22050, 16, 2};
   printf("set_format %d\n", audsrv_set_format(&fmt));
   printf("set_volume %d\n", audsrv_set_volume(MAX_VOLUME));
   ee_sema_t sema;
   memset(&sema, 0, sizeof(sema));
   sema.init_count = 0;
   sema.max_count = 1;
   int s = CreateSema(&sema);
   audsrv_on_fillbuf(sizeof(chunk), fill, (void *)s);
   float phase = 0.f;
   unsigned bytes = 0, t0 = 0, sec = 0;
   for (int n = 0; sec < 10; ++n)
   {
      for (int i = 0; i < 512; ++i)
      {
         short v = (short)(12000.f * sinf(phase));
         chunk[2 * i] = chunk[2 * i + 1] = v;
         phase += 2.f * 3.14159265f * 440.f / 22050.f;
         if (phase > 6.2831853f) phase -= 6.2831853f;
      }
      if (n >= 4) WaitSema(s);
      if (usePad) { struct padButtonStatus b; padGetState(0, 0); padRead(0, 0, &b); }
      audsrv_play_audio((char *)chunk, sizeof(chunk));
      bytes += sizeof(chunk);
      unsigned now = clock() / (CLOCKS_PER_SEC / 1000);
      if (!t0) t0 = now;
      if (now - t0 >= 1000)
      {
         printf("[tone] %u bytes/s (need %u), queued %d\n", bytes, 22050 * 4, audsrv_queued());
         bytes = 0;
         t0 = now;
         sec++;
      }
   }
   audsrv_quit();
   printf("done\n");
   SleepThread();   // stay resident so ps2client reset brings ps2link back
   return 0;
}
