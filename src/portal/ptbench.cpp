// See ptbench.h.
#include <lg.h>
#include <config.h>
#include <stdio.h>
#include <string.h>
#include <stdint.h>
#include <ptflatlm.h>
#include <ptbench.h>

#if defined(_EE) || defined(__R5900__)
// EE COUNT register runs at the CPU clock (294.912 MHz) and wraps every
// ~14.5 s; frame deltas are well inside that.
static inline unsigned long long bench_now_us(void)
{
   static unsigned int last = 0;
   static unsigned long long acc = 0;
   unsigned int c;
   __asm__ volatile("mfc0 %0, $9" : "=r"(c));
   acc += (unsigned int)(c - last);
   last = c;
   return acc / 294912ULL * 1000ULL;   // ~1 us resolution after division
}
#else
#include <chrono>
static inline unsigned long long bench_now_us(void)
{
   using namespace std::chrono;
   return (unsigned long long)duration_cast<microseconds>(
      steady_clock::now().time_since_epoch()).count();
}
#endif

#if defined(DARK_PLATFORM_PS2)
extern "C" void RenderBackendPs2FrameStats(uint32_t *uploadBytes, uint32_t *draws,
                                           uint32_t *flushes);
#endif

static FILE *bench_file;
static int bench_checked;
static int bench_frame;
static unsigned long long bench_last_us;

static void bench_open(void)
{
   char path[256];
   bench_checked = 1;
   if (!config_get_raw("render_bench", path, sizeof(path)) || !path[0])
      return;
   bench_file = fopen(path, "w");
   if (!bench_file)
      return;
   int flat = 1;
   if (config_get_int("flat_lightmaps", &flat))
      portal_flat_lightmaps = flat;
   fprintf(bench_file, "# flat_lightmaps=%d classified=%d flat=%d texels_saved=%d\n",
           portal_flat_lightmaps, portal_flatlm_stats.polys_classified,
           portal_flatlm_stats.polys_flat, portal_flatlm_stats.texels_saved);
   fprintf(bench_file, "frame,us,cell,lightmap_draws,flat_draws,gs_upload_bytes,gs_draws,gs_flushes\n");
}

void portal_bench_frame_begin(int cell)
{
   if (!bench_checked)
      bench_open();
   unsigned long long now = bench_now_us();
   uint32_t upload = 0, draws = 0, flushes = 0;
#if defined(DARK_PLATFORM_PS2)
   RenderBackendPs2FrameStats(&upload, &draws, &flushes);
#endif
   if (bench_file && bench_frame > 0)
      fprintf(bench_file, "%d,%llu,%d,%d,%d,%u,%u,%u\n", bench_frame,
              now - bench_last_us, cell,
              portal_flatlm_stats.frame_lightmap_draws,
              portal_flatlm_stats.frame_flat_draws,
              (unsigned)upload, (unsigned)draws, (unsigned)flushes);
   bench_last_us = now;
   ++bench_frame;
   portal_flatlm_stats.frame_lightmap_draws = 0;
   portal_flatlm_stats.frame_flat_draws = 0;
   if (bench_file && (bench_frame & 63) == 0)
      fflush(bench_file);
}

void portal_bench_shutdown(void)
{
   if (bench_file) {
      fclose(bench_file);
      bench_file = NULL;
   }
   bench_checked = 0;
   bench_frame = 0;
}
