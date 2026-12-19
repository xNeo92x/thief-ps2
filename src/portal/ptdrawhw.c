/*
@Copyright Looking Glass Studios, Inc.
1996,1997,1998,1999,2000 Unpublished Work.
*/

// $Header: r:/t2repos/thief2/src/portal/ptdrawhw.c,v 1.17 2000/02/19 13:18:43 toml Exp $

#include <math.h>
#include <ps2zone.h>   // TEMP

#include <g2pt.h>
#include <r3d.h>
#include <lgd3d.h>
#include <matrix.h>
#include <memall.h>
#include <tmpalloc.h>

#include <palmgr.h>
#include <portwatr.h>
#include <portal_.h>
#include <portclip.h>
#include <porthw.h>
#include <portsky.h>
#include <texmem.h>
#include <wrdbrend.h>
#include <ptflatlm.h>

#include <profile.h>
#include <memall.h>
#include <dbmem.h>   // must be last header! 

#define STATS_ON

#ifdef STATS_ON
  #define STAT(x)     x
#else
  #define STAT(x)
#endif

#define COLOR_WHITE 0x1ffffff

#define MAX_VERT 32

#ifdef STATS_ON
extern int stat_num_poly_drawn;
extern int stat_num_poly_raw;
extern int stat_num_poly_considered;
extern int stat_num_backface_tests;
#endif

int portal_sky_spans = 0;

int portal_hack_blend = BLEND_SRC_DEST;

BOOL pt_lightmap_first = FALSE;

mxs_real two_to_n_minus_fifteen[31] =
{
   1.0/32768.0,
   1.0/16384.0,
   1.0/8192.0,
   1.0/4096.0,
   1.0/2048.0,
   1.0/1024.0,
   1.0/512.0,
   1.0/256.0,
   1.0/128.0,
   0.015625,
   0.03125,
   0.0625,
   0.125,
   0.25,
   0.5,
   1.0,
   2.0,
   4.0,
   8.0,
   16.0,
   32.0,
   64.0,
   128.0,
   256.0,
   512.0,
   1024.0,
   2048.0,
   4096.0,
   8192.0,
   16384.0,
   32768.0,
};

#ifdef DBG
static mxs_real two_to_n(int n)
{
   AssertMsg1((n>=-12) && (n<=12), "two_to_n(): %i is out of range [-12 to 12]", n);
   return two_to_n_minus_fifteen[n+15];
}
#else
#define two_to_n(n) (two_to_n_minus_fifteen[(n)+15])
#endif

extern BOOL g_zbuffer;
extern int max_draw_polys;
extern bool show_lightmap;
extern bool portal_clip_poly;
extern int portal_clip_num;
extern PortalCell *cur_cell;
extern float *portal_current_wrext_u_base;
extern float *portal_current_wrext_v_base;

extern int portbg_clip_sky(int, r3s_phandle *, r3s_phandle **);
extern void draw_polygon_wireframe(r3s_phandle *points, int num_points, uint color);
extern void draw_polygon_vertices(r3s_phandle *points, int num_points, uint color);
extern void draw_background_hack();
extern int compute_mip(PortalPolygonRenderInfo *render, PortalPlane *p);
extern bool poly_outline_by_flags(PortalPolygonCore *poly, r3s_phandle *points,
                           int MIP_level);
extern mxs_vector *get_cached_vector(mxs_vector *where, mxs_vector *v);

typedef struct scale_info {
#ifdef DARK_PLATFORM_PS2   // no double-precision FPU on the EE
   float u0, v0, scale_u, scale_v;
#else
   double u0, v0, scale_u, scale_v;
#endif
} scale_info;

// Flat-lightmap fast path (ptflatlm.h): one Gouraud pass, texel * level/255,
// identical to the texture*lightmap modulate of the two-stage path.
static void draw_flat_lit(r3s_texture tex, int n, r3s_phandle *final, int level)
{
   int k;
   float i = level * (1.0f / 255.0f);
   for (k = 0; k < n; ++k)
      final[k]->grp.i = i;
   lgd3d_set_texture_wrapping(0, TRUE);
   lgd3d_lit_tmap_setup(tex);
   lgd3d_lit_trifan(n, final);
   r3d_do_setup = TRUE;
   ++portal_flatlm_stats.frame_flat_draws;
}

static int flat_level_for(PortalPolygonCore *poly, PortalPolygonRenderInfo *render,
                          PortalLightMap *lt)
{
   if (lt == NULL || (poly->flags & (RENDER_DOESNT_LIGHT | PORTAL_SPLITS_OBJECT)))
      return -1;
   return portal_flatlm_level((int)(render - cur_cell->render_list), lt);
}

static mxs_real portal_texture_base_u(PortalPolygonRenderInfo *render)
{
   if (portal_current_wrext_u_base)
      return portal_current_wrext_u_base[render - cur_cell->render_list];
   return render->u_base / 4096.0f;
}

static mxs_real portal_texture_base_v(PortalPolygonRenderInfo *render)
{
   if (portal_current_wrext_v_base)
      return portal_current_wrext_v_base[render - cur_cell->render_list];
   return render->v_base / 4096.0f;
}



// this is to set up the sky hack under lgd3d
int portal_sky_id=-1;
static float portal_w_min;
static float portal_z_max;
void portal_setup_star_hack(int tex_id)
{
   portal_sky_id = tex_id;
}

void portal_set_znearfar(double z_near, double z_far)
{
   portal_w_min = (float)(1.0/z_far);
   portal_z_max = (float)z_far;
}



static void ptlgd3d_calc_uv(int n, r3s_phandle *vlist, scale_info *info)
{
   int i;
   for (i=0; i < n; ++i) {
      double sx = vlist[i]->grp.sx / 65536.0;
      double sy = vlist[i]->grp.sy / 65536.0;
      double c = (g2pt_tmap_data[2] + g2pt_tmap_data[5]*sx + g2pt_tmap_data[8]*sy);
      double ic = 1/c;

      double u = g2pt_tmap_data[0]+g2pt_tmap_data[3]*sx + g2pt_tmap_data[6]*sy;
      double v = g2pt_tmap_data[1]+g2pt_tmap_data[4]*sx + g2pt_tmap_data[7]*sy;
      vlist[i]->grp.u = (mxs_real)((u*ic/65536) * info->scale_u + info->u0);
      vlist[i]->grp.v = (mxs_real)((v*ic/65536) * info->scale_v + info->v0);
      vlist[i]->grp.i = 1.0;
      // if background hack, fixup w values to match texture not skypoly
   }
}

static void ptlgd3d_recalc_uv_vlist(int n, r3s_phandle *vlist, scale_info *info)
{
   int i;
   for (i=0; i < n; ++i) {
      vlist[i]->grp.u = (mxs_real)(vlist[i]->grp.u + info->u0);
      vlist[i]->grp.v = (mxs_real)(vlist[i]->grp.v + info->v0);
      vlist[i]->grp.u = (mxs_real)(vlist[i]->grp.u * info->scale_u);
      vlist[i]->grp.v = (mxs_real)(vlist[i]->grp.v * info->scale_v);
   }
}

static void ptlgd3d_recalc_uv(int n, LGD3D_tex_coord *uvs, scale_info *info)
{
   int i;
   for (i=0; i < n; ++i) {
      uvs[i].u = (float)(uvs[i].u + info->u0);
      uvs[i].v = (float)(uvs[i].v + info->v0);
      uvs[i].u = (float)(uvs[i].u * info->scale_u);
      uvs[i].v = (float)(uvs[i].v * info->scale_v);
   }
}

typedef struct water_info {
   ushort *pal;
   r3s_texture tex;
   uchar pal_index;
   uchar pad;
   short w;
} water_info;


static water_info *water_info_list=NULL;
static int num_water_textures = 0;

static void init_water_pal(water_info *info, ushort alpha, ushort argb, uchar *pal24)
{
   int i;
   ushort *pal = info->pal;

   if (pal == NULL) {
      pal = (ushort *)Malloc(512);
      info->pal = pal;
   }

   pal[0] = argb;
   for (i=1; i<256; i++)
      pal[i] = alpha + ((pal24[3*i]>>4)<<8) +
                        ((pal24[3*i+1]>>4)<<4) +
                        (pal24[3*i+2]>>4);
}

ushort pt_default_water_texture_flags = BMF_TRANS;

/////////////////////////////////////////////////////////////////////////////
// Setup water hack. Must be called before water can be rendered in hardware.
// num_textures = number of water textures;
// tex_list = pointer to array of pointers to water textures;
// alpha_list = pointer to array of alpha values for each texture
// rgb_list = pointer to array of rgb values for each texture
//
// Before any water texture can be released, portal_cleanup_water_hack() must be called.
// Any call to portal_setup_water_hack() effectively calls portal_cleanup_water_hack() first.

EXTERN BOOL g_lgd3d;

void portal_setup_water_hack(int num_textures, r3s_texture *tex_list, float *alpha_list, int *rgb_list)
{
   int i;

   if (water_info_list != NULL) {
      for (i=0; i<num_water_textures; i++) {
         water_info *info = &water_info_list[i];
         r3s_texture tex = info->tex;
         if (info->pal != NULL)
         {
            Free(info->pal);
            info->pal = NULL;
         }
         if (tex != NULL)
         {
            AssertMsg(tex->w == info->w,
               "Water info out of synch!\n Probable cause: freed water texture in water info list.");
            while (tex->w > 0) {
               tex->align = info->pal_index;
               tex++;
            }
         }
      }
      Free(water_info_list);
      water_info_list = NULL;
   }

   num_water_textures = num_textures;

   if ((num_water_textures <= 0)||(!g_lgd3d))
      return;

   water_info_list = Calloc(num_water_textures * sizeof(*water_info_list));

   for (i = 0; i<num_water_textures; i++) {
      r3s_texture tex;
      short alpha;
      short argb;
      ushort flags;
      uchar *pal24;
      water_info *info=&water_info_list[i];

      if (tex_list != NULL) {
         tex = tex_list[i];
         info->tex = tex;
         info->pal_index = tex->align;
         info->w = tex->w;
         pal24 = palmgr_get_pal(tex->align);
         flags = tex->flags;
         while (tex->w > 0) {
            tex->align = i;
            tex++;
         }
      } else {
         info->tex = NULL;
         pal24 = grd_pal;
         flags = pt_default_water_texture_flags;
      }

      alpha = (short)(0xf * alpha_list[i]);
      alpha <<= 12;
      if (flags & BMF_TRANS) {
         argb = alpha + ((rgb_list[3*i]>>4)<<8) + ((rgb_list[3*i+1]>>4)<<4) + (rgb_list[3*i+2]>>4);
         init_water_pal(info, (ushort )0xf000, argb, pal24);
      } else {
         argb = alpha + ((pal24[0]>>4)<<8) +
                        ((pal24[1]>>4)<<4) +
                        (pal24[2]>>4);
         init_water_pal(info, alpha, argb, pal24);
      }
   }
}

void portal_cleanup_water_hack(void)
{
   portal_setup_water_hack(0, NULL, NULL, NULL);
}

// this is quite hateful.

#define MAX_WATER_POINTS 1024
#define MAX_WATER_POLYS 256
static r3s_point water_points[MAX_WATER_POINTS];
static int water_polys[MAX_WATER_POLYS];
static r3s_texture water_textures[MAX_WATER_POLYS];
static int num_water_points=0;
float hw_water_tex_scale=1.0;

int num_water_polys=0;

void (*portal_queue_water_poly)() = NULL;

static void queue_water_poly(r3s_texture tex, int n, r3s_phandle *vlist)
{
   int i;
   r3s_point *dest;
   float u_offset, v_offset;

   if (num_water_polys >= MAX_WATER_POLYS) {
      Warning(("Too many water polys! increase MAX_WATER_POLYS\n"));
      return;
   }
   if (num_water_points + n > MAX_WATER_POINTS) {
      Warning(("Too many water points! increase MAX_WATER_POINTS\n"));
      return;
   }

   water_textures[num_water_polys] = tex;
   water_polys[num_water_polys] = n;

   dest = &water_points[num_water_points];

   *dest = *(vlist[0]);
   dest->grp.u *= hw_water_tex_scale;
   dest->grp.v *= hw_water_tex_scale;

   u_offset = floorf(dest->grp.u);
   v_offset = floorf(dest->grp.v);

   dest->grp.u -= u_offset;
   dest->grp.v -= v_offset;

   ++dest;
   for (i=1; i<n; i++) {
      *dest = *(vlist[i]);
      dest->grp.u *= hw_water_tex_scale;
      dest->grp.v *= hw_water_tex_scale;
      dest->grp.u -= u_offset;
      dest->grp.v -= v_offset;
      ++dest;
   }

   num_water_points += n;
   num_water_polys++;
   if (portal_queue_water_poly != NULL)
      portal_queue_water_poly();
}

static void render_water_poly(r3s_texture tex, int n, r3s_phandle *vlist)
{
   int i;
   float u_offset, v_offset;

   vlist[0]->grp.u *= hw_water_tex_scale;
   vlist[0]->grp.v *= hw_water_tex_scale;

   u_offset = floorf(vlist[0]->grp.u);
   v_offset = floorf(vlist[0]->grp.v);

   vlist[0]->grp.u -= u_offset;
   vlist[0]->grp.v -= v_offset;

   for (i=1; i<n; i++) {
      r3s_phandle p = vlist[i];
      p->grp.u *= hw_water_tex_scale;
      p->grp.v *= hw_water_tex_scale;
      p->grp.u -= u_offset;
      p->grp.v -= v_offset;
   }

   gr_set_fill_type(FILL_BLEND);
   lgd3d_set_blend(TRUE);

   AssertMsg(water_info_list != NULL, "Must call portal_setup_water_hack() before rendering water in hardware!");

   if (tex->align >= num_water_textures)
      lgd3d_set_alpha_pal(water_info_list[0].pal);
   else
      lgd3d_set_alpha_pal(water_info_list[tex->align].pal);
   r3_set_texture(tex);
   r3_draw_poly(n, vlist);
   lgd3d_set_blend(FALSE);
   gr_set_fill_type(FILL_NORM);
}

void portal_render_water_polys(int n)
{
   static int start=0;
   static r3s_point *next_poly = water_points;
   int i, end;

   end = start + n;

   AssertMsg(water_info_list != NULL, "Must call portal_setup_water_hack() before rendering water in hardware!");
   AssertMsg(end <= num_water_polys, "portal_render_water_polys(): too many polys requested!");

   r3_start_block();
   r3_set_clipmode(R3_CLIP);
   r3_set_polygon_context(R3_PL_POLYGON | R3_PL_TEXTURE | R3_PL_UNLIT);
   r3d_do_setup = TRUE;

   gr_set_fill_type(FILL_BLEND);

   for (i=start; i < end; i++) {
      int j, n = water_polys[i];
      r3s_texture tex = water_textures[i];
      r3s_phandle *vlist = (r3s_phandle *)temp_malloc(n * sizeof(r3s_phandle));

      for (j=0; j<n; j++)
         vlist[j] = &next_poly[j];
      next_poly += n;

      if (tex->align >= num_water_textures)
         lgd3d_set_alpha_pal(water_info_list[0].pal);
      else
         lgd3d_set_alpha_pal(water_info_list[tex->align].pal);

      r3_set_texture(tex);
      r3_draw_poly(n, vlist);
      temp_free(vlist);
   }

   gr_set_fill_type(FILL_NORM);

   r3_end_block();

   if (end < num_water_polys)
      start = end;
   else {
      start = 0;
      next_poly = water_points;
      num_water_polys = 0;
      num_water_points = 0;
   }
}


extern BOOL bRenderNewSky;

static bool is_new_sky_surface(ushort texture_id)
{
   // Portal traversal treats both texture zero and the reserved legacy-sky
   // range as openings through which the enhanced sky is visible.  Texture
   // zero normally resolves to the missing-texture checkerboard, so testing
   // only for a NULL bitmap paints that fallback over NewDark missions whose
   // sky portals use zero (including The Black Parade).
   return texture_id == 0 ||
      (texture_id >= BACKHACK_IDX && texture_id < TEXMEM_RESERVED_LIMIT);
}

bool portal_is_star_sky_texture(ushort texture_id)
{
   // WREXT stores its sky portal as texture zero.  In legacy star-sky mode
   // that is an alias for BACKHACK_IDX, whose locked invisible bitmap and
   // far-plane treatment reveal the star field.  Do not apply the alias in
   // textured-sky mode, where texture zero may be a genuine missing texture.
   return texture_id == portal_sky_id ||
      (texture_id == 0 && portal_sky_id == BACKHACK_IDX);
}


void draw_surface_lgd3d(PortalPolygonCore *poly, PortalPolygonRenderInfo *render,
                        PortalLightMap *lt, int voff, void *clip)
{
   int flat_level = -1;
   int i,n;
   int desired_mip;
   hw_render_info hw;
   r3s_phandle vlist[MAX_VERT], *final;
   scale_info info;
   bool motion, post_clip_uv, zsky = FALSE;
   bool star_sky;

   n = poly->num_vertices;
   AssertMsg (n <= MAX_VERT, "draw_surface: too many vertices.");

   hw.tex = portal_get_texture(render->texture_id);
   hw.lm = NULL;

   if (bRenderNewSky && (!hw.tex || is_new_sky_surface(render->texture_id)))
   {
      END_PROF;
      return;
   }

   star_sky = !bRenderNewSky &&
      portal_is_star_sky_texture(render->texture_id);
   if (star_sky && render->texture_id == 0)
      hw.tex = portal_get_texture(portal_sky_id);

   motion = poly->motion_index && portal_cell_motion[poly->motion_index].in_motion;
   post_clip_uv = (hw.tex == NULL)||portal_clip_num||motion;
   if (!post_clip_uv)
   {
      mxs_real uv;
      mxs_vector *p_uvec, *p_vvec, *anchor;
      mxs_real u_scale, v_scale;
      mxs_real u_base, v_base;
      mxs_real u2, v2;

      u_scale = two_to_n(6 - hw.tex->wlog);
      v_scale = two_to_n(6 - hw.tex->hlog);
      u_scale /= portal_worldrep_texture_scale;
      v_scale /= portal_worldrep_texture_scale;

      p_uvec = &render->tex_u;
      p_vvec = &render->tex_v;
      anchor = &(cur_pool[r_vertex_list[voff + render->texture_anchor]]);
      uv = mx_dot_vec(p_uvec, p_vvec);

      u_base = portal_texture_base_u(render) * u_scale; // u translation
      v_base = portal_texture_base_v(render) * v_scale; // v translation

      u2 = mx_mag2_vec(p_uvec);
      v2 = mx_mag2_vec(p_vvec);

      if (uv == 0.0) {
         mxs_vector uvec, vvec;

         mx_scale_vec(&uvec, p_uvec, u_scale/u2);
         mx_scale_vec(&vvec, p_vvec, v_scale/v2);
         for (i=0; i < n; ++i) {
            mxs_vector *wvec = &cur_pool[r_vertex_list[voff + i]];
            mxs_vector delta;
            r3s_phandle p = &cur_ph[r_vertex_list[voff + i]];

            mx_sub_vec(&delta, wvec, anchor);
            vlist[i] = p;
            p->grp.u = mx_dot_vec(&delta, &uvec) + u_base;
            p->grp.v = mx_dot_vec(&delta, &vvec) + v_base;
         }
      } else {
         mxs_real uvu, uvv, denom;

         denom = 1.0f/(u2*v2 - (uv*uv));

         u2 *= v_scale * denom;
         v2 *= u_scale * denom;
         uvu = u_scale * denom * uv;
         uvv = v_scale * denom * uv;
         for (i=0; i<n; ++i) {
            mxs_vector *wvec = &cur_pool[r_vertex_list[voff + i]];
            mxs_vector delta;
            mxs_real du, dv;
            r3s_phandle p = &cur_ph[r_vertex_list[voff + i]];

            mx_sub_vec(&delta, wvec, anchor);
            du = mx_dot_vec(&delta, p_uvec);
            dv = mx_dot_vec(&delta, p_vvec);
            vlist[i] = p;
            p->grp.u = u_base + v2 * du - uvu * dv;
            p->grp.v = v_base + u2 * dv - uvv * du;
         }
      }


      // clip against the view cone
      r3_set_clip_flags(R3_CLIP_UV);
   } else {
      for (i=0; i < n; ++i) {
         vlist[i] = &cur_ph[r_vertex_list[voff + i]];
      }
      r3_set_clip_flags(0); // why isn't there an R3_CLIP_NONE?
   }

   n = r3_clip_polygon(n, vlist, &final);

   if (n <= 2) { END_PROF; return; }
   STAT(++stat_num_poly_considered;)

   // check for trivial reject against the portal
   if (portal_clip_poly &&
       (portclip_clip_polygon(n, final, NULL, clip) == 0))
      { END_PROF; return; }

   if (!hw.tex) {
      draw_background_hack(n, final);
      END_PROF;
      return;  // an invisible portal, or background hack
   }

   if (portal_clip_num) { // only true if it's the sky
      n = portbg_clip_sky(n, final, &final);
   } else {
      desired_mip = compute_mip(render, &cur_cell->plane_list[poly->planeid]);
      hw.mip_level = 0;
      while (desired_mip > 0) {
         if (hw.tex[1].w == 0)
             break; // not enough mip levels
         ++hw.mip_level;
         --desired_mip;
         ++hw.tex;
      }
   }

#ifdef STATS_ON
   ++stat_num_poly_drawn;
   if (stat_num_poly_drawn > max_draw_polys) return;
#endif

#ifndef SHIP
   if (poly_outline_by_flags(poly, vlist, hw.mip_level)) {
      END_PROF;
      return;
   }
#endif // ~SHIP

#ifdef DBG_ON
   if (hw.tex->w & (hw.tex->w - 1))
      Error(1, "Texture non-power-of-two in w!\n");
   if (hw.tex->h & (hw.tex->h - 1))
      Error(1, "Texture non-power-of-two in h!\n");
#endif

   flat_level = flat_level_for(poly, render, lt);
   if ((lt == NULL)||(poly->flags & RENDER_DOESNT_LIGHT)||(flat_level >= 0)) {
      hw.lm = NULL;
   } else {
      porthw_get_cached_lightmap(&hw, render, lt);
      if (hw.lm) ++portal_flatlm_stats.frame_lightmap_draws;
   }

   if (star_sky)
   {
      // don't need to lightmap!
      hw.lm = NULL;
      switch (ptsky_type) {
      case PTSKY_SPAN:
         portal_sky_spans += ptsky_calc_spans(n, final);
         break;
      case PTSKY_ZBUFFER:
         zsky = TRUE;
         break;
      case PTSKY_NONE:
         goto poly_done;
      }
   }
   else if (portal_sky_spans > 0)
   {
      ptsky_render_stars();
      portal_sky_spans = 0;
   }

   PS2_ZONE_BEGIN(zpc1);   // TEMP
   if (post_clip_uv) {
      mxs_vector u_vec, v_vec, pt;
      PS2_ZONE_COUNT(motion ? "dr:pcmotion" : "dr:pcclip", 1);
      if (motion) {
         portal_position_portal_texture(&u_vec, &v_vec, &pt,
               &(cur_pool[r_vertex_list[voff + render->texture_anchor]]),
               render, &cur_cell->plane_list[poly->planeid],
               &portal_cell_motion[poly->motion_index]);

         g2pt_calc_uvw_deltas(&pt, &u_vec, &v_vec);
      } else {
         mxs_real usc, vsc;
         usc = (mxs_real)portal_texture_base_u(render); // u translation
         vsc = (mxs_real)portal_texture_base_v(render); // v translation

         get_cached_vector(&u_vec, &render->tex_u);
         get_cached_vector(&v_vec, &render->tex_v);
         mx_scale_add_vec(&pt, &(vlist[render->texture_anchor]->p), &u_vec, -usc);
         mx_scale_add_vec(&pt, &pt, &v_vec, -vsc);

         // This gives us our 3x3 texture perspective correction matrix.
         g2pt_calc_uvw_deltas(&pt, &u_vec, &v_vec);
      }

      if (portal_clip_num) {
         // for sky, remap coordinates from 0..tex->w to 0.5..tex->w-0.5

         info.scale_u = (hw.tex->w-1) * two_to_n(-hw.tex->wlog);
         info.scale_v = (hw.tex->h-1) * two_to_n(-hw.tex->hlog);
         info.u0 = two_to_n(-hw.tex->wlog - 1);
         info.v0 = two_to_n(-hw.tex->hlog - 1);
      } else {
         int mip_log = 6 - hw.mip_level;
         info.scale_u = two_to_n(mip_log - hw.tex->wlog);
         info.scale_v = two_to_n(mip_log - hw.tex->hlog);
         info.u0 = info.v0 = 0.0;
      }
      info.scale_u /= portal_worldrep_texture_scale;
      info.scale_v /= portal_worldrep_texture_scale;
      ptlgd3d_calc_uv(n, final, &info);
   }
   PS2_ZONE_END(zpc1, "dr:postclipuv");

   if (hw.lm != NULL) {
      int pix_per_lm = 4 - hw.mip_level;
      int log_scale_u = hw.tex->wlog - pix_per_lm;
      int log_scale_v = hw.tex->hlog - pix_per_lm;
// This is necessary because wlog is actually log2(row), _not_ log2(w)
// Shoot me now; it's my own fault. -kevin
#ifdef RGB_LIGHTING
      info.scale_u = two_to_n(log_scale_u - (hw.lm->wlog - 2));
#else
      info.scale_u = two_to_n(log_scale_u - hw.lm->wlog);
#endif
      info.scale_v = two_to_n(log_scale_v - hw.lm->hlog);
      // WREXT's serialized projection and lightmap dimensions already use
      // its higher-resolution coordinate space.  Only the base-texture pass
      // above removes that scale; the lightmap transform remains unchanged.
      info.u0 = (hw.lm_u0 - lt->base_u) * two_to_n(-log_scale_u);
      info.v0 = (hw.lm_v0 - lt->base_v) * two_to_n(-log_scale_v);
#ifndef SHIP
      if (pt_lightmap_first) {
         float *uv_save = temp_malloc(2*n*sizeof(float));
         int i;

         for (i=0; i<n; i++) {
            uv_save[2*i] = final[i]->grp.u;
            uv_save[2*i+1] = final[i]->grp.v;
         }
         ptlgd3d_recalc_uv_vlist(n, final, &info);
         lgd3d_set_texture_wrapping(0, FALSE);
         r3_set_texture(hw.lm);
         r3_draw_poly(n, final);
         for (i=0; i<n; i++) {
            final[i]->grp.u = uv_save[2*i];
            final[i]->grp.v = uv_save[2*i+1];
         }
         lgd3d_set_blend(TRUE);
         lgd3d_blend_multiply(portal_hack_blend);
         temp_free(uv_save);
      }
#endif
   }

   // Are we a translucent medium border (e.g., water)?
   if (poly->flags & PORTAL_SPLITS_OBJECT)
   {
      if (g_zbuffer)
         queue_water_poly(hw.tex, n, final);
      else
         render_water_poly(hw.tex, n, final);
      goto poly_done;
   }

   lgd3d_set_texture_wrapping(0, TRUE);
   r3_set_texture(hw.tex);

   if (zsky) {
      int i;
      // render it real far away, so stars will render in front

      float *zw_save;
      zw_save = (float *)temp_malloc(2*n*sizeof(float));
      for (i=0; i<n; i++) {
         zw_save[i] = final[i]->p.z;
         zw_save[i+n] = final[i]->grp.w;
         final[i]->p.z = portal_z_max;
         final[i]->grp.w = portal_w_min;
      }
      r3_draw_poly(n, final);
      for (i=0; i<n; i++) {
         final[i]->p.z =   zw_save[i];
         final[i]->grp.w = zw_save[i+n];
      }
      temp_free(zw_save);
   }
   else if (flat_level >= 0 && !star_sky)
      draw_flat_lit(hw.tex, n, final, flat_level);
   else
      r3_draw_poly(n, final);

   // is there a lightmap?

   if (hw.lm != NULL)
   {
#ifndef SHIP
      // rendered already?
      if (pt_lightmap_first) {
         lgd3d_blend_normal();
         lgd3d_set_blend(FALSE);
      } else
#endif
      {

         // render it...

         ptlgd3d_recalc_uv_vlist(n, final, &info);


#ifndef SHIP
         if (show_lightmap) {
            r3_set_texture(hw.lm);
            r3_draw_poly(n, final);
         } else
#endif
         {
            lgd3d_blend_multiply(portal_hack_blend);
            lgd3d_set_blend(TRUE);
#ifdef RGB_LIGHTING
            lgd3d_set_alpha(0.5);
#endif
            r3_set_texture(hw.lm);
            r3_draw_poly(n, final);
            lgd3d_blend_normal();
            lgd3d_set_blend(FALSE);
#ifdef RGB_LIGHTING
            lgd3d_set_alpha(1.0);
#endif
         }
      }
   }

poly_done:
#ifndef SHIP
   if (draw_wireframe_around_tmap) {
      draw_polygon_wireframe(final, n, COLOR_WHITE+2);
      draw_polygon_vertices(final, n, COLOR_WHITE);
   }
#endif // ~SHIP

   END_PROF;
   return;
}



#include <ps2zone.h>

int g_ps2UvInline = 1;   // !uvinline 0: matrix library calls per vertex

#ifdef DARK_PLATFORM_PS2
extern int r3_code_polygon_fast(int n, r3s_phandle *src);
extern int r3_ccodes_and, r3_ccodes_or;
int g_ps2EarlyReject = 1;   // !earlyrej 0: clip tests after the UVs again
extern int g_ps2WorldVu;    // gs_backend.c, !worldvu
extern int lgd3d_ps2_world_fan(int n, r3s_point **ppl, const float *const *wp, const float *fc);
extern int lgd3d_ps2_world_list_begin(void);
extern int lgd3d_ps2_world_list_fan(int n, r3s_point **ppl, const float *const *wp,
                                    const float *fc, int texChanged);

// The u/v of a polygon whose mapping went to fc (see below) for the CPU
// path: the same affine function VU1 evaluates.
static void ps2_fill_uv(int n, r3s_phandle *vl, const float *const *wp, const float *fc)
{
   int i;
   for (i = 0; i < n; ++i) {
      const float dx = wp[i][0] - fc[0], dy = wp[i][1] - fc[1], dz = wp[i][2] - fc[2];
      vl[i]->grp.u = dx*fc[4] + dy*fc[6] + dz*fc[8] + fc[10];
      vl[i]->grp.v = dx*fc[5] + dy*fc[7] + dz*fc[9] + fc[11];
   }
}

// Guard band: every corner within 4 screen half-widths/heights of the
// centre (and in front, checked by the caller), so the GS coordinates
// (12.4 fixed point around 2048) cannot overflow.  !guard 0: r3 clips.
int g_ps2GuardBand = 1;
static int ps2_in_guard(int n, r3s_phandle *vl)
{
   const float gx = 4.0f * r3d_glob.x_clip, gy = 4.0f * r3d_glob.y_clip;
   int i;
   for (i = 0; i < n; ++i) {
      const float z = vl[i]->p.z, x = vl[i]->p.x, y = vl[i]->p.y;
      if (x > gx * z || x < -gx * z || y > gy * z || y < -gy * z) return 0;
   }
   return 1;
}

// ---- Deferred world polygons -------------------------------------------
// The hardware path never clips polygons to portals: the image comes from
// drawing cells back to front, and every world polygon writes its z (the
// scene starts with a cleared z buffer).  Lightmapped polygons that need no
// clipping are collected here instead of drawn, and drawn at the end of the
// cell loop (or earlier, see below) sorted by lightmap page and texture,
// with the z test on.  Polygons still drawn immediately (clipped ones,
// water, ...) write correct z without testing it, so for any two surfaces
// the nearer one wins either way: the same image, with far fewer texture
// switches and VU1 batches.  Anything drawn with a z that is not its own
// (the z-buffered star sky) flushes the list first, so painter's order
// holds there.  The cell points stay valid until free_cell, after the
// flush.  !wdefer 0: draw immediately as before.
int g_ps2WorldDefer = 1;
#define WD_MAX     1024
#define WD_PTRS    8192
#define WD_GROUPS  256
typedef struct {
   float fc[16];
   int off;            // corners in g_wdPP / g_wdWP
   short n, next;      // next polygon of the same group, -1 = last
} sWdPoly;
// Polygons with the same fog, lightmap page and texture, in one list
typedef struct {
   r3s_texture tex, lm;
   int fog;
   short head, tail;
} sWdGroup;
static sWdPoly g_wd[WD_MAX];
static sWdGroup g_wdGroup[WD_GROUPS];
static unsigned char g_wdOrder[WD_GROUPS];
static r3s_point *g_wdPP[WD_PTRS];
static const float *g_wdWP[WD_PTRS];
static int g_wdN, g_wdPtrs, g_wdGroups, g_wdLast = -1;

static int wd_group_compare(const void *a, const void *b)
{
   const sWdGroup *x = &g_wdGroup[*(const unsigned char *)a];
   const sWdGroup *y = &g_wdGroup[*(const unsigned char *)b];
   if (x->fog != y->fog) return x->fog - y->fog;
   if (x->lm != y->lm) return (char *)x->lm < (char *)y->lm ? -1 : 1;
   return (char *)x->tex < (char *)y->tex ? -1 : (x->tex != y->tex);
}

void ps2_world_flush(void)
{
   r3s_texture lm = NULL;
   int g, fog = -1;
   const int fog_was = lgd3d_is_fog_on(), z_was = lgd3d_is_zcompare_on();
   PS2_ZONE_BEGIN(zf);   // TEMP
   if (!g_wdN) return;
   PS2_ZONE_COUNT("wd:polys", g_wdN);   // TEMP
   PS2_ZONE_COUNT("wd:groups", g_wdGroups);   // TEMP
   for (g = 0; g < g_wdGroups; ++g) g_wdOrder[g] = (unsigned char)g;
   qsort(g_wdOrder, g_wdGroups, sizeof(g_wdOrder[0]), wd_group_compare);
   PS2_ZONE_LAP(zf, "wd:sort");   // TEMP
   lgd3d_set_zcompare(TRUE);
   lgd3d_set_texture_wrapping(1, FALSE);
   lgd3d_set_texture_wrapping(0, TRUE);
   lgd3d_ps2_world_list_begin();
   for (g = 0; g < g_wdGroups; ++g) {
    const sWdGroup *gr = &g_wdGroup[g_wdOrder[g]];
    int i, first = 1;
    if (gr->fog != fog) { fog = gr->fog; lgd3d_set_fog_enable(fog); }
    if (gr->lm != lm) {
       lm = gr->lm;
       lgd3d_set_texture_level(1);
       lgd3d_set_texture(lm);
       lgd3d_set_texture_level(0);
    }
    lgd3d_set_texture(gr->tex);
    for (i = gr->head; i >= 0; i = g_wd[i].next, first = 0) {
      sWdPoly *w = &g_wd[i];
      r3s_point **pp = &g_wdPP[w->off];
      const float *const *wp = &g_wdWP[w->off];
      if (!lgd3d_ps2_world_list_fan(w->n, pp, wp, w->fc, first)) {
         // the CPU path, as draw_surface_multitexture's
         LGD3D_tex_coord uv2[64], *puv2[64];
         int k;
         ps2_fill_uv(w->n, pp, wp, w->fc);
         for (k = 0; k < w->n; ++k) {
            uv2[k].u = pp[k]->grp.u * w->fc[12] + w->fc[14];
            uv2[k].v = pp[k]->grp.v * w->fc[13] + w->fc[15];
            puv2[k] = &uv2[k];
         }
         lgd3d_TrifanMTD(w->n, pp, puv2);
         first = 1;   // lgd3d state may have changed
      }
    }
   }
   r3d_do_setup = TRUE;
   g_wdN = g_wdPtrs = g_wdGroups = 0;
   g_wdLast = -1;
   lgd3d_set_zcompare(z_was);
   if (fog != fog_was) lgd3d_set_fog_enable(fog_was);
   PS2_ZONE_END(zf, "wd:flush");   // TEMP
}

// Returns 0 when the polygon must be drawn now (list off or too large).
static int ps2_world_defer(int n, r3s_phandle *pp, const float *const *wp, const float *fc,
                           r3s_texture tex, r3s_texture lm)
{
   sWdPoly *w;
   sWdGroup *gr;
   int i, g;
   const int fog = !!lgd3d_is_fog_on();
   if (!g_ps2WorldDefer || n > 36) return 0;
   if (g_wdN == WD_MAX || g_wdPtrs + n > WD_PTRS) ps2_world_flush();
   g = g_wdLast;
   if (g < 0 || g_wdGroup[g].tex != tex || g_wdGroup[g].lm != lm || g_wdGroup[g].fog != fog) {
      for (g = 0; g < g_wdGroups; ++g)
         if (g_wdGroup[g].tex == tex && g_wdGroup[g].lm == lm && g_wdGroup[g].fog == fog) break;
      if (g == g_wdGroups) {
         if (g == WD_GROUPS) { ps2_world_flush(); g = 0; }
         gr = &g_wdGroup[g];
         gr->tex = tex; gr->lm = lm; gr->fog = fog; gr->head = gr->tail = -1;
         g_wdGroups = g + 1;
      }
      g_wdLast = g;
   }
   gr = &g_wdGroup[g];
   w = &g_wd[g_wdN];
   w->n = (short)n;
   w->next = -1;
   if (gr->tail >= 0) g_wd[gr->tail].next = (short)g_wdN; else gr->head = (short)g_wdN;
   gr->tail = (short)g_wdN;
   ++g_wdN;
   w->off = g_wdPtrs;
   for (i = 0; i < 16; ++i) w->fc[i] = fc[i];
   for (i = 0; i < n; ++i) { g_wdPP[g_wdPtrs + i] = pp[i]; g_wdWP[g_wdPtrs + i] = wp[i]; }
   g_wdPtrs += n;
   return 1;
}
#endif

void draw_surface_multitexture(PortalPolygonCore *poly, PortalPolygonRenderInfo *render,
                        PortalLightMap *lt, int voff, void *clip)
{
   int flat_level = -1;
   int i,n;
   int desired_mip;
   hw_render_info hw;
   r3s_phandle vlist[MAX_VERT], *final;
   scale_info info;
   bool motion, post_clip_uv, zsky = FALSE;
   bool star_sky;
   bool early_accept = FALSE, portal_ok = FALSE;
#ifdef DARK_PLATFORM_PS2
   // VU1 computes the u/v (lgd3d_ps2_world_fan): fc holds the polygon's
   // mapping (anchor; du/dx, dv/dx, du/dy, dv/dy, du/dz, dv/dz; u, v at the
   // anchor; lightmap scale and offset), wpts the corners' world points.
   bool vu_uv = FALSE, guard = FALSE;
   float fc[16];
   const float *wpts[MAX_VERT];
#endif

   PS2_ZONE_BEGIN(zd);
   n = poly->num_vertices;
   AssertMsg (n <= MAX_VERT, "draw_surface: too many vertices.");

   hw.tex = portal_get_texture(render->texture_id);
   hw.lm = NULL;
   PS2_ZONE_LAP(zd, "dr:gettex");   // TEMP
   PS2_ZONE_COUNT("dr:nverts", n);   // TEMP

   if (bRenderNewSky && (!hw.tex || is_new_sky_surface(render->texture_id)))
   {
      END_PROF;
      return;
   }

   star_sky = !bRenderNewSky &&
      portal_is_star_sky_texture(render->texture_id);
   if (star_sky && render->texture_id == 0)
      hw.tex = portal_get_texture(portal_sky_id);

   motion = poly->motion_index && portal_cell_motion[poly->motion_index].in_motion;
   post_clip_uv = (hw.tex == NULL)||portal_clip_num||motion;
#ifdef DARK_PLATFORM_PS2
   // ~1/3 of the polygons that reach this point are rejected by the view
   // cone or the portal clip, after their UVs were computed.  Test first:
   // the cell's points already carry their view-cone clip codes, and a
   // polygon with all points in front has valid screen coordinates for
   // the portal test.  The tests are the same ones as below, so the
   // result is unchanged.  !earlyrej 0 = old order.
   early_accept = portal_ok = FALSE;
   if (g_ps2EarlyReject && !post_clip_uv) {
      for (i=0; i < n; ++i)
         vlist[i] = &cur_ph[r_vertex_list[voff + i]];
      if (r3_get_clipmode() == R3_NO_CLIP || !r3_code_polygon_fast(n, vlist))
         early_accept = TRUE;
      else if (r3_ccodes_and) {
         PS2_ZONE_LAP(zd, "dr:earlyr3");   // TEMP
         END_PROF;
         return;
      } else if (g_ps2GuardBand && g_ps2WorldDefer && g_ps2WorldVu && n <= 36 &&
                 !(r3_ccodes_or & R3C_BEHIND) && lt && !(poly->flags & RENDER_DOESNT_LIGHT) &&
                 r3_get_space() == R3_PROJECT_SPACE && ps2_in_guard(n, vlist)) {
         // Off the screen edge but in front of the camera and within the
         // GS coordinate range: the GS scissor clips it, the CPU need not.
         // Only for polygons that will be deferred (lightmapped); the
         // others take r3's clipper as before.
         early_accept = guard = TRUE;
         PS2_ZONE_COUNT("dr:guard", 1);   // TEMP
      }
      if (early_accept && portal_clip_poly) {
         if (portclip_clip_polygon(n, vlist, NULL, clip) == 0) {
            PS2_ZONE_LAP(zd, "dr:earlyport");   // TEMP
            END_PROF;
            return;
         }
         portal_ok = TRUE;
      }
   }
#endif
   if (!post_clip_uv)
   {
      mxs_real uv;
      mxs_vector *p_uvec, *p_vvec, *anchor;
      mxs_real u_scale, v_scale;
      mxs_real u_base, v_base;
      mxs_real u2, v2;

      u_scale = two_to_n(6 - hw.tex->wlog);
      v_scale = two_to_n(6 - hw.tex->hlog);
      u_scale /= portal_worldrep_texture_scale;
      v_scale /= portal_worldrep_texture_scale;

      PS2_ZONE_LAP(zd, "dr:uvpre");   // TEMP
      p_uvec = &render->tex_u;
      p_vvec = &render->tex_v;
      anchor = &(cur_pool[r_vertex_list[voff + render->texture_anchor]]);
      uv = mx_dot_vec(p_uvec, p_vvec);

      u_base = portal_texture_base_u(render) * u_scale; // u translation
      v_base = portal_texture_base_v(render) * v_scale; // v translation

      u2 = mx_mag2_vec(p_uvec);
      v2 = mx_mag2_vec(p_vvec);

#ifdef DARK_PLATFORM_PS2
      if (g_ps2WorldVu && early_accept && lt && !star_sky &&
          r3_get_space() == R3_PROJECT_SPACE) {
         // u = u_base + dx.Ue, v = v_base + dx.Ve (dx = world - anchor),
         // the loops' arithmetic below with the vectors combined.
         float ue[3], ve[3];
         if (uv == 0.0f) {
            const float su = u_scale/u2, sv = v_scale/v2;
            ue[0] = p_uvec->x*su; ue[1] = p_uvec->y*su; ue[2] = p_uvec->z*su;
            ve[0] = p_vvec->x*sv; ve[1] = p_vvec->y*sv; ve[2] = p_vvec->z*sv;
         } else {
            const float denom = 1.0f/(u2*v2 - (uv*uv));
            const float k_u2 = u2 * v_scale * denom, k_v2 = v2 * u_scale * denom;
            const float uvu = u_scale * denom * uv, uvv = v_scale * denom * uv;
            ue[0] = k_v2*p_uvec->x - uvu*p_vvec->x;
            ue[1] = k_v2*p_uvec->y - uvu*p_vvec->y;
            ue[2] = k_v2*p_uvec->z - uvu*p_vvec->z;
            ve[0] = k_u2*p_vvec->x - uvv*p_uvec->x;
            ve[1] = k_u2*p_vvec->y - uvv*p_uvec->y;
            ve[2] = k_u2*p_vvec->z - uvv*p_uvec->z;
         }
         fc[0] = anchor->x; fc[1] = anchor->y; fc[2] = anchor->z; fc[3] = 0.0f;
         fc[4] = ue[0]; fc[5] = ve[0]; fc[6] = ue[1]; fc[7] = ve[1];
         fc[8] = ue[2]; fc[9] = ve[2]; fc[10] = u_base; fc[11] = v_base;
         for (i=0; i < n; ++i)
            wpts[i] = &cur_pool[r_vertex_list[voff + i]].x;
         vu_uv = TRUE;   // vlist was filled by the early test
      } else
      if (g_ps2UvInline) {
         // Same arithmetic as below, inline: the matrix library's vector
         // functions use unaligned-safe loads (MX_PS2_UNALIGNED), and the
         // world and screen point of the next vertex are prefetched.
         const uchar *vl = &r_vertex_list[voff];
         const float ax = anchor->x, ay = anchor->y, az = anchor->z;
         float a0, a1, a2, b0, b1, b2, c0, c1, c2, d0, d1, d2;
         if (uv == 0.0f) {
            const float su = u_scale/u2, sv = v_scale/v2;
            a0 = p_uvec->x*su; a1 = p_uvec->y*su; a2 = p_uvec->z*su;
            b0 = p_vvec->x*sv; b1 = p_vvec->y*sv; b2 = p_vvec->z*sv;
            c0 = c1 = c2 = d0 = d1 = d2 = 0.0f;
         } else {
            const float denom = 1.0f/(u2*v2 - (uv*uv));
            const float k_u2 = u2 * v_scale * denom, k_v2 = v2 * u_scale * denom;
            const float uvu = u_scale * denom * uv, uvv = v_scale * denom * uv;
            const float ux = p_uvec->x, uy = p_uvec->y, uz = p_uvec->z;
            const float vx = p_vvec->x, vy = p_vvec->y, vz = p_vvec->z;
            // u = u_base + k_v2*du - uvu*dv ; v = v_base + k_u2*dv - uvv*du
            a0 = ux; a1 = uy; a2 = uz; b0 = vx; b1 = vy; b2 = vz;
            c0 = k_v2; c1 = uvu; c2 = k_u2; d0 = uvv; d1 = 0.0f; d2 = 0.0f;
         }
         __builtin_prefetch(&cur_pool[vl[0]]);
         __builtin_prefetch(&cur_ph[vl[0]], 1);
         for (i=0; i < n; ++i) {
            const int idx = vl[i];
            const mxs_vector *w = &cur_pool[idx];
            r3s_phandle p = &cur_ph[idx];
            float dx, dy, dz, du, dv;
            if (i + 1 < n) {
               __builtin_prefetch(&cur_pool[vl[i + 1]]);
               __builtin_prefetch(&cur_ph[vl[i + 1]], 1);
            }
            dx = w->x - ax; dy = w->y - ay; dz = w->z - az;
            du = dx*a0 + dy*a1 + dz*a2;
            dv = dx*b0 + dy*b1 + dz*b2;
            vlist[i] = p;
            if (uv == 0.0f) {
               p->grp.u = du + u_base;
               p->grp.v = dv + v_base;
            } else {
               p->grp.u = u_base + c0 * du - c1 * dv;
               p->grp.v = v_base + c2 * dv - d0 * du;
            }
         }
      } else
#endif
      if (uv == 0.0) {
         mxs_vector uvec, vvec;

         mx_scale_vec(&uvec, p_uvec, u_scale/u2);
         mx_scale_vec(&vvec, p_vvec, v_scale/v2);
         for (i=0; i < n; ++i) {
            mxs_vector *wvec = &cur_pool[r_vertex_list[voff + i]];
            mxs_vector delta;
            r3s_phandle p = &cur_ph[r_vertex_list[voff + i]];

            mx_sub_vec(&delta, wvec, anchor);
            vlist[i] = p;
            p->grp.u = mx_dot_vec(&delta, &uvec) + u_base;
            p->grp.v = mx_dot_vec(&delta, &vvec) + v_base;
         }
      } else {
         mxs_real uvu, uvv, denom;

         denom = 1.0f/(u2*v2 - (uv*uv));

         u2 *= v_scale * denom;
         v2 *= u_scale * denom;
         uvu = u_scale * denom * uv;
         uvv = v_scale * denom * uv;
         for (i=0; i<n; ++i) {
            mxs_vector *wvec = &cur_pool[r_vertex_list[voff + i]];
            mxs_vector delta;
            mxs_real du, dv;
            r3s_phandle p = &cur_ph[r_vertex_list[voff + i]];

            mx_sub_vec(&delta, wvec, anchor);
            du = mx_dot_vec(&delta, p_uvec);
            dv = mx_dot_vec(&delta, p_vvec);
            vlist[i] = p;
            p->grp.u = u_base + v2 * du - uvu * dv;
            p->grp.v = v_base + u2 * dv - uvv * du;
         }
      }


      // clip against the view cone
      r3_set_clip_flags(R3_CLIP_UV);
   } else {
      for (i=0; i < n; ++i) {
         vlist[i] = &cur_ph[r_vertex_list[voff + i]];
      }
      r3_set_clip_flags(0); // why isn't there an R3_CLIP_NONE?
   }

   PS2_ZONE_LAP(zd, "dr:uv");
#ifdef DARK_PLATFORM_PS2
   if (early_accept)
      final = vlist;   // all points inside: r3_clip_polygon returns vlist
   else
#endif
   n = r3_clip_polygon(n, vlist, &final);
   PS2_ZONE_LAP(zd, "dr:r3clip");   // TEMP
   if (final != vlist) PS2_ZONE_COUNT("dr:r3clipped", 1);   // TEMP

   if (n <= 2) { END_PROF; return; }
   STAT(++stat_num_poly_considered;)

   // check for trivial reject against the portal
   if (portal_clip_poly && !portal_ok &&
       (portclip_clip_polygon(n, final, NULL, clip) == 0))
      { END_PROF; return; }

   PS2_ZONE_LAP(zd, "dr:clip");
   if (!hw.tex) {
#ifdef DARK_PLATFORM_PS2
      ps2_world_flush();
#endif
      draw_background_hack(n, final);
      END_PROF;
      return;  // an invisible portal, or background hack
   }

   if (portal_clip_num) { // only true if it's the sky
      n = portbg_clip_sky(n, final, &final);
   } else {
      desired_mip = compute_mip(render, &cur_cell->plane_list[poly->planeid]);
      hw.mip_level = 0;
      while (desired_mip > 0) {
         if (hw.tex[1].w == 0)
             break; // not enough mip levels
         ++hw.mip_level;
         --desired_mip;
         ++hw.tex;
      }
   }

#ifdef STATS_ON
   ++stat_num_poly_drawn;
   if (stat_num_poly_drawn > max_draw_polys) return;
#endif

#ifndef SHIP
   if (poly_outline_by_flags(poly, vlist, hw.mip_level)) {
      END_PROF;
      return;
   }
#endif // ~SHIP

#ifdef DBG_ON
   if (hw.tex->w & (hw.tex->w - 1))
      Error(1, "Texture non-power-of-two in w!\n");
   if (hw.tex->h & (hw.tex->h - 1))
      Error(1, "Texture non-power-of-two in h!\n");
#endif

   flat_level = flat_level_for(poly, render, lt);
   if ((lt == NULL)||(poly->flags & RENDER_DOESNT_LIGHT)||(flat_level >= 0)) {
      hw.lm = NULL;
   } else {
      PS2_ZONE_LAP(zd, "dr:mip");   // TEMP
      porthw_get_cached_lightmap(&hw, render, lt);
      if (hw.lm) ++portal_flatlm_stats.frame_lightmap_draws;
   }

   PS2_ZONE_LAP(zd, "dr:mip+lm");
   if (star_sky)
   {
      hw.lm = NULL;
      switch (ptsky_type) {
      case PTSKY_SPAN:
#ifdef DARK_PLATFORM_PS2
         ps2_world_flush();
#endif
         portal_sky_spans += ptsky_calc_spans(n, final);
         break;
      case PTSKY_ZBUFFER:
         zsky = TRUE;
         break;
      case PTSKY_NONE:
         goto poly_done_multi;
      }
   }
   else if (portal_sky_spans > 0)
   {
      ptsky_render_stars();
      portal_sky_spans = 0;
   }

   PS2_ZONE_BEGIN(zpc2);   // TEMP
   if (post_clip_uv) {
      mxs_vector u_vec, v_vec, pt;
      PS2_ZONE_COUNT(motion ? "dr:pcmotion" : "dr:pcclip", 1);
      if (motion) {
         portal_position_portal_texture(&u_vec, &v_vec, &pt,
               &(cur_pool[r_vertex_list[voff + render->texture_anchor]]),
               render, &cur_cell->plane_list[poly->planeid],
               &portal_cell_motion[poly->motion_index]);

         g2pt_calc_uvw_deltas(&pt, &u_vec, &v_vec);
      } else {
         mxs_real usc, vsc;
         usc = (mxs_real)portal_texture_base_u(render); // u translation
         vsc = (mxs_real)portal_texture_base_v(render); // v translation

         get_cached_vector(&u_vec, &render->tex_u);
         get_cached_vector(&v_vec, &render->tex_v);
         mx_scale_add_vec(&pt, &(vlist[render->texture_anchor]->p), &u_vec, -usc);
         mx_scale_add_vec(&pt, &pt, &v_vec, -vsc);

         // This gives us our 3x3 texture perspective correction matrix.
         g2pt_calc_uvw_deltas(&pt, &u_vec, &v_vec);
      }

      if (portal_clip_num) {
         // for sky, remap coordinates from 0..tex->w to 0.5..tex->w-0.5

         info.scale_u = (hw.tex->w-1) * two_to_n(-hw.tex->wlog);
         info.scale_v = (hw.tex->h-1) * two_to_n(-hw.tex->hlog);
         info.u0 = two_to_n(-hw.tex->wlog - 1);
         info.v0 = two_to_n(-hw.tex->hlog - 1);
      } else {
         int mip_log = 6 - hw.mip_level;
         info.scale_u = two_to_n(mip_log - hw.tex->wlog);
         info.scale_v = two_to_n(mip_log - hw.tex->hlog);
         info.u0 = info.v0 = 0.0;
      }
      info.scale_u /= portal_worldrep_texture_scale;
      info.scale_v /= portal_worldrep_texture_scale;
      ptlgd3d_calc_uv(n, final, &info);
   }
   PS2_ZONE_END(zpc2, "dr:postclipuv");

   if (hw.lm != NULL) {
      int pix_per_lm = 4 - hw.mip_level;
      int log_scale_u = hw.tex->wlog - pix_per_lm;
      int log_scale_v = hw.tex->hlog - pix_per_lm;
// This is necessary because wlog is actually log2(row), _not_ log2(w)
// Shoot me now; it's my own fault. -kevin
#ifdef RGB_LIGHTING
      info.scale_u = two_to_n(log_scale_u - (hw.lm->wlog - 2));
#else
      info.scale_u = two_to_n(log_scale_u - hw.lm->wlog);
#endif
      info.scale_v = two_to_n(log_scale_v - hw.lm->hlog);
      // The multitexture path derives the second-stage UVs from the corrected
      // base-texture UVs.  Restore WREXT's serialized coordinate scale while
      // keeping the atlas offset in lightmap space.
      info.scale_u *= portal_worldrep_texture_scale;
      info.scale_v *= portal_worldrep_texture_scale;
      info.u0 = (hw.lm_u0 - lt->base_u) * two_to_n(-log_scale_u)
              / portal_worldrep_texture_scale;
      info.v0 = (hw.lm_v0 - lt->base_v) * two_to_n(-log_scale_v)
              / portal_worldrep_texture_scale;
#ifdef DARK_PLATFORM_PS2
      if (vu_uv) {
         // lightmap u = (u + u0) * scale_u, as ptlgd3d_recalc_uv
         fc[12] = info.scale_u; fc[13] = info.scale_v;
         fc[14] = info.u0 * info.scale_u; fc[15] = info.v0 * info.scale_v;
         if (ps2_world_defer(n, final, wpts, fc, hw.tex, hw.lm)) {
            PS2_ZONE_LAP(zd, "dr:defer");   // TEMP
            goto poly_done_multi;
         }
         lgd3d_set_texture_wrapping(1, FALSE);
         lgd3d_set_texture_wrapping(0, TRUE);
         lgd3d_set_texture_level(1);
         lgd3d_set_texture(hw.lm);
         lgd3d_set_texture_level(0);
         lgd3d_set_texture(hw.tex);
         PS2_ZONE_LAP(zd, "dr:wstate");   // TEMP
         if (lgd3d_ps2_world_fan(n, final, wpts, fc)) {
            r3d_do_setup = TRUE;
            PS2_ZONE_LAP(zd, "dr:worldvu");   // TEMP
            goto poly_done_multi;
         }
         ps2_fill_uv(n, final, wpts, fc);
         vu_uv = FALSE;
         if (guard) {   // could not defer: clip as before
            r3_set_clip_flags(R3_CLIP_UV);
            n = r3_clip_polygon(n, final, &final);
            if (n <= 2) goto poly_done_multi;
         }
      }
#endif
      {
         // On the stack for ordinary polygons (two temp_mallocs per world
         // polygon otherwise).
         LGD3D_tex_coord uv2_stack[64], *puv2_stack[64];
         const int uv2_heap = n > 64;
         LGD3D_tex_coord *uv2 = uv2_heap ? temp_malloc(n*sizeof(*uv2)) : uv2_stack;
         LGD3D_tex_coord **puv2 = uv2_heap ? temp_malloc(n*sizeof(*puv2)) : puv2_stack;
         int i;

         for (i=0; i<n; i++) {
            uv2[i].u = final[i]->grp.u;
            uv2[i].v = final[i]->grp.v;
            puv2[i] = &uv2[i];
         }
         ptlgd3d_recalc_uv(n, uv2, &info);
         PS2_ZONE_LAP(zd, "dr:lmuv");

         // Portal base textures repeat across world-space texture vectors;
         // the lightmap sampler addresses an atlas and must clamp. Reassert
         // both modes because other draws can change sampler state.
         lgd3d_set_texture_wrapping(1, FALSE);
         lgd3d_set_texture_wrapping(0, TRUE);
         lgd3d_set_texture_level(1);
         lgd3d_set_texture(hw.lm);
         lgd3d_set_texture_level(0);
         lgd3d_set_texture(hw.tex);
         PS2_ZONE_LAP(zd, "dr:setstate");   // TEMP
         lgd3d_TrifanMTD(n, final, puv2);
         PS2_ZONE_LAP(zd, "dr:trifanMTD");
         if (uv2_heap) {
            temp_free(puv2);
            temp_free(uv2);
         }
         r3d_do_setup = TRUE;
      }
   } else {
#ifdef DARK_PLATFORM_PS2
      if (vu_uv) {
         ps2_fill_uv(n, final, wpts, fc);
         vu_uv = FALSE;
      }
      if (guard) {   // not lightmapped after all (flat lit): clip as before
         n = r3_clip_polygon(n, final, &final);
         if (n <= 2) goto poly_done_multi;
      }
#endif
      if (poly->flags & PORTAL_SPLITS_OBJECT)
      {
         if (g_zbuffer)
            queue_water_poly(hw.tex, n, final);
         else
            render_water_poly(hw.tex, n, final);
      } else {
         lgd3d_set_texture_wrapping(0, TRUE);
         r3_set_texture(hw.tex);
         if (zsky) {
            int i;
            // render it real far away, so stars will render in front
#ifdef DARK_PLATFORM_PS2
            ps2_world_flush();
#endif

            float *zw_save;
            zw_save = (float *)temp_malloc(2*n*sizeof(float));
            for (i=0; i<n; i++) {
               zw_save[i] = final[i]->p.z;
               zw_save[i+n] = final[i]->grp.w;
               final[i]->p.z = portal_z_max;
               final[i]->grp.w = portal_w_min;
            }
            r3_draw_poly(n, final);
            for (i=0; i<n; i++) {
               final[i]->p.z =   zw_save[i];
               final[i]->grp.w = zw_save[i+n];
            }
            temp_free(zw_save);
         }
         else if (flat_level >= 0 && !star_sky)
            draw_flat_lit(hw.tex, n, final, flat_level);
         else
            r3_draw_poly(n, final);
      }
   }
poly_done_multi:
#ifndef SHIP
   if (draw_wireframe_around_tmap) {
      draw_polygon_wireframe(final, n, COLOR_WHITE+2);
      draw_polygon_vertices(final, n, COLOR_WHITE);
   }
#endif // ~SHIP

   END_PROF;
   return;
}


void draw_surface_texture_only(PortalPolygonCore *poly, PortalPolygonRenderInfo *render, int voff, void *clip)
{
   int i,n;
   int desired_mip;
   hw_render_info hw;
   r3s_phandle vlist[MAX_VERT], *final;
   scale_info info;
   bool motion, post_clip_uv, zsky = FALSE;
   bool star_sky;

   n = poly->num_vertices;
   AssertMsg (n <= MAX_VERT, "draw_surface: too many vertices.");

   hw.tex = portal_get_texture(render->texture_id);
   hw.lm = NULL;

   if (bRenderNewSky && (!hw.tex || is_new_sky_surface(render->texture_id)))
   {
      END_PROF;
      return;
   }

   star_sky = !bRenderNewSky &&
      portal_is_star_sky_texture(render->texture_id);
   if (star_sky && render->texture_id == 0)
      hw.tex = portal_get_texture(portal_sky_id);

   motion = poly->motion_index && portal_cell_motion[poly->motion_index].in_motion;
   post_clip_uv = (hw.tex == NULL)||portal_clip_num||motion;
   if (!post_clip_uv)
   {
      mxs_real uv;
      mxs_vector *p_uvec, *p_vvec, *anchor;
      mxs_real u_scale, v_scale;
      mxs_real u_base, v_base;
      mxs_real u2, v2;

      u_scale = two_to_n(6 - hw.tex->wlog);
      v_scale = two_to_n(6 - hw.tex->hlog);
      u_scale /= portal_worldrep_texture_scale;
      v_scale /= portal_worldrep_texture_scale;

      p_uvec = &render->tex_u;
      p_vvec = &render->tex_v;
      anchor = &(cur_pool[r_vertex_list[voff + render->texture_anchor]]);
      uv = mx_dot_vec(p_uvec, p_vvec);

      u_base = portal_texture_base_u(render) * u_scale; // u translation
      v_base = portal_texture_base_v(render) * v_scale; // v translation

      u2 = mx_mag2_vec(p_uvec);
      v2 = mx_mag2_vec(p_vvec);

      if (uv == 0.0) {
         mxs_vector uvec, vvec;

         mx_scale_vec(&uvec, p_uvec, u_scale/u2);
         mx_scale_vec(&vvec, p_vvec, v_scale/v2);
         for (i=0; i < n; ++i) {
            mxs_vector *wvec = &cur_pool[r_vertex_list[voff + i]];
            mxs_vector delta;
            r3s_phandle p = &cur_ph[r_vertex_list[voff + i]];

            mx_sub_vec(&delta, wvec, anchor);
            vlist[i] = p;
            p->grp.u = mx_dot_vec(&delta, &uvec) + u_base;
            p->grp.v = mx_dot_vec(&delta, &vvec) + v_base;
         }
      } else {
         mxs_real uvu, uvv, denom;

         denom = 1.0f/(u2*v2 - (uv*uv));

         u2 *= v_scale * denom;
         v2 *= u_scale * denom;
         uvu = u_scale * denom * uv;
         uvv = v_scale * denom * uv;
         for (i=0; i<n; ++i) {
            mxs_vector *wvec = &cur_pool[r_vertex_list[voff + i]];
            mxs_vector delta;
            mxs_real du, dv;
            r3s_phandle p = &cur_ph[r_vertex_list[voff + i]];

            mx_sub_vec(&delta, wvec, anchor);
            du = mx_dot_vec(&delta, p_uvec);
            dv = mx_dot_vec(&delta, p_vvec);
            vlist[i] = p;
            p->grp.u = u_base + v2 * du - uvu * dv;
            p->grp.v = v_base + u2 * dv - uvv * du;
         }
      }
      r3_set_clip_flags(R3_CLIP_UV);
   } else {
      for (i=0; i < n; ++i) {
         vlist[i] = &cur_ph[r_vertex_list[voff + i]];
      }
      r3_set_clip_flags(0); // why isn't there an R3_CLIP_NONE?
   }

   // clip against the view cone
   n = r3_clip_polygon(n, vlist, &final);

   if (n <= 2) { END_PROF; return; }
   STAT(++stat_num_poly_considered;)

   // check for trivial reject against the portal
   if (portal_clip_poly &&
       (portclip_clip_polygon(n, final, NULL, clip) == 0))
      { END_PROF; return; }

   if (!hw.tex) {
      draw_background_hack(n, final);
      END_PROF;
      return;  // an invisible portal, or background hack
   }

   if (portal_clip_num) { // only true if it's the sky
      n = portbg_clip_sky(n, final, &final);
   } else {
      desired_mip = compute_mip(render, &cur_cell->plane_list[poly->planeid]);
      hw.mip_level = 0;
      while (desired_mip > 0) {
         if (hw.tex[1].w == 0)
             break; // not enough mip levels
         ++hw.mip_level;
         --desired_mip;
         ++hw.tex;
      }
   }

#ifdef STATS_ON
   ++stat_num_poly_drawn;
   if (stat_num_poly_drawn > max_draw_polys) return;
#endif

#ifndef SHIP
   if (poly_outline_by_flags(poly, vlist, hw.mip_level)) {
      END_PROF;
      return;
   }
#endif // ~SHIP

#ifdef DBG_ON
   if (hw.tex->w & (hw.tex->w - 1))
      Error(1, "Texture non-power-of-two in w!\n");
   if (hw.tex->h & (hw.tex->h - 1))
      Error(1, "Texture non-power-of-two in h!\n");
#endif

   if (star_sky)
   {
      switch (ptsky_type) {
      case PTSKY_SPAN:
         portal_sky_spans += ptsky_calc_spans(n, final);
         break;
      case PTSKY_ZBUFFER:
         zsky = TRUE;
         break;
      case PTSKY_NONE:
         goto poly_done_texture;
      }
   }
   else if (portal_sky_spans > 0)
   {
      ptsky_render_stars();
      portal_sky_spans = 0;
   }

   PS2_ZONE_BEGIN(zpc3);   // TEMP
   if (post_clip_uv) {
      mxs_vector u_vec, v_vec, pt;
      PS2_ZONE_COUNT(motion ? "dr:pcmotion" : "dr:pcclip", 1);
      if (motion) {
         portal_position_portal_texture(&u_vec, &v_vec, &pt,
               &(cur_pool[r_vertex_list[voff + render->texture_anchor]]),
               render, &cur_cell->plane_list[poly->planeid],
               &portal_cell_motion[poly->motion_index]);

         g2pt_calc_uvw_deltas(&pt, &u_vec, &v_vec);
      } else {
         mxs_real usc, vsc;
         usc = (mxs_real)portal_texture_base_u(render); // u translation
         vsc = (mxs_real)portal_texture_base_v(render); // v translation

         get_cached_vector(&u_vec, &render->tex_u);
         get_cached_vector(&v_vec, &render->tex_v);
         mx_scale_add_vec(&pt, &(vlist[render->texture_anchor]->p), &u_vec, -usc);
         mx_scale_add_vec(&pt, &pt, &v_vec, -vsc);

         // This gives us our 3x3 texture perspective correction matrix.
         g2pt_calc_uvw_deltas(&pt, &u_vec, &v_vec);
      }

      if (portal_clip_num) {
         // for sky, remap coordinates from 0..tex->w to 0.5..tex->w-0.5

         info.scale_u = (hw.tex->w-1) * two_to_n(-hw.tex->wlog);
         info.scale_v = (hw.tex->h-1) * two_to_n(-hw.tex->hlog);
         info.u0 = two_to_n(-hw.tex->wlog - 1);
         info.v0 = two_to_n(-hw.tex->hlog - 1);
      } else {
         int mip_log = 6 - hw.mip_level;
         info.scale_u = two_to_n(mip_log - hw.tex->wlog);
         info.scale_v = two_to_n(mip_log - hw.tex->hlog);
         info.u0 = info.v0 = 0.0;
      }
      info.scale_u /= portal_worldrep_texture_scale;
      info.scale_v /= portal_worldrep_texture_scale;
      ptlgd3d_calc_uv(n, final, &info);
   }
   PS2_ZONE_END(zpc3, "dr:postclipuv");

   // Are we a translucent medium border (e.g., water)?
   if (poly->flags & PORTAL_SPLITS_OBJECT)
   {
      if (g_zbuffer)
         queue_water_poly(hw.tex, n, final);
      else
         render_water_poly(hw.tex, n, final);
      goto poly_done_texture;
   }

   // World texture coordinates can span multiple tiles in this fallback path.
   lgd3d_set_texture_wrapping(0, TRUE);
   r3_set_texture(hw.tex);

   if (zsky) {
      int i;
      // render it real far away, so stars will render in front

      float *zw_save;
      zw_save = (float *)temp_malloc(2*n*sizeof(float));
      for (i=0; i<n; i++) {
         zw_save[i] = final[i]->p.z;
         zw_save[i+n] = final[i]->grp.w;
         final[i]->p.z = portal_z_max;
         final[i]->grp.w = portal_w_min;
      }
      r3_draw_poly(n, final);
      for (i=0; i<n; i++) {
         final[i]->p.z =   zw_save[i];
         final[i]->grp.w = zw_save[i+n];
      }
      temp_free(zw_save);
   }
   else
      r3_draw_poly(n, final);

poly_done_texture:
#ifndef SHIP
   if (draw_wireframe_around_tmap) {
      draw_polygon_wireframe(final, n, COLOR_WHITE+2);
      draw_polygon_vertices(final, n, COLOR_WHITE);
   }
#endif // ~SHIP

   END_PROF;
   return;
}



void draw_surface_lightmap_only(PortalPolygonCore *poly, PortalPolygonRenderInfo *render,
                        PortalLightMap *lt, int voff, void *clip)
{
   int i,n;
   hw_render_info hw;
   r3s_phandle vlist[MAX_VERT], *final;

   // water or sky poly?
   if ((poly->flags & PORTAL_SPLITS_OBJECT)||
       portal_is_star_sky_texture(render->texture_id) ||
       (bRenderNewSky && is_new_sky_surface(render->texture_id)))
      {END_PROF; return;}

   // sky hack?
   if (portal_get_texture(render->texture_id) == NULL)
      {END_PROF; return;}

   porthw_get_cached_lightmap(&hw, render, lt);
   n = poly->num_vertices;
   AssertMsg (n <= MAX_VERT, "draw_surface: too many vertices.");

   {
      mxs_real uv;
      mxs_vector *p_uvec, *p_vvec, *anchor;
      mxs_real u_scale, v_scale;
      mxs_real u_base, v_base;
      mxs_real u2, v2;

      p_uvec = &render->tex_u;
      p_vvec = &render->tex_v;
      anchor = &(cur_pool[r_vertex_list[voff + render->texture_anchor]]);
      uv = mx_dot_vec(p_uvec, p_vvec);

// This is necessary because wlog is actually log2(row), _not_ log2(w)
// Shoot me now; it's my own fault. -kevin
#ifdef RGB_LIGHTING
      u_scale = two_to_n(2-(hw.lm->wlog-2));
#else
      u_scale = two_to_n(2-hw.lm->wlog);
#endif

      v_scale = two_to_n(2-hw.lm->hlog);

      u_base = u_scale * (portal_texture_base_u(render) + (hw.lm_u0 - lt->base_u)/4.0f); // u translation
      v_base = v_scale * (portal_texture_base_v(render) + (hw.lm_v0 - lt->base_v)/4.0f); // v translation

      u2 = mx_mag2_vec(p_uvec);
      v2 = mx_mag2_vec(p_vvec);

      if (uv == 0.0) {
         mxs_vector uvec, vvec;

         mx_scale_vec(&uvec, p_uvec, u_scale/u2);
         mx_scale_vec(&vvec, p_vvec, v_scale/v2);
         for (i=0; i < n; ++i) {
            mxs_vector *wvec = &cur_pool[r_vertex_list[voff + i]];
            mxs_vector delta;
            r3s_phandle p = &cur_ph[r_vertex_list[voff + i]];

            mx_sub_vec(&delta, wvec, anchor);
            vlist[i] = p;
            p->grp.u = mx_dot_vec(&delta, &uvec) + u_base;
            p->grp.v = mx_dot_vec(&delta, &vvec) + v_base;
         }
      } else {
         mxs_real uvu, uvv, denom;

         denom = 1.0f/(u2*v2 - (uv*uv));

         u2 *= v_scale * denom;
         v2 *= u_scale * denom;
         uvu = u_scale * denom * uv;
         uvv = v_scale * denom * uv;
         for (i=0; i<n; ++i) {
            mxs_vector *wvec = &cur_pool[r_vertex_list[voff + i]];
            mxs_vector delta;
            mxs_real du, dv;
            r3s_phandle p = &cur_ph[r_vertex_list[voff + i]];

            mx_sub_vec(&delta, wvec, anchor);
            du = mx_dot_vec(&delta, p_uvec);
            dv = mx_dot_vec(&delta, p_vvec);
            vlist[i] = p;
            p->grp.u = u_base + v2 * du - uvu * dv;
            p->grp.v = v_base + u2 * dv - uvv * du;
         }
      }
      r3_set_clip_flags(R3_CLIP_UV);
   }

   // clip against the view cone
   n = r3_clip_polygon(n, vlist, &final);

   if (n <= 2)
      { END_PROF; return; }

   // check for trivial reject against the portal
   if (portal_clip_poly &&
       (portclip_clip_polygon(n, final, NULL, clip) == 0))
      { END_PROF; return; }

#ifndef SHIP
   if (show_lightmap) {
      lgd3d_set_texture_wrapping(0, FALSE);
      r3_set_texture(hw.lm);
      r3_draw_poly(n, final);
   } else
#endif
   {
      lgd3d_set_texture_wrapping(0, FALSE);
      r3_set_texture(hw.lm);
      r3_draw_poly(n, final);
   }

   END_PROF;
   return;
}


void do_poly_linear(r3s_texture tex, int n, r3s_phandle *vpl, fix u_offset, fix v_offset)
{
   scale_info info;

   info.scale_u = 1.0 / tex->w;
   info.scale_v = 1.0 / tex->h;

   info.u0 = u_offset * info.scale_u / 65536.0;
   info.v0 = v_offset * info.scale_v / 65536.0;

   ptlgd3d_calc_uv(n, vpl, &info);
   g2_lin_umap_setup(tex);
   {
      static g2s_point *ppl[20];
      int i;

      for (i=0; i<n; i++)
         ppl[i] = (g2s_point *)&(vpl[i]->grp);

      g2_draw_poly_func(n, ppl);
   }
}

