// Flat-lightmap classification; see ptflatlm.h.
#include <lg.h>
#include <string.h>
#include <wrlimit.h>
#include <wr.h>
#include <wrdb.h>
#include <wrdbrend.h>
#include <ptflatlm.h>

int portal_flat_lightmaps = 1;
// One slot more than cells: the last is the transient sky cell (portbg.c),
// which draw_region(MAX_REGIONS) reads; it stays NULL.
unsigned short *portal_flatlm[MAX_REGIONS + 1];
unsigned short *portal_current_flatlm;
sPortalFlatLmStats portal_flatlm_stats;

#ifdef RGB_LIGHTING
// Grey only: the fast path feeds a scalar vertex intensity.
static int entry_grey(const LightmapEntry *e)
{
   int r = e->A[0], g = e->A[1], b = e->A[2];
   if (r - g > PTFLATLM_TOLERANCE || g - r > PTFLATLM_TOLERANCE ||
       r - b > PTFLATLM_TOLERANCE || b - r > PTFLATLM_TOLERANCE)
      return -1;
   return (r + g + b) / 3;
}
#else
static int entry_grey(const LightmapEntry *e)
{
   // legacy RGB555 entry
   int v = *e;
   int r = v & 0x1f, g = (v >> 5) & 0x1f, b = (v >> 10) & 0x1f;
   if (r != g || g != b) return -1;
   return (r * 255 + 15) / 31;
}
#endif

static unsigned short classify(const PortalLightMap *lt)
{
   int x, y, lo = 256, hi = -1;
   if (lt->data == NULL || lt->w == 0 || lt->h == 0)
      return 0;
   // Any animated layer means intensity can change at runtime.
   if (lt->anim_light_bitmask != 0)
      return 0;
   for (y = 0; y < lt->h; ++y) {
      const LightmapEntry *row = lt->data + y * lt->pixel_row;
      for (x = 0; x < lt->w; ++x) {
         int g = entry_grey(&row[x]);
         if (g < 0) return 0;
         if (g < lo) lo = g;
         if (g > hi) hi = g;
         if (hi - lo > PTFLATLM_TOLERANCE) return 0;
      }
   }
   return (unsigned short)(PTFLATLM_FLAT | ((lo + hi + 1) / 2));
}

void portal_flatlm_classify_cell(int ci)
{
   PortalCell *p = wr_cell[ci];
   int i, n;
   portal_flatlm_free_cell(ci);
   if (p == NULL || p->light_list == NULL || p->num_render_polys == 0)
      return;
   n = p->num_render_polys;
   portal_flatlm[ci] = (unsigned short *)Malloc(n * sizeof(unsigned short));
   for (i = 0; i < n; ++i) {
      unsigned short c = classify(&p->light_list[i]);
      portal_flatlm[ci][i] = c;
      ++portal_flatlm_stats.polys_classified;
      if (c) {
         ++portal_flatlm_stats.polys_flat;
         portal_flatlm_stats.texels_saved += p->light_list[i].w * p->light_list[i].h;
      }
   }
}

void portal_flatlm_free_cell(int ci)
{
   if (portal_flatlm[ci]) {
      Free(portal_flatlm[ci]);
      portal_flatlm[ci] = NULL;
   }
}

void portal_flatlm_reset_stats(void)
{
   memset(&portal_flatlm_stats, 0, sizeof(portal_flatlm_stats));
}

int portal_flatlm_level(int poly_index, const void *light_map)
{
   const PortalLightMap *lt = (const PortalLightMap *)light_map;
   unsigned short c;
   if (!portal_flat_lightmaps || portal_current_flatlm == NULL || lt == NULL)
      return -1;
   // A dynamic light (flare, fire arrow, torch carried past) or an
   // animated layer forces the full lightmap for this frame.
   if (lt->dynamic_light != NULL || lt->anim_light_bitmask != 0)
      return -1;
   c = portal_current_flatlm[poly_index];
   if (!(c & PTFLATLM_FLAT))
      return -1;
   return c & 0xff;
}
