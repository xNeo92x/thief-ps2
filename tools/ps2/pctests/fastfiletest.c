// PC test of src/entry/iop/fastfile.c: a simulated drive with a fragmented
// file. Reads through the module must equal the file at every position.
#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
typedef uint8_t u8; typedef uint16_t u16; typedef uint32_t u32; typedef uint64_t u64; typedef int64_t s64;
struct block_device { void *priv; char *name; unsigned devNr, parNr; unsigned char parId; unsigned sectorSize; u64 sectorOffset, sectorCount;
  int (*read)(struct block_device *, u64, void *, u16); };
typedef struct bd_fragment { u64 sector; u32 count; } __attribute__((packed)) bd_fragment_t;
#define USBMASS_IOCTL_GET_DRIVERNAME 3
#define USBMASS_IOCTL_GET_FRAGLIST 5
#define USBMASS_IOCTL_GET_DEVICE_NUMBER 6
#define FIO_O_RDONLY 1
#define ALLOC_FIRST 0
#define IOP_DT_FS 0x10
#define IOP_DT_FSEXT 0x10000000
#define MODULE_RESIDENT_END 0
#define MODULE_NO_RESIDENT_END 1
typedef struct dev iomanX_iop_device_t;
typedef struct { int mode, unit; iomanX_iop_device_t *device; void *privdata; } iomanX_iop_file_t;
typedef struct { int (*init)(iomanX_iop_device_t *); int (*deinit)(iomanX_iop_device_t *); void *format;
  int (*open)(iomanX_iop_file_t *, const char *, int, int); int (*close)(iomanX_iop_file_t *); int (*read)(iomanX_iop_file_t *, void *, int);
  void *write; int (*lseek)(iomanX_iop_file_t *, int, int); void *rest[19]; } iomanX_iop_device_ops_t;
struct dev { const char *name; unsigned type, version; const char *desc; iomanX_iop_device_ops_t *ops; };
#define IOMANX_RETURN_VALUE_IMPL(v) static int retv(void) { return -v; }
#define IOMANX_RETURN_VALUE(v) (void *)retv
#define IOMANX_RETURN_VALUE_S64(v) (void *)retv
static iomanX_iop_device_t *g_dev;
static int iomanX_DelDrv(const char *n) { (void)n; return -1; }
static int iomanX_AddDrv(iomanX_iop_device_t *d) { g_dev = d; return 0; }

// The drive: SECTORS sectors, two partitions; the file lies on partition 2.
#define SS_MAX 4096
static unsigned SS = 512; static unsigned SECTORS = 60000; static u8 *disk;
static int fail_reads, reads, lie; static int gone;
static int raw_read(struct block_device *bd, u64 s, void *b, u16 n) { (void)bd; reads++; if (fail_reads) { fail_reads--; return -1; }
  if (s + n > SECTORS) abort(); memcpy(b, disk + s * SS, (size_t)n * SS); return n; }
static int part_read(struct block_device *bd, u64 s, void *b, u16 n) { (void)bd; (void)s; (void)b; (void)n; abort(); }
static struct block_device bd_usb = { 0, "usb", 0, 0, 0, 512, 0, 100, part_read };
static struct block_device bd_raw = { 0, "ata", 0, 0, 0, 512, 0, 0, raw_read };
static struct block_device bd_par = { 0, "ata", 0, 3, 7, 512, 2048, 0, part_read };
static void bdm_get_bd(struct block_device **l, unsigned n) { memset(l, 0, n * sizeof *l); l[0] = &bd_usb; l[2] = &bd_par; if (!gone) l[3] = &bd_raw; }
static void *AllocSysMemory(int m, int n, void *a) { (void)m; (void)a; return malloc(n); }
static int FreeSysMemory(void *p) { free(p); return 0; }
// The file system driver.
static u8 *content; static int fsize, nfr; static bd_fragment_t fr[3000]; static int fpos, fopen_count;
static int iomanX_open(const char *n, int fl, int m) { (void)fl; (void)m; if (!strstr(n, "SND")) return -ENOENT; fpos = 0; fopen_count++; return 5; }
static int iomanX_close(int fd) { (void)fd; fopen_count--; return 0; }
static int iomanX_lseek(int fd, int o, int w) { (void)fd; fpos = w == 0 ? o : w == 1 ? fpos + o : fsize + o; return fpos; }
static int iomanX_read(int fd, void *b, int n) { (void)fd; if (n > fsize - fpos) n = fsize - fpos; memcpy(b, content + fpos, n); fpos += n; return n; }
static int iomanX_ioctl2(int fd, int c, void *a, unsigned al, void *b, unsigned bl) { (void)fd; (void)a; (void)al;
  if (c == 3) { strncpy(b, "ata", bl); return 0x617461; } if (c == 6) { *(unsigned *)b = 0; return 0; }
  if (c == 5) { for (unsigned i = 0; i < (unsigned)nfr && i < bl / 12; i++) { ((bd_fragment_t *)b)[i] = fr[i]; if (lie && i == (unsigned)nfr - 1) ((bd_fragment_t *)b)[i].sector++; } return nfr; } return -EINVAL; }
#define _start module_start
#define FASTFILE_TEST
#include "fastfile.c"
#undef _start

static unsigned rnd(void) { static u64 x = 88172645463325252ull; x ^= x << 13; x ^= x >> 7; x ^= x << 17; return (unsigned)(x >> 16); }
static void make(int size, int pieces)
{
  free(content); free(disk); bd_raw.sectorSize = bd_par.sectorSize = SS;
  disk = malloc((size_t)SECTORS * SS); for (size_t i = 0; i < (size_t)SECTORS * SS; i++) disk[i] = rnd();
  fsize = size; content = malloc(size); for (int i = 0; i < size; i++) content[i] = rnd();
  const int ns = (size - 1) / (int)SS + 1; int left = ns, at = 0; nfr = 0; unsigned pos = 2048 + rnd() % 50;
  while (left > 0) { int n = pieces == 1 ? left : 1 + rnd() % (2 * ns / pieces + 1); if (n > left || nfr == 2999) n = left;
    // the last cluster is longer than the file
    fr[nfr].sector = pos; fr[nfr].count = n + (n == left ? rnd() % 3 : 0); nfr++;
    for (int i = 0; i < n; i++) { int b = size - (at + i) * (int)SS; if (b > (int)SS) b = SS; memcpy(disk + (size_t)(pos + i) * SS, content + (at + i) * SS, b); }
    at += n; left -= n; pos += n + 3 + rnd() % 20; if (pos + left + 100 > SECTORS) { fprintf(stderr, "disk too small\n"); exit(2); } }
}
int main(void)
{
  long total = 0, bad = 0;
  if (module_start(0, 0) != 0 || strcmp(g_dev->name, "fast")) return 1;
  iomanX_iop_device_ops_t *ops = g_dev->ops;
  for (int round = 0; round < 60; round++) {
    SS = round % 7 == 6 ? 4096 : round % 7 == 5 ? 2048 : 512; SECTORS = SS == 512 ? 60000 : 12000;
    const int size = round == 0 ? 1 : round == 1 ? 512 : round == 2 ? 513 : 1 + rnd() % 6000000;
    make(size, round % 3 == 0 ? 1 : 1 + rnd() % 400);
    iomanX_iop_file_t f[4] = {{0}}; int pos[4] = {0};
    for (int i = 0; i < 4; i++) { int r = ops->open(&f[i], "mass0:/THIEF/RES/SND.CRF", 1, 0); if (r) { printf("open %d size %d frags %d\n", r, size, nfr); return 1; } }
    if (fopen_count) return 3;
    for (int k = 0; k < 6000; k++) {
      const int i = rnd() % 4; int w = rnd() % 6;
      if (w == 0) { pos[i] = rnd() % (size + 1); if (ops->lseek(&f[i], pos[i], 0) != pos[i]) bad++; }
      else if (w == 1) { pos[i] = (rnd() % (size + 1)) & ~4095; if (ops->lseek(&f[i], pos[i], 0) != pos[i]) bad++; }
      else if (w == 2 && pos[i] >= 10) { pos[i] -= 10; if (ops->lseek(&f[i], -10, 1) != pos[i]) bad++; }
      else if (w == 3 && size > 5) { pos[i] = size - 5; if (ops->lseek(&f[i], -5, 2) != pos[i]) bad++; }
      const int n = rnd() % 3 == 0 ? 4096 * (rnd() % 5) : rnd() % 20000; const int al = rnd() % 5;
      static u8 out[90000]; memset(out, 0xa5, sizeof out);
      if (rnd() % 50 == 0) fail_reads = 2;
      const int got = ops->read(&f[i], out + 64 + al, n), want = n < size - pos[i] ? n : size - pos[i];
      if (got != want || memcmp(out + 64 + al, content + pos[i], want) || out[63 + al] != 0xa5 || out[64 + al + want] != 0xa5) { bad++; if (bad < 5) printf("round %d pos %d n %d got %d want %d\n", round, pos[i], n, got, want); }
      pos[i] += want; total++;
    }
    // errors: a failing drive, a drive that is gone
    if (size > 4096) { u8 b[4096]; ops->lseek(&f[0], 0, 0); fail_reads = 3; g_sectorValid = 0; if (ops->read(&f[0], b, 4096) != -EIO) bad++; fail_reads = 0;
      gone = 1; if (ops->read(&f[0], b, 4096) != -EIO) bad++; gone = 0; }
    for (int i = 0; i < 4; i++) if (ops->close(&f[i])) bad++;
    for (int i = 0; i < FF_FILES; i++) if (g_files[i].users || g_files[i].frags) bad++;
    // a wrong list must be refused
    lie = 1; iomanX_iop_file_t x = {0}; if (size > 2048 && ops->open(&x, "mass0:/THIEF/RES/SND.CRF", 1, 0) >= 0) { bad++; printf("wrong list taken, size %d\n", size); ops->close(&x); } lie = 0;
    if (ops->open(&x, "mass0:/THIEF/RES/none", 1, 0) != -ENOENT) bad++;
    if (ops->open(&x, "mass0:/THIEF/RES/SND.CRF", 2, 0) != -EACCES) bad++;
  }
  printf("%ld reads, %ld wrong\n", total, bad);
  free(content); free(disk);
  return bad != 0;
}
