// Flat-lightmap classification (PS2 port optimization, platform neutral).
//
// Thief/Thief Gold missions contain many polygons whose static lightmap is a
// single constant level (29-65% of lit polys in the stock campaign, measured
// by tools/ps2/analyze_missions.py).  Such polygons need no lightmap texture:
// they render in one Gouraud pass with the level as vertex intensity, which
// removes a lightmap cache allocation, a texture upload and the second
// texture stage.  Animated or dynamically lit polygons always keep the
// normal path, so lighting behaviour is unchanged.
#pragma once
#ifndef __PTFLATLM_H
#define __PTFLATLM_H

#ifdef __cplusplus
extern "C" {
#endif


// 0 = needs a lightmap; otherwise PTFLATLM_FLAT | grey level (0..255)
#define PTFLATLM_FLAT 0x100
#define PTFLATLM_TOLERANCE 2   // max 8-bit spread treated as constant

extern int portal_flat_lightmaps;          // config "flat_lightmaps", default 1
extern unsigned short *portal_flatlm[];    // per cell, per render poly
extern unsigned short *portal_current_flatlm;

void portal_flatlm_classify_cell(int cell_index);
void portal_flatlm_free_cell(int cell_index);
void portal_flatlm_reset_stats(void);

// Returns the flat grey level 0..255 for render poly `poly_index` of the
// current cell, or -1 when the normal lightmap path must be used.
int portal_flatlm_level(int poly_index, const void *light_map);

typedef struct sPortalFlatLmStats {
   int polys_classified;
   int polys_flat;
   int texels_saved;
   int frame_flat_draws;     // reset each frame by the bench harness
   int frame_lightmap_draws;
} sPortalFlatLmStats;
extern sPortalFlatLmStats portal_flatlm_stats;

#ifdef __cplusplus
}
#endif
#endif
