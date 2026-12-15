// PS2 storage benchmark: internal SATA/IDE SSD (BDM ata_bd, exFAT/FAT32,
// mounted as massN:) versus the DVD drive (cdrom0:).
//
// Measures the access patterns the port depends on:
//   seq   sequential 64 KB reads (level load, movie/sound streams)
//   rand  random 64 KB reads across a large file (texture/lightmap streaming)
//   small random 8 KB reads (per-cell lightmap pages, sound banks)
// and writes a CSV next to the test file (or to host: with ps2link).
//
// usage (uLaunchELF / ps2client):
//   io_bench.elf mass0:/THIEF/RES/snd.crf [cdrom0:\RES\SND.CRF;1]
//
// Build: make -C tools/ps2/io_bench   (needs PS2SDK)
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <fcntl.h>
#include <unistd.h>
#include <kernel.h>
#include <sifrpc.h>
#include <loadfile.h>
#include <iopcontrol.h>
#include <sbv_patches.h>
#include <ps2sdkapi.h>
#include <timer.h>

// IRX images linked in by the Makefile (bin2c)
extern unsigned char ps2dev9_irx[];  extern unsigned int size_ps2dev9_irx;
extern unsigned char bdm_irx[];      extern unsigned int size_bdm_irx;
extern unsigned char bdmfs_fatfs_irx[]; extern unsigned int size_bdmfs_fatfs_irx;
extern unsigned char ata_bd_irx[];   extern unsigned int size_ata_bd_irx;

#define CHUNK (64 * 1024)
#define SMALL (8 * 1024)
static unsigned char buf[CHUNK] __attribute__((aligned(64)));

static double now_s(void)
{
   return (double)GetTimerSystemTime() / (double)kBUSCLK;
}

static void load_modules(void)
{
   int ret;
   SifInitRpc(0);
   while (!SifIopReset("", 0)) {}
   while (!SifIopSync()) {}
   SifInitRpc(0);
   sbv_patch_enable_lmb();
   SifExecModuleBuffer(ps2dev9_irx, size_ps2dev9_irx, 0, NULL, &ret);
   SifExecModuleBuffer(bdm_irx, size_bdm_irx, 0, NULL, &ret);
   SifExecModuleBuffer(bdmfs_fatfs_irx, size_bdmfs_fatfs_irx, 0, NULL, &ret);
   SifExecModuleBuffer(ata_bd_irx, size_ata_bd_irx, 0, NULL, &ret);
   sleep(1);   // let BDM enumerate the drive
}

static unsigned int rng = 12345;
static unsigned int next_rand(void) { rng = rng * 1103515245u + 12345u; return rng >> 8; }

static void run(const char *path, FILE *csv)
{
   int fd = open(path, O_RDONLY);
   long size;
   double t0, t;
   int i, n;
   long total;
   if (fd < 0) { printf("cannot open %s\n", path); return; }
   size = lseek(fd, 0, SEEK_END);
   if (size < 8 * CHUNK) { printf("%s too small\n", path); close(fd); return; }

   // sequential: first 8 MB (or whole file)
   lseek(fd, 0, SEEK_SET);
   total = 0; t0 = now_s();
   while (total < 8L * 1024 * 1024 && (n = read(fd, buf, CHUNK)) > 0) total += n;
   t = now_s() - t0;
   fprintf(csv, "%s,seq64k,%ld,%.4f,%.2f\n", path, total, t, total / t / 1048576.0);
   printf("%-32s seq   %6.2f MB/s\n", path, total / t / 1048576.0);

   // random 64 KB
   total = 0; t0 = now_s();
   for (i = 0; i < 64; ++i) {
      lseek(fd, (long)(next_rand() % (unsigned)(size - CHUNK)) & ~2047L, SEEK_SET);
      total += read(fd, buf, CHUNK);
   }
   t = now_s() - t0;
   fprintf(csv, "%s,rand64k,%ld,%.4f,%.2f,%.2fms\n", path, total, t,
           total / t / 1048576.0, t * 1000.0 / 64);
   printf("%-32s rand  %6.2f MB/s  %.2f ms/read\n", path, total / t / 1048576.0, t * 1000.0 / 64);

   // random 8 KB
   total = 0; t0 = now_s();
   for (i = 0; i < 256; ++i) {
      lseek(fd, (long)(next_rand() % (unsigned)(size - SMALL)) & ~2047L, SEEK_SET);
      total += read(fd, buf, SMALL);
   }
   t = now_s() - t0;
   fprintf(csv, "%s,rand8k,%ld,%.4f,%.2f,%.2fms\n", path, total, t,
           total / t / 1048576.0, t * 1000.0 / 256);
   printf("%-32s small %6.2f MB/s  %.2f ms/read\n", path, total / t / 1048576.0, t * 1000.0 / 256);
   close(fd);
}

int main(int argc, char **argv)
{
   FILE *csv;
   int i;
   load_modules();
   csv = fopen(argc > 1 && !strncmp(argv[1], "host:", 5) ? "host:io_bench.csv"
                                                           : "mass0:/io_bench.csv", "w");
   if (!csv) csv = stdout;
   fprintf(csv, "file,test,bytes,seconds,MBps,latency\n");
   for (i = 1; i < argc; ++i) run(argv[i], csv);
   if (argc < 2) run("mass0:/THIEF/RES/snd.crf", csv);
   if (csv != stdout) fclose(csv);
   printf("done\n");
   SleepThread();
   return 0;
}
