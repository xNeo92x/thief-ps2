/*
@Copyright Looking Glass Studios, Inc.
1996,1997,1998,1999,2000 Unpublished Work.
*/

// $Header: r:/t2repos/thief2/src/render/mlight.c,v 1.18 2000/02/19 12:35:29 toml Exp $

#include <stdlib.h>
#include <stdio.h>
#include <ps2zone.h>
#include <md.h>
#include <mlight.h>
#include <matrix.h>
#include <mprintf.h>
#include <r3d.h>
#include <mm.h>
#include <lg.h>
// Need to delve in to get secret material info
#include <md_.h>
#include <memall.h>
#include <dbmem.h>   // must be last header! 
// TODO:
//   Make near lights interpolate from far to near so it doesn't pop
//
//   

#define MAG(r,g,b) (0.25f*(r) + 0.5f*(g) + 0.25f*(b))
#define MAG_VEC(a) MAG((a).x, (a).y, (a).z)

// show debugging info
// #define MULTI_DEBUG

// maximum actual runtime lights we could compute per point
#define MAX_LIGHTS 32
int mld_multi_max_lights = 8;  // this should be <= MAX_LIGHTS

// use at most 4 near light computations
int mld_multi_max_near = 4;

// maximum number of lights we will process and sort
// it's odd to make it no bigger than MAX_LIGHTS, but mainly
// it should be much bigger than mld_multi_max_lights
#define MAX_LIGHTS_CONSIDERED 32

// Always add in 0.1 of ambient, this should always be overriden by the app
float mld_multi_ambient = 0.1f;
#ifdef RGB_LIGHTING
rgb_vector mld_multi_rgb_ambient = { 0.0,0.0,0.0 };
#endif

// if the light is within 3 radii of the object, use a near light
float mld_multi_near_ratio = 3.0;

// explicitly compute the following percentage of the light, and
// turn surplus into ambient
float mld_multi_light_minimum = 0.95f;

// if a light is turned into ambient, use 50% of the max (i.e.
// as if the dot product of the normal and light was 0.5)
float mld_multi_far_ambient_fraction = 0.5;

// value to which to clamp each light value
float mld_multi_bright_max = 1.0;

// print out info about lighting
bool mld_multi_debug = FALSE;

// set this to a highlight value if you want this object brighter
float mld_multi_hilight = 0.0;

static float multi_ambient;
#ifdef RGB_LIGHTING
static rgb_vector multi_rgb_ambient;
#endif
static mls_multi_light light_data[MAX_LIGHTS];
static mls_multi_light world_light_data[MAX_LIGHTS];
static int num_near_light, num_far_light;
static BOOL light_invalid = TRUE;

#ifdef DARK_PLATFORM_PS2
static const mxs_trans *ml_ps2_o2w;
#endif
BOOL mld_multi_ambient_only = FALSE;
BOOL mld_multi_unlit=FALSE;

bool mld_multi_rgb=FALSE;

void ml_multi_compute_lights_in_object_space(void)
{
   int i,j;

#ifdef DARK_PLATFORM_PS2
   // mm's PS2 mesh path (mm_ps2_multi_light): the segment's object-to-world
   // transform, as r3 would have it pushed
   if (ml_ps2_o2w) {
      for (i=0; i < num_near_light; ++i)
         mx_trans_tmul_vec(&light_data[i].loc, (mxs_trans *)ml_ps2_o2w, &world_light_data[i].loc);
      for (j=0; j < num_far_light; ++j, ++i)
         mx_mat_tmul_vec(&light_data[i].loc, (mxs_matrix *)&ml_ps2_o2w->mat,
                         &world_light_data[MAX_LIGHTS-1-j].loc);
      return;
   }
#endif

   for (i=0; i < num_near_light; ++i)
      r3_transform_w2o(&light_data[i].loc, &world_light_data[i].loc);

   for (j=0; j < num_far_light; ++j, ++i)
      r3_rotate_w2o(&light_data[i].loc, &world_light_data[MAX_LIGHTS-1-j].loc);
}

#define A_FLT_ENTRY(array,index,step) (*(float *)(((uchar *)array)+(step)*(index)))
#ifdef DARK_PLATFORM_PS2
// Normals and point indices live in packed model data (odd strides), so read
// them with unaligned-safe accesses on the EE.
typedef ulong __attribute__((aligned(1), may_alias)) ml_ulong_u;
typedef ushort __attribute__((aligned(1), may_alias)) ml_ushort_u;
#define A_ULONG_ENTRY(array,index,step) (*(const ml_ulong_u *)(((uchar *)array)+(step)*(index)))
#define A_USHORT_ENTRY(array,index,step) (*(const ml_ushort_u *)(((uchar *)array)+(step)*(index)))
// Model points can be misaligned as well.
typedef struct { float x, y, z; } __attribute__((packed, aligned(1))) ml_vec_u;
#define ML_PT(pts, i) (((const ml_vec_u *)(pts))[i])
#else
#define A_ULONG_ENTRY(array,index,step) (*(ulong *)(((uchar *)array)+(step)*(index)))
#define A_USHORT_ENTRY(array,index,step) (*(ushort *)(((uchar *)array)+(step)*(index)))
#define ML_PT(pts, i) ((pts)[i])
#endif

#define A_FLT_PTR(array,index,step) ((float *)(((uchar *)array)+(step)*(index)))

#if defined(DARK_PLATFORM_PS2) && defined(RGB_LIGHTING)
int g_ps2MlVertexMajor = 1;   // !mlvert 0: the light-major loops below

// The loops below run per light over all vertices, decoding each packed
// normal and loading each (unaligned) model point again for every light.
// Here the vertex is the outer loop: normal and point are read once, the
// lights' values come from a small aligned copy.  Per vertex the lights are
// added in the same order (near lights, then far lights) with the same
// arithmetic, so the result is identical.
static void ml_light_vertex_major(int num, float *out, ulong *norm, int norm_step,
                                  ushort *pmap, int pmap_step, mxs_vector *pts)
{
   float lx[MAX_LIGHTS], ly[MAX_LIGHTS], lz[MAX_LIGHTS];
   float br[MAX_LIGHTS], bg[MAX_LIGHTS], bb[MAX_LIGHTS], bm[MAX_LIGHTS];
   const int nn = num_near_light, nt = num_near_light + num_far_light;
   const int rgb = mld_multi_rgb;
   int i, j;
   for (i = 0; i < nt; ++i) {
      const mls_multi_light *l = &light_data[i];
      lx[i] = l->loc.x; ly[i] = l->loc.y; lz[i] = l->loc.z;
      br[i] = l->bright.x; bg[i] = l->bright.y; bb[i] = l->bright.z;
      bm[i] = MAG_VEC(l->bright);
   }
   for (j = 0; j < num; ++j) {
      const int n = A_ULONG_ENTRY(norm,j,norm_step);
      const int pt = pmap ? A_USHORT_ENTRY(pmap,j,pmap_step) : j;
      const float nx = X_NORM(n);
      const float ny = Y_NORM(n);
      const float nz = Z_NORM(n);
      float *o = rgb ? &out[j*3] : &out[j];
      float o0 = o[0], o1 = 0.0f, o2 = 0.0f;
      float px = 0.0f, py = 0.0f, pz = 0.0f;
      if (rgb) { o1 = o[1]; o2 = o[2]; }
      if (nn) { px = ML_PT(pts, pt).x; py = ML_PT(pts, pt).y; pz = ML_PT(pts, pt).z; }
      for (i = 0; i < nn; ++i) {
         const float vx = lx[i] - px, vy = ly[i] - py, vz = lz[i] - pz;
         float lt = (nx * vx + ny * vy + nz * vz);
         if (lt > 0) {
            lt = lt / (vx*vx + vy*vy + vz*vz);
            if (rgb) { o0 += lt * br[i]; o1 += lt * bg[i]; o2 += lt * bb[i]; }
            else o0 += lt * bm[i];
         }
      }
      for (; i < nt; ++i) {
         const float lt = nx * lx[i] + ny * ly[i] + nz * lz[i];
         if (lt > 0) {
            if (rgb) { o0 += lt * br[i]; o1 += lt * bg[i]; o2 += lt * bb[i]; }
            else o0 += lt * bm[i];
         }
      }
      o[0] = o0;
      if (rgb) { o[1] = o1; o[2] = o2; }
   }
}
#endif

#if defined(DARK_PLATFORM_PS2) && defined(RGB_LIGHTING)
// ml_light_vertex_major plus the clamp on VU0 (macro mode), for rgb light
// values with at most 4 near and 4 far lights (`!mlvu0`, default 1; 2 = the
// C loop draws, the VU0 values are compared: ml:vdiff values differ,
// ml:vbad by more than 1/1024).  Per vertex the 4 near terms (n . (L - p),
// at least 0, divided by |L - p|^2) and the 4 far terms (n . L, at least 0)
// in parallel, then ambient + the sum of term * brightness, clamped to
// [0, max].  The same terms as the C loop, summed in another order, so the
// values can differ in the last bits.  Unused lights have brightness 0.
// Uses vf1-vf10, vf16-vf31, ACC and Q.
int g_ps2MlVu0 = 1;

// The 16 constant rows (vf16-vf31): near light x, y, z (4 lights each),
// their rgb brightness, far light directions x, y, z, their brightness,
// ambient, max (w: X_NORM's scale).  From light_data (object space) or, with
// world set, from world_light_data.
static void ml_vu0_build(float k[16][4], int world)
{
   const int nn = num_near_light, nf = num_far_light;
   int i;
   for (i = 0; i < 16; ++i)
      k[i][0] = k[i][1] = k[i][2] = k[i][3] = 0.0f;
   for (i = 0; i < 4; ++i) {   // unused near lights far away (no 0/0)
      k[0][i] = k[1][i] = k[2][i] = 1.0e10f;
   }
   for (i = 0; i < nn; ++i) {
      const mls_multi_light *l = world ? &world_light_data[i] : &light_data[i];
      k[0][i] = l->loc.x; k[1][i] = l->loc.y; k[2][i] = l->loc.z;
      k[3 + i][0] = l->bright.x; k[3 + i][1] = l->bright.y; k[3 + i][2] = l->bright.z;
   }
   for (i = 0; i < nf; ++i) {
      const mls_multi_light *l = world ? &world_light_data[MAX_LIGHTS - 1 - i] : &light_data[nn + i];
      k[7][i] = l->loc.x; k[8][i] = l->loc.y; k[9][i] = l->loc.z;
      k[10 + i][0] = l->bright.x; k[10 + i][1] = l->bright.y; k[10 + i][2] = l->bright.z;
   }
   k[14][0] = multi_rgb_ambient.x + mld_multi_hilight;
   k[14][1] = multi_rgb_ambient.y + mld_multi_hilight;
   k[14][2] = multi_rgb_ambient.z + mld_multi_hilight;
   k[15][0] = k[15][1] = k[15][2] = mld_multi_bright_max;
   k[15][3] = 1.0f / 16384.0f;   // X_NORM's scale
}

static void ml_vu0_load(const float k[16][4])
{
   __asm__ volatile(
      "lqc2 $vf16, 0x00(%0)\n lqc2 $vf17, 0x10(%0)\n lqc2 $vf18, 0x20(%0)\n"
      "lqc2 $vf19, 0x30(%0)\n lqc2 $vf20, 0x40(%0)\n lqc2 $vf21, 0x50(%0)\n"
      "lqc2 $vf22, 0x60(%0)\n lqc2 $vf23, 0x70(%0)\n lqc2 $vf24, 0x80(%0)\n"
      "lqc2 $vf25, 0x90(%0)\n lqc2 $vf26, 0xa0(%0)\n lqc2 $vf27, 0xb0(%0)\n"
      "lqc2 $vf28, 0xc0(%0)\n lqc2 $vf29, 0xd0(%0)\n lqc2 $vf30, 0xe0(%0)\n"
      "lqc2 $vf31, 0xf0(%0)\n"
      : : "r"(k) : "memory");
}

// The per-vertex loop; the constants must be in vf16-vf31.
static void ml_vu0_verts(int num, float *out, ulong *norm, int norm_step,
                         ushort *pmap, int pmap_step, mxs_vector *pts)
{
   int j;
   for (j = 0; j < num; ++j, out += 3) {
      const ulong n = A_ULONG_ENTRY(norm,j,norm_step);
      const int pt = pmap ? A_USHORT_ENTRY(pmap,j,pmap_step) : j;
      const int32_t ix = (short)((n>>16)&0xFFC0), iy = (short)((n>>6)&0xFFC0),
                    iz = (short)((n<<4)&0xFFC0);
      static const float zero[3];
      const uchar *p = pts ? (const uchar *)&ML_PT(pts, pt) : (const uchar *)zero;
      uint64_t t0, t1;
      __asm__ volatile(
         // n (ints) -> vf1, p -> vf2
         "pextlw  %0, %3, %2\n"
         "pcpyld  %0, %4, %0\n"
         "qmtc2   %0, $vf1\n"
         "ulw     %0, 0(%5)\n"
         "ulw     %1, 4(%5)\n"
         "pextlw  %0, %1, %0\n"
         "ulw     %1, 8(%5)\n"
         "pcpyld  %0, %1, %0\n"
         "qmtc2   %0, $vf2\n"
         "vitof0.xyz  $vf1, $vf1\n"
         "vmulw.xyz   $vf1, $vf1, $vf31w\n"     // normal
         "vsubx.xyzw  $vf3, $vf16, $vf2x\n"     // L - p, 4 near lights
         "vsuby.xyzw  $vf4, $vf17, $vf2y\n"
         "vsubz.xyzw  $vf5, $vf18, $vf2z\n"
         "vmulax.xyzw $ACC, $vf3, $vf1x\n"
         "vmadday.xyzw $ACC, $vf4, $vf1y\n"
         "vmaddz.xyzw $vf6, $vf5, $vf1z\n"      // n . (L - p)
         "vmula.xyzw  $ACC, $vf3, $vf3\n"
         "vmadda.xyzw $ACC, $vf4, $vf4\n"
         "vmadd.xyzw  $vf7, $vf5, $vf5\n"       // |L - p|^2
         "vmaxx.xyzw  $vf6, $vf6, $vf0x\n"
         "vdiv    $Q, $vf6x, $vf7x\n"
         "vmulax.xyzw $ACC, $vf23, $vf1x\n"     // far: n . L
         "vmadday.xyzw $ACC, $vf24, $vf1y\n"
         "vmaddz.xyzw $vf8, $vf25, $vf1z\n"
         "vmaxx.xyzw  $vf8, $vf8, $vf0x\n"
         "vwaitq\n"
         "vaddq.x $vf9, $vf0, $Q\n"
         "vdiv    $Q, $vf6y, $vf7y\n"
         "vwaitq\n"
         "vaddq.y $vf9, $vf0, $Q\n"
         "vdiv    $Q, $vf6z, $vf7z\n"
         "vwaitq\n"
         "vaddq.z $vf9, $vf0, $Q\n"
         "vdiv    $Q, $vf6w, $vf7w\n"
         "vwaitq\n"
         "vmulq.w $vf9, $vf0, $Q\n"
         "vadda.xyzw  $ACC, $vf30, $vf0\n"      // ambient
         "vmaddax.xyzw $ACC, $vf19, $vf9x\n"
         "vmadday.xyzw $ACC, $vf20, $vf9y\n"
         "vmaddaz.xyzw $ACC, $vf21, $vf9z\n"
         "vmaddaw.xyzw $ACC, $vf22, $vf9w\n"
         "vmaddax.xyzw $ACC, $vf26, $vf8x\n"
         "vmadday.xyzw $ACC, $vf27, $vf8y\n"
         "vmaddaz.xyzw $ACC, $vf28, $vf8z\n"
         "vmaddw.xyzw $vf10, $vf29, $vf8w\n"
         "vmini.xyz   $vf10, $vf10, $vf31\n"      // clamp to [0, max]
         "vmaxx.xyz   $vf10, $vf10, $vf0x\n"
         "qmfc2   %0, $vf10\n"
         "sw      %0, 0(%6)\n"
         "dsrl32  %1, %0, 0\n"
         "sw      %1, 4(%6)\n"
         "pcpyud  %1, %0, %0\n"
         "sw      %1, 8(%6)\n"
         : "=&r"(t0), "=&r"(t1)
         : "r"(ix), "r"(iy), "r"(iz), "r"(p), "r"(out)
         : "memory");
   }
}

static void ml_light_vu0(int num, float *out, ulong *norm, int norm_step,
                         ushort *pmap, int pmap_step, mxs_vector *pts)
{
   float k[16][4] __attribute__((aligned(16)));
   ml_vu0_build(k, 0);
   ml_vu0_load(k);
   ml_vu0_verts(num, out, norm, norm_step, pmap, pmap_step, pts);
}

// The mesh path (mm_ps2_multi_light, a segment's o2w; `!mlsoa`, default 1):
// the constants from the world-space lights once per model (g_mmPs2Gen is
// new for every model mm_ps2_render draws), then per segment the 4 near
// positions and 4 far directions taken into the segment's space on VU0 in
// one go: near R^t (L - t), far R^t D, mx_trans_tmul_vec's and
// mx_mat_tmul_vec's sums, 4 lights per instruction.  Replaces
// ml_multi_compute_lights_in_object_space (a call per light) and the
// rebuilt constant rows.
extern int g_mmPs2Gen;
int g_ps2MlSoa = 1;
static float ml_wk[16][4] __attribute__((aligned(16)));
static int ml_wk_gen;   // even: never one of mm_ps2_render's (odd) values

static void ml_light_vu0_o2w(int num, float *out, ulong *norm, int norm_step,
                             ushort *pmap, int pmap_step, mxs_vector *pts,
                             const mxs_trans *o2w)
{
   typedef struct { float f; } __attribute__((packed)) uf;
   float m[4][4] __attribute__((aligned(16)));
   const uf *t = (const uf *)o2w;
   int i;
   if (ml_wk_gen != g_mmPs2Gen || !(g_mmPs2Gen & 1)) {
      ml_vu0_build(ml_wk, 1);
      ml_wk_gen = g_mmPs2Gen;
   }
   for (i = 0; i < 4; ++i) {   // columns of the matrix, then the vector
      m[i][0] = t[3 * i].f; m[i][1] = t[3 * i + 1].f; m[i][2] = t[3 * i + 2].f; m[i][3] = 0.0f;
   }
   ml_vu0_load(ml_wk);
   __asm__ volatile(
      "lqc2  $vf1, 0x00(%0)\n"     // column 0: dest.x = col0 . v
      "lqc2  $vf2, 0x10(%0)\n"
      "lqc2  $vf3, 0x20(%0)\n"
      "lqc2  $vf4, 0x30(%0)\n"     // t
      "vsubx.xyzw  $vf5, $vf16, $vf4x\n"   // near L - t (x, y, z of 4 lights)
      "vsuby.xyzw  $vf6, $vf17, $vf4y\n"
      "vsubz.xyzw  $vf7, $vf18, $vf4z\n"
      "vmulax.xyzw  $ACC, $vf5, $vf1x\n"
      "vmadday.xyzw $ACC, $vf6, $vf1y\n"
      "vmaddz.xyzw  $vf16, $vf7, $vf1z\n"
      "vmulax.xyzw  $ACC, $vf5, $vf2x\n"
      "vmadday.xyzw $ACC, $vf6, $vf2y\n"
      "vmaddz.xyzw  $vf17, $vf7, $vf2z\n"
      "vmulax.xyzw  $ACC, $vf5, $vf3x\n"
      "vmadday.xyzw $ACC, $vf6, $vf3y\n"
      "vmaddz.xyzw  $vf18, $vf7, $vf3z\n"
      "vmulax.xyzw  $ACC, $vf23, $vf1x\n"  // far R^t D
      "vmadday.xyzw $ACC, $vf24, $vf1y\n"
      "vmaddz.xyzw  $vf5, $vf25, $vf1z\n"
      "vmulax.xyzw  $ACC, $vf23, $vf2x\n"
      "vmadday.xyzw $ACC, $vf24, $vf2y\n"
      "vmaddz.xyzw  $vf6, $vf25, $vf2z\n"
      "vmulax.xyzw  $ACC, $vf23, $vf3x\n"
      "vmadday.xyzw $ACC, $vf24, $vf3y\n"
      "vmaddz.xyzw  $vf7, $vf25, $vf3z\n"
      "vmove.xyzw   $vf23, $vf5\n"
      "vmove.xyzw   $vf24, $vf6\n"
      "vmove.xyzw   $vf25, $vf7\n"
      : : "r"(m) : "memory");
   ml_vu0_verts(num, out, norm, norm_step, pmap, pmap_step, pts);
}
#endif

void ml_multi_light_cback(int num, float *out, ulong *norm,
                          int norm_step, ushort *pmap, int pmap_step,
                          mxs_vector *pts)
{
   float tmp;
   int i, j;
   mls_multi_light *light;


#ifdef RGB_LIGHTING
   rgb_vector init;
   if (mld_multi_rgb) {
      init.x = multi_rgb_ambient.x + mld_multi_hilight;
      init.y = multi_rgb_ambient.y + mld_multi_hilight;
      init.z = multi_rgb_ambient.z + mld_multi_hilight;
   } else
      tmp = MAG_VEC(multi_rgb_ambient) + mld_multi_hilight;
#else
   tmp = multi_ambient + mld_multi_hilight;
#endif

   if (mld_multi_unlit)
   {
#ifdef RGB_LIGHTING
      if (mld_multi_rgb) {
         for (i=0,j=0; i < num; ++i, j += 3)
            out[j] = out[j+1] = out[j+2] = mld_multi_bright_max;
      } else
#endif
      {
         for (i=0; i < num; ++i)
            out[i] = mld_multi_bright_max;
      }
      return;
   }

#if defined(DARK_PLATFORM_PS2) && defined(RGB_LIGHTING)
   // VU0 (`!mlvu0`): writes every value itself, so the ambient fill below
   // is not needed
   if (g_ps2MlVu0 == 1 && mld_multi_rgb && !mld_multi_ambient_only &&
       num_near_light <= 4 && num_far_light <= 4) {
      PS2_ZONE_BEGIN(zmv);   // TEMP
      md_light_set_type(MD_LT_AMB | MD_LT_DIFF);
      if (ml_ps2_o2w && g_ps2MlSoa)
         ml_light_vu0_o2w(num, out, norm, norm_step, pmap, pmap_step, pts, ml_ps2_o2w);
      else {
         if (light_invalid)
            ml_multi_compute_lights_in_object_space();
         ml_light_vu0(num, out, norm, norm_step, pmap, pmap_step, pts);
      }
      PS2_ZONE_END(zmv, "ml:vu0");   // TEMP
      return;
   }
#endif
   PS2_ZONE_BEGIN(zml);   // TEMP
   // set ambient for all lights
#ifdef RGB_LIGHTING
   if (mld_multi_rgb) {
      for (j=0,i=0; i < num; ++i) {
         out[j++] = init.x;
         out[j++] = init.y;
         out[j++] = init.z;
      }
   } else
#endif
   for (i=0; i < num; ++i)
      out[i] = tmp;

   if (mld_multi_ambient_only) {
      md_light_set_type(MD_LT_AMB);
      return;
   } else
      md_light_set_type(MD_LT_AMB | MD_LT_DIFF);

   if (light_invalid)
      ml_multi_compute_lights_in_object_space();      

#if defined(DARK_PLATFORM_PS2) && defined(RGB_LIGHTING)
   if (g_ps2MlVertexMajor && num_near_light + num_far_light <= MAX_LIGHTS) {
      PS2_ZONE_LAP(zml, "ml:objspace");   // TEMP
      ml_light_vertex_major(num, out, norm, norm_step, pmap, pmap_step, pts);
      PS2_ZONE_LAP(zml, "ml:vmajor");   // TEMP
      goto clamp;
   }
#endif

   light = light_data;

   // compute all near lights
   if(pmap)
   {
      for (i=0; i < num_near_light; ++i) {
#ifdef RGB_LIGHTING
         float bright = MAG_VEC(light->bright);
#endif
         for (j=0; j < num; ++j) {
            mxs_vector light_vec;
            float lt;
            int n = A_ULONG_ENTRY(norm,j,norm_step);
            int pt = A_USHORT_ENTRY(pmap,j,pmap_step);
            light_vec.x = light->loc.x - ML_PT(pts, pt).x;
            light_vec.y = light->loc.y - ML_PT(pts, pt).y;
            light_vec.z = light->loc.z - ML_PT(pts, pt).z;
            lt = (X_NORM(n) * light_vec.x +
                  Y_NORM(n) * light_vec.y +
                  Z_NORM(n) * light_vec.z);
            if (lt > 0) {
               lt = lt /  mx_mag2_vec(&light_vec);
#ifdef RGB_LIGHTING
               if (mld_multi_rgb) {
                  out[j*3+0] += lt * light->bright.x;
                  out[j*3+1] += lt * light->bright.y;
                  out[j*3+2] += lt * light->bright.z;
               } else
                  out[j] += lt * bright;
#else
               out[j] += lt * light->bright;
#endif
            }
         }
         ++light;
      }
   } else
   {
      for (i=0; i < num_near_light; ++i) {
#ifdef RGB_LIGHTING
         float bright = MAG_VEC(light->bright);
#endif
         for (j=0; j < num; ++j) {
            mxs_vector light_vec;
            float lt;
            int n = A_ULONG_ENTRY(norm,j,norm_step);
            light_vec.x = light->loc.x - ML_PT(pts, j).x;
            light_vec.y = light->loc.y - ML_PT(pts, j).y;
            light_vec.z = light->loc.z - ML_PT(pts, j).z;
            lt = (X_NORM(n) * light_vec.x +
                  Y_NORM(n) * light_vec.y +
                  Z_NORM(n) * light_vec.z);
            if (lt > 0) {
               lt = lt /  mx_mag2_vec(&light_vec);
#ifdef RGB_LIGHTING
               if (mld_multi_rgb) {
                  out[j*3+0] += lt * light->bright.x;
                  out[j*3+1] += lt * light->bright.y;
                  out[j*3+2] += lt * light->bright.z;
               } else
                  out[j] += lt * bright;
#else
               out[j] += lt * light->bright;
#endif
            }
         }
         ++light;
      }
   }

   // compute all far lights
   for (i=0; i < num_far_light; ++i) {
#ifdef RGB_LIGHTING
      float bright = MAG_VEC(light->bright);
#endif
      for (j=0; j < num; ++j) {
         int n = A_ULONG_ENTRY(norm,j,norm_step);
         float lt = X_NORM(n) * light->loc.x +
                    Y_NORM(n) * light->loc.y +
                    Z_NORM(n) * light->loc.z;
         if (lt > 0)
#ifdef RGB_LIGHTING
            if (mld_multi_rgb) {
               out[j*3+0] += lt * light->bright.x;
               out[j*3+1] += lt * light->bright.y;
               out[j*3+2] += lt * light->bright.z;
            } else
               out[j] += lt * bright;
#else
            out[j] += lt;
#endif
      }
      ++light;
   }

#if defined(DARK_PLATFORM_PS2) && defined(RGB_LIGHTING)
clamp:
#endif
#ifdef RGB_LIGHTING
   if (mld_multi_rgb)
      num *= 3;
#endif

   for (j=0; j < num; ++j)
   {
      if (out[j] > mld_multi_bright_max)
         out[j] = mld_multi_bright_max;
      else if (out[j] < 0)
         out[j] = 0;
   }
#if defined(DARK_PLATFORM_PS2) && defined(RGB_LIGHTING)
   if (g_ps2MlVu0 == 2 && mld_multi_rgb && num_near_light <= 4 && num_far_light <= 4 &&
       num <= 3 * 512) {   // TEMP: the VU0 values against the C loop's
      static float tmp[3 * 512];
      int d0 = 0, d1 = 0;
      ml_light_vu0(num / 3, tmp, norm, norm_step, pmap, pmap_step, pts);
      for (j = 0; j < num; ++j) {
         const float df = tmp[j] - out[j];
         if (df != 0.0f) ++d0;
         if (df > 1.0f / 1024 || df < -1.0f / 1024) ++d1;
      }
      PS2_ZONE_COUNT("ml:vchk", num);
      if (d0) PS2_ZONE_COUNT("ml:vdiff", d0);
      if (d1) PS2_ZONE_COUNT("ml:vbad", d1);
   }
#endif
   PS2_ZONE_END(zml, "ml:clamp");   // TEMP
}

void ml_multi_light_obj(int which)
{
   light_invalid = TRUE;
}

//// initialize data structures

static void add_far_light(mls_multi_light *light, mxs_vector *obj)
{
   mxs_vector light_dir;

   mx_sub_vec(&light_dir, &light->loc, obj);
#ifdef RGB_LIGHTING
   mx_scaleeq_vec(&light_dir, 1 / mx_mag2_vec(&light_dir));
#else
   mx_scaleeq_vec(&light_dir, light->bright / mx_mag2_vec(&light_dir));
#endif
   
   ++num_far_light;
   world_light_data[MAX_LIGHTS-num_far_light].loc = light_dir;
   world_light_data[MAX_LIGHTS-num_far_light].bright = light->bright;
}

static void fixup_far_lights(void)
{
   int i;
   for (i=0; i < num_far_light; ++i)
      light_data[i+num_near_light].bright = world_light_data[MAX_LIGHTS-i-1].bright;
}

static void add_near_light(mls_multi_light *light, mxs_vector *obj)
{
   world_light_data[num_near_light] = *light;
   light_data[num_near_light].bright = light->bright;
   num_near_light++;
}

static float *far_bright_ptr;
static int light_compare(const void *p, const void *q)
{
   int a = * (uchar *) p;
   int b = * (uchar *) q;

   if (far_bright_ptr[a] > far_bright_ptr[b])
      return -1;  // move large guys to the front
   return far_bright_ptr[a] < far_bright_ptr[b];
}

float ml_multi_light_on_object(mls_multi_light *inp, mxs_vector *obj_loc)
{
   mxs_vector light_vec;
   mx_sub_vec(&light_vec, &inp->loc, obj_loc);
#ifdef RGB_LIGHTING
   return MAG_VEC(inp->bright) / mx_mag_vec(&light_vec);
#else
   return inp->bright / mx_mag_vec(&light_vec);
#endif
}

int ml_multi_set_lights_for_object(int num, mls_multi_light *inp, 
                                   mxs_vector *obj_loc, float obj_radius)
{
   int i, num_inserted, max;
   uchar light_list[MAX_LIGHTS_CONSIDERED];
   uchar light_near[MAX_LIGHTS_CONSIDERED];
   float far_bright[MAX_LIGHTS_CONSIDERED];
   float total_bright, added_bright, enough_light, near_light_dist;

   // clear existing lights
   num_near_light = num_far_light = 0;

   // initialize ambient to user ambient (we may add more ambient
   // to simulate far away/faint lights)
   multi_ambient = mld_multi_ambient;
#ifdef RGB_LIGHTING
   multi_rgb_ambient = mld_multi_rgb_ambient;
#endif

   // if we have too many lights, turn the surplus into ambient
   if (num > MAX_LIGHTS_CONSIDERED) {
#ifdef MULTI_DEBUG
      if (mld_multi_debug)
         mprintf("Too many input lights to sort, using %d of %d\n",
                  MAX_LIGHTS_CONSIDERED, num);
#endif
      for (i = MAX_LIGHTS_CONSIDERED; i < num; ++i) {
         // compute the lighting for this to the object center
         mxs_vector light_vec;
         mx_sub_vec(&light_vec, &inp[i].loc, obj_loc);
#ifdef RGB_LIGHTING
         if (mld_multi_rgb)
            mx_scale_addeq_vec(&multi_rgb_ambient, &inp[i].bright,
               mld_multi_far_ambient_fraction / mx_mag_vec(&light_vec));
         else
           multi_ambient += MAG_VEC(inp[i].bright) / mx_mag_vec(&light_vec)
               * mld_multi_far_ambient_fraction;
#else
         multi_ambient += inp[i].bright / mx_mag_vec(&light_vec)
               * mld_multi_far_ambient_fraction;

#endif
      }
      num = MAX_LIGHTS_CONSIDERED;
   }

   // determine for what light distance squared we should use near lights

   near_light_dist = obj_radius * mld_multi_near_ratio;

   total_bright = 0;
   // now, iterate through the remaining lights, compute their far brightness
   for (i=0; i < num; ++i) {
      mxs_vector light_vec;
      float mag;

      // vector from object to light
      mx_sub_vec(&light_vec, &inp[i].loc, obj_loc);

      // length of vector
      mag = mx_mag_vec(&light_vec);

      // determine if we make it a near light
      light_near[i] = (mag < near_light_dist);
#if 0
      if (mld_multi_debug && light_near[i])
         mprintf("mld_debug: using near light for light %d\n", i);
#endif

      // "far brightness" is brightness / dist
#ifdef RGB_LIGHTING
      far_bright[i] = MAG_VEC(inp[i].bright)/mag;
#else
      far_bright[i] = inp[i].bright / mag;
#endif

      total_bright += far_bright[i];
      light_list[i] = i;
   }

   // setup context for sorting on the far_bright values
   far_bright_ptr = far_bright;

   qsort(light_list, num, sizeof(light_list[0]), light_compare);

   added_bright = 0;
   enough_light = total_bright * mld_multi_light_minimum;

   max = mld_multi_max_lights;
   if (max > MAX_LIGHTS) max = MAX_LIGHTS;

   if (num < max)
      max = num;

   for (i=0; i < max; ++i) {
      int j = light_list[i];
      // add this light
      if (light_near[j] && num_near_light < mld_multi_max_near) {
         add_near_light(inp+j, obj_loc);
      } else {
#ifdef MULTI_DEBUG
         if (mld_multi_debug && light_near[j])
            mprintf("Too many near lights; forcing %d to be far.\n", j);
#endif
         add_far_light(inp+j, obj_loc);
      }
      added_bright += far_bright[j];
      // don't print debug stuff if we got to the end
#ifdef MULTI_DEBUG
      if (mld_multi_debug && i == num-1) continue;
#endif
      if (added_bright > enough_light) {
#ifdef MULTI_DEBUG
         if (mld_multi_debug)
            mprintf("Bright enough to stop at %d of %d lights.\n", i+1, num);
#endif
         ++i;
         break;
      }
   }

   fixup_far_lights();

   num_inserted = i;
#ifdef MULTI_DEBUG
   if (mld_multi_debug && i == max && max != num)
      mprintf("Hit maximum number lights: %d of %d\n", max, num);

   if (mld_multi_debug)
      mprintf("%d near, %d far, %d total\n",
            num_near_light, num_far_light, num);
#endif

   // add remaining lights as ambient
   for (; i < num; ++i) {
      int j = light_list[i];
#ifdef RGB_LIGHTING
      // if we're adding a far lighting in colored mode, we need to
      // actually use a full light calculation again
      float mag = MAG_VEC(inp[j].bright);
      if (mag > 0) {
         mx_scale_addeq_vec(&multi_rgb_ambient, &inp[j].bright,
            far_bright[j] / mag * mld_multi_far_ambient_fraction);
      }
#else
      multi_ambient += far_bright[j] * mld_multi_far_ambient_fraction;
#endif
   }

   return num_inserted;
}


#define MD_LIGHT_NORM_OFF 4
#define MD_LIGHT_POINT_OFF 2

#define S_OFFSET(ptr,offset) (((uchar *)ptr)+(offset))

#ifdef RGB_LIGHTING
// Set this if you want a colored light in the bulb, rather
// than a white light.  It will scale accordingly
// For instance, if you had a green light, set to 0,1,0
// or something like that
mxs_vector mld_illum_rgb = {1,1,1};
#endif
// Change this scale to change the total illum, both for rgb and non
float mld_illum_scale = 1.0;

void md_multi_light_cback(int num, float *out, mds_light *lts, mxs_vector *pts, r3s_point *tps)
{
    mds_model *m = mdd.model;

    ml_multi_light_cback(num, out,
                         (ulong *)S_OFFSET(lts,MD_LIGHT_NORM_OFF),sizeof(*lts),
                         (ushort *)S_OFFSET(lts,MD_LIGHT_POINT_OFF),sizeof(*lts),
                         pts);

    // Augment for new version, doesn't exist for older models
    if (mdd.use_illum)
    {
        int i;
        float illum;
        for (i=0;i<num;++i) {
            illum = md_amat(m,lts[i].mat)->illum * mld_illum_scale;
            if (illum>0) {
#ifdef RGB_LIGHTING
                if (mld_multi_rgb) {//zb
                    int j = i*3;
                    out[j++] += illum*mld_illum_rgb.x;
                    out[j++] += illum*mld_illum_rgb.y;
                    out[j] += illum*mld_illum_rgb.z;
                } else {//zb
                    out[i] += illum; 
                    if (out[i]>mld_multi_bright_max) 
                        out[i]=mld_multi_bright_max;
                }
#else
                out[i] += illum;
                // @TODO this is dumb, the 2d and 3d should deal with overflow
                // and truncate on it's own, or the shading table should be 
                // big enough to deal with light x 2
                // Or, we should find out how big the table really is and 
                // truncate it there.
                if (out[i]>mld_multi_bright_max) out[i]=mld_multi_bright_max;
#endif
            }
        }
    }
}

#define MM_PT_I_OFF 32
#define MM_UVN_NORM_OFF 8

void mm_multi_light_cback(int num, float *tps, mms_uvn *uvns, mxs_vector *pts)
{
   ml_multi_light_obj(MD_OBJ_PUSH);
   ml_multi_light_cback(num,tps,
      (ulong *)S_OFFSET(uvns,MM_UVN_NORM_OFF),sizeof(*uvns),
      NULL,0,pts);
   ml_multi_light_obj(MD_OBJ_POP);
}

#ifdef DARK_PLATFORM_PS2
// mm_multi_light_cback for a mesh segment whose object-to-world transform is
// o2w, without it pushed on r3's stack (mm render.c mm_ps2_render): the
// same lights in the same space, the same arithmetic.
static void mm_ps2_multi_light(int num, float *tps, mms_uvn *uvns, mxs_vector *pts,
                               const mxs_trans *o2w)
{
   ml_ps2_o2w = o2w;
   mm_multi_light_cback(num, tps, uvns, pts);
   ml_ps2_o2w = NULL;
}
#endif

void ml_init_multi_lighting(void)
{
   // install the lighting routine
   md_set_light_callback(md_multi_light_cback);
   md_set_light_obj_callback(ml_multi_light_obj);

   mm_set_light_callback(mm_multi_light_cback);
#ifdef DARK_PLATFORM_PS2
   mm_ps2_set_light_callback(mm_multi_light_cback, mm_ps2_multi_light);
#endif
}
