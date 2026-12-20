/*
 * $Source: x:/prj/tech/libsrc/r3d/RCS/xfrmproj.c $
 * $Revision: 1.9 $
 * $Author: KEVIN $
 * $Date: 1996/10/29 16:11:53 $
 *
 * Transform and projection definitions for projection space
 *
 */


#include <ps2zone.h>   // TEMP
#include <lg.h>
#include <xfrmtab.h>
#include <_xfrm.h>
#include <clipcon_.h>
#include <matrix.h>
#include <clip_.h>
#include <stdint.h>
#include <clipoff.h>
#include <clipprim.h>
#include <dev2d.h>

extern void r3_projectspace_code_points(int, r3s_point *); // HACK HACK HACK

void r3_rotate_block_proj(int n, r3s_point *dst, mxs_vector *src)
{
   uchar *cur, *last;

   TEST_IN_BLOCK("r3_rotate_block_proj");

   cur = (uchar *)(&(dst->p));
   last = cur + n * r3d_glob.cur_stride;

   while (cur < last) {
      mx_trans_mul_vec((mxs_vector *)cur, X2TRANS(&cx.o2c), src++);
      cur += r3d_glob.cur_stride;
   }
}

void r3_project_block_proj(int n, r3s_point *p_list)
{
   uchar *cur, *last;

   TEST_IN_BLOCK("r3_project_block_proj");

   cur = (uchar *)p_list;
   last = cur + n * r3d_glob.cur_stride;

   while (cur < last) {
      r3s_point *p = (r3s_point *)cur;
      mxs_real w;

      cur += r3d_glob.cur_stride;

      w = 1.0f/p->p.z; // w is 1/z;

      p->grp.sx = (int)((p->p.x * w) + r3d_glob.x_off);
      p->grp.sy = (int)((p->p.y * w) + r3d_glob.y_off);
      p->grp.w = w;
   }

   if (r3d_clip_mode != R3_NO_CLIP)
      r3_projectspace_code_points(n, p_list);
}

#ifdef DARK_PLATFORM_PS2
// VU0 (macro mode) version of the loop below: o2c * v + t with VMULA/VMADD,
// 1/z through Q, the screen x/y truncated by VFTOI0 like cvt.w.s.  About
// 30 instructions per point instead of ~340 cycles on the FPU path (cell
// vertices, models, particles all come through here).  Uses vf1-vf7,
// vf12-vf15, ACC, Q and the CLIP flags; nothing else on the EE uses VU0.  g_ps2Vu0Xform 0 (!vu0 0) selects
// the FPU loop for comparison.
int g_ps2Vu0Xform = 1;
// Clip codes in the same loop (r3_projectspace_code_points' tests on the
// values just written, still in the cache) instead of a second pass over
// the points.  !vu0code 0: the separate pass.
int g_ps2Vu0Code = 1;
// Clip codes from the VU0 CLIP instruction (vu0_point_code) instead of
// four float compares; !vu0clip 0: the compares, 2: both, mismatches
// counted in x:clipbad.
int g_ps2Vu0Clip = 1;
extern float r3d_fast_z;

// The clip codes of a point the VU0 loop just wrote, as
// r3_projectspace_code_points: fl holds the two CLIP judgements of the
// point (x against z * x_clip in bits 6-11, y against z * y_clip in bits
// 0-5; exact while z >= 0); the screen test (z > near_limit) and points
// behind the camera read the stored values.
typedef struct {
   float near_limit, near_plane, xclip, yclip;
   fix cw, ch;
   int vu0clip;
} sVu0Code;

static const uchar g_vu0ClipTab[16] = {
#define CT(i) ((i & 1 ? R3C_OFF_RIGHT : 0) | (i & 2 ? R3C_OFF_LEFT : 0) | \
               (i & 4 ? R3C_OFF_BOTTOM : 0) | (i & 8 ? R3C_OFF_TOP : 0))
   CT(0), CT(1), CT(2), CT(3), CT(4), CT(5), CT(6), CT(7),
   CT(8), CT(9), CT(10), CT(11), CT(12), CT(13), CT(14), CT(15)
#undef CT
};

static inline __attribute__((always_inline)) ulong vu0_point_code(r3s_point *p, float z, uint32_t fl, const sVu0Code *k)
{
   ulong c;
   if (z > k->near_limit) {
      c = p->grp.sx < 0 ? R3C_OFF_LEFT : (p->grp.sx > k->cw ? R3C_OFF_RIGHT : 0);
      if (p->grp.sy < 0) c |= R3C_OFF_TOP;
      else if (p->grp.sy > k->ch) c |= R3C_OFF_BOTTOM;
   } else if (z >= 0.0f && k->vu0clip) {
      c = g_vu0ClipTab[((fl >> 6) & 3) | (fl & 0xc)];
      if (z < k->near_plane) c |= R3C_BEHIND;
      if (k->vu0clip == 2) {   // TEMP: check against the C tests
         const float iz = z * k->xclip, jz = z * k->yclip;
         ulong t = z < k->near_plane ? R3C_BEHIND : 0;
         if (p->p.x < -iz) t |= R3C_OFF_LEFT;
         if (p->p.x > iz) t |= R3C_OFF_RIGHT;
         if (p->p.y < -jz) t |= R3C_OFF_TOP;
         if (p->p.y > jz) t |= R3C_OFF_BOTTOM;
         if (t != c) PS2_ZONE_COUNT("x:clipbad", 1);
         PS2_ZONE_COUNT("x:clipchk", 1);
      }
   } else {
      const float iz = z * k->xclip, jz = z * k->yclip;
      c = z < k->near_plane ? R3C_BEHIND : 0;
      if (p->p.x < -iz) c |= R3C_OFF_LEFT;
      if (p->p.x > iz) c |= R3C_OFF_RIGHT;
      if (p->p.y < -jz) c |= R3C_OFF_TOP;
      if (p->p.y > jz) c |= R3C_OFF_BOTTOM;
   }
   p->ccodes = c;
   return c;
}

static void transform_block_proj_vu0(int n, r3s_point *dest, mxs_vector *src, int code)
{
   sVu0Code k;
   ulong c_or = 0;
   float m[4][4] __attribute__((aligned(16)));
   const mxs_trans *t = X2TRANS(&cx.o2c);
   const int stride = r3d_glob.cur_stride;
   const int xoff = r3d_glob.x_off, yoff = r3d_glob.y_off;
   uchar *d = (uchar *)dest;
   const uchar *s = (const uchar *)src;
   int i;
   k.near_limit = r3d_fast_z * 256; k.near_plane = r3d_near_plane;
   k.xclip = r3d_glob.x_clip; k.yclip = r3d_glob.y_clip;
   k.cw = fix_make(r3d_state.cur_con->cnv->bm.w, 0);
   k.ch = fix_make(r3d_state.cur_con->cnv->bm.h, 0);
   k.vu0clip = g_ps2Vu0Clip;
   for (i = 0; i < 3; ++i) {
      m[i][0] = t->mat.vec[i].x; m[i][1] = t->mat.vec[i].y; m[i][2] = t->mat.vec[i].z; m[i][3] = 0.0f;
   }
   m[3][0] = t->vec.x; m[3][1] = t->vec.y; m[3][2] = t->vec.z; m[3][3] = 0.0f;
   __asm__ volatile(
      "lqc2  $vf4, 0x00(%0)\n"
      "lqc2  $vf5, 0x10(%0)\n"
      "lqc2  $vf6, 0x20(%0)\n"
      "lqc2  $vf7, 0x30(%0)\n"
      : : "r"(m) : "memory");
   {
      float cl[8] __attribute__((aligned(16))) = { 0, 0, 0, k.xclip, 0, 0, 0, k.yclip };
      __asm__ volatile("lqc2 $vf14, 0(%0)\n lqc2 $vf15, 16(%0)\n" : : "r"(cl) : "memory");
   }
   for (i = 0; i < n; ++i, d += stride, s += 12) {
      uint64_t t0, t1;
      uint32_t f;
      __asm__ volatile(
         // prefetch: the destination lines (a write miss otherwise
         // stalls) and the source a few points ahead
         "pref    0, 128(%4)\n"
         "pref    0, 96(%3)\n"
         // load x, y, z (possibly unaligned) into vf1
         "ulw     %0, 0(%3)\n"
         "ulw     %1, 4(%3)\n"
         "ulw     %2, 8(%3)\n"
         "pextlw  %0, %1, %0\n"
         "pcpyld  %0, %2, %0\n"
         "qmtc2   %0, $vf1\n"
         // vf2.xyz = col0*x + col1*y + col2*z + t
         "vmulax.xyz  $ACC, $vf4, $vf1x\n"
         "vmadday.xyz $ACC, $vf5, $vf1y\n"
         "vmaddaz.xyz $ACC, $vf6, $vf1z\n"
         "vmaddw.xyz  $vf2, $vf7, $vf0w\n"
         "vdiv    $Q, $vf0w, $vf2z\n"
         // CLIP judgements: x against z * x_clip, y against z * y_clip
         "vmulz.w $vf12, $vf14, $vf2z\n"
         "vmulz.w $vf13, $vf15, $vf2z\n"
         "vclipw.xyz $vf2, $vf12\n"
         "vclipw.xyz $vf2, $vf13\n"
         "vwaitq\n"
         "vmulq.w  $vf2, $vf0, $Q\n"      // w = 1/z
         "vmulq.xy $vf3, $vf2, $Q\n"      // x/z, y/z
         "vftoi0.xy $vf3, $vf3\n"
         // p.x, p.y, p.z, grp.w
         "qmfc2   %0, $vf2\n"
         "usw     %0, 0(%4)\n"
         "dsrl32  %1, %0, 0\n"
         "usw     %1, 4(%4)\n"
         "pcpyud  %1, %0, %0\n"
         "usw     %1, 8(%4)\n"
         "dsrl32  %1, %1, 0\n"
         "usw     %1, 24(%4)\n"
         // grp.sx, grp.sy
         "qmfc2   %0, $vf3\n"
         "addu    %1, %0, %5\n"
         "usw     %1, 16(%4)\n"
         "dsrl32  %0, %0, 0\n"
         "addu    %0, %0, %6\n"
         "usw     %0, 20(%4)\n"
         "cfc2    %2, $vi18\n"
         : "=&r"(t0), "=&r"(t1), "=&r"(f)
         : "r"(s), "r"(d), "r"(xoff), "r"(yoff)
         : "memory");
      if (code) {
         r3s_point *p = (r3s_point *)d;
         c_or |= vu0_point_code(p, p->p.z, f & 0xfff, &k);
      }
   }
   r3d_ccodes_or |= c_or;
}
#endif

#ifdef DARK_PLATFORM_PS2
// The current object-to-camera transform as 3 columns and the translation
// (the VU0 loop's matrix; ptdrawhw.c hands it to VU1 for baked polygons).
void r3_ps2_get_o2c(float *m)
{
   const mxs_trans *t = X2TRANS(&cx.o2c);
   int i;
   for (i = 0; i < 3; ++i) {
      m[3 * i] = t->mat.vec[i].x; m[3 * i + 1] = t->mat.vec[i].y; m[3 * i + 2] = t->mat.vec[i].z;
   }
   m[9] = t->vec.x; m[10] = t->vec.y; m[11] = t->vec.z;
}
#endif

#ifdef DARK_PLATFORM_PS2
// PS2 mesh segments (mm render.c mm_ps2_render): n points (12 bytes apart,
// may be unaligned) through o2c with transform_block_proj_vu0's
// instructions, so the values are the same, into dst (x, y, z, w = 1/z;
// 16 bytes each, aligned) and sxy (grp.sx, grp.sy).  Returns nonzero if a
// point lies behind the near plane or outside the GS guard band (4
// half-screens around the centre): there the caller takes r3's path.
// Only for projection space without user clip planes (r3_ps2_mesh_space).
int r3_ps2_xform_pts(int n, const mxs_trans *o2c, const mxs_vector *src, float *dst, int *sxy)
{
   float m[4][4] __attribute__((aligned(16)));
   const int xoff = r3d_glob.x_off, yoff = r3d_glob.y_off;
   const float gx = 4.0f * r3d_glob.x_clip, gy = 4.0f * r3d_glob.y_clip;
   const float nearp = r3d_near_plane;
   const uchar *s = (const uchar *)src;
   int i, bad = 0;
   for (i = 0; i < 3; ++i) {
      m[i][0] = o2c->mat.vec[i].x; m[i][1] = o2c->mat.vec[i].y; m[i][2] = o2c->mat.vec[i].z; m[i][3] = 0.0f;
   }
   m[3][0] = o2c->vec.x; m[3][1] = o2c->vec.y; m[3][2] = o2c->vec.z; m[3][3] = 0.0f;
   __asm__ volatile(
      "lqc2  $vf4, 0x00(%0)\n"
      "lqc2  $vf5, 0x10(%0)\n"
      "lqc2  $vf6, 0x20(%0)\n"
      "lqc2  $vf7, 0x30(%0)\n"
      : : "r"(m) : "memory");
   for (i = 0; i < n; ++i, dst += 4, sxy += 2, s += 12) {
      uint64_t t0, t1;
      __asm__ volatile(
         "pref    0, 96(%2)\n"
         "ulw     %0, 0(%2)\n"
         "ulw     %1, 4(%2)\n"
         "pextlw  %0, %1, %0\n"
         "ulw     %1, 8(%2)\n"
         "pcpyld  %0, %1, %0\n"
         "qmtc2   %0, $vf1\n"
         "vmulax.xyz  $ACC, $vf4, $vf1x\n"
         "vmadday.xyz $ACC, $vf5, $vf1y\n"
         "vmaddaz.xyz $ACC, $vf6, $vf1z\n"
         "vmaddw.xyz  $vf2, $vf7, $vf0w\n"
         "vdiv    $Q, $vf0w, $vf2z\n"
         "vwaitq\n"
         "vmulq.w  $vf2, $vf0, $Q\n"      // w = 1/z
         "vmulq.xy $vf3, $vf2, $Q\n"      // x/z, y/z
         "vftoi0.xy $vf3, $vf3\n"
         "sqc2    $vf2, 0(%3)\n"
         "qmfc2   %0, $vf3\n"
         "addu    %1, %0, %4\n"
         "sw      %1, 0(%5)\n"
         "dsrl32  %0, %0, 0\n"
         "addu    %0, %0, %6\n"
         "sw      %0, 4(%5)\n"
         : "=&r"(t0), "=&r"(t1)
         : "r"(s), "r"(dst), "r"(xoff), "r"(sxy), "r"(yoff)
         : "memory");
      {
         const float x = dst[0], y = dst[1], z = dst[2];
         bad |= (z < nearp) | (x > gx * z) | (x < -gx * z) | (y > gy * z) | (y < -gy * z);
      }
   }
   return bad;
}

// The mesh path's conditions on r3: projection space, no user clip planes.
int r3_ps2_mesh_space(void)
{
   return r3d_glob.cur_space == R3_PROJECT_SPACE && r3d_num_planes == 0;
}
#endif

void r3_transform_block_proj(int n, r3s_point *dest, mxs_vector *src)
{
   uchar *cur, *last;

   TEST_IN_BLOCK("r3_transform_block_proj");

#ifdef DARK_PLATFORM_PS2
   if (g_ps2Vu0Xform) {
      const int code = r3d_clip_mode != R3_NO_CLIP;
      PS2_ZONE_BEGIN(zx);   // TEMP
      transform_block_proj_vu0(n, dest, src, code && g_ps2Vu0Code);
      PS2_ZONE_LAP(zx, "x:vu0");
      if (code) {
         if (!g_ps2Vu0Code)
            r3_projectspace_code_points(n, dest);
         else if (r3d_num_planes)
            r3_std_code_points(n, dest);
      }
      PS2_ZONE_END(zx, "x:code");
      return;
   }
#endif

   cur = (uchar *)dest;
   last = cur + n * r3d_glob.cur_stride;

   while (cur < last) {
      r3s_point *dst = (r3s_point *)cur;
      mxs_real w;

      mx_trans_mul_vec(&dst->p, X2TRANS(&cx.o2c), src++);
      w = 1.0f/dst->p.z; // w is 1/z;
      dst->grp.sx = (int)(dst->p.x * w) + r3d_glob.x_off;
      dst->grp.sy = (int)(dst->p.y * w) + r3d_glob.y_off;
      dst->grp.w = w;
      cur += r3d_glob.cur_stride;
   }

   if (r3d_clip_mode != R3_NO_CLIP)
      r3_projectspace_code_points(n, dest);
}

r3s_xform_tab r3d_xform_tab_proj = {
   r3_rotate_block_proj,
   r3_project_block_proj,
   r3_transform_block_proj
};

