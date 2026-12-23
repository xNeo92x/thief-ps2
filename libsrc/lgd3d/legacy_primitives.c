// $Header: x:/prj/tech/libsrc/lgd3d/RCS/render.c 1.26 1998/07/06 15:32:20 buzzard Exp $
#include <mprintf.h>
#include <stdio.h>

#include <math.h>

#include <memall.h>
#include <tmpalloc.h>
#include <r3ds.h>
#include <g2.h>
#include <lgassert.h>
#include <lgd3d.h>
#include <tmgr.h>
#include "legacy_texture_driver.h"
#include <dbg.h>

#include <texture.h>
#include <render_backend.h>
#include <material.h>
static int texture_level;

#ifdef MONO_SPEW
#define put_mono(c) \
do { \
   uchar *p_mono = (uchar *)0xb0080; \
   *p_mono = c;                      \
} while (0)
#else
#define put_mono(c)
#endif

BOOL lgd3d_punt_buffer = FALSE;
static BOOL primitives_pending = FALSE;
static void flush_primitives(void);

#define Flush()               \
do {                          \
   if (primitives_pending)    \
      flush_primitives();     \
} while (0)


typedef struct sLgd3dVertex {
   float sx, sy, sz, rhw;
   uint32 color, specular;
   float tu, tv;
} sLgd3dVertex;

static uint32 PackColor(int r, int g, int b, int a)
{
   return ((uint32)(a & 0xff) << 24) | ((uint32)(r & 0xff) << 16) |
          ((uint32)(g & 0xff) << 8) | (uint32)(b & 0xff);
}

BOOL lgd3d_save_poly;
BOOL lgd3d_z_normal = TRUE;

static float fog_tabledensity;
static float fog_linear_distance;
static int fog_linear_table = TRUE;

typedef struct cliprect {
   float left, right, top, bot;
} cliprect;

cliprect lgd3d_clip;

#ifdef REALLY_EGREGIOUS_SPEW
#include <mprintf.h>
#define start(s) mprintf("tf%s",s)
#define end() mprint(".")
#else
#define start(s)
#define end()
#endif

double z2d = 1.0;
double w2d = 1.0;
// Per-vertex depth math; the EE has no double-precision FPU.
#ifdef DARK_PLATFORM_PS2
typedef float lgd3d_zreal;
#else
typedef double lgd3d_zreal;
#endif
static lgd3d_zreal z_near = 1.0;
static lgd3d_zreal z_far = 200.0;
static lgd3d_zreal inv_z_far = 1.0 / 200.0;
static lgd3d_zreal z1 = 200.0 / 199.0; // z_far / (z_far - z_near)
static lgd3d_zreal z2 = 200.0 / 199.0; // z_near * z_far / (z_far - z_near)
static lgd3d_zreal zbias = 0.0;
static lgd3d_zreal zbias_stack[LGD3D_ZBIAS_STACK_DEPTH];
static int zbias_stack_depth;
static BOOL zbuffer;
static BOOL zwrite;
static BOOL zcompare;

void lgd3d_clear_z_rect(int x0, int y0, int x1, int y1)
{
   RenderBackendClearDepthRect(x0, y0, x1, y1);
}

void lgd3d_set_z(float z)
{
   if (lgd3d_z_normal)
      z2d = z;
   else
      z2d = z1 - (z2 / z);

   w2d = 1.0 / z;
}

int lgd3d_is_zwrite_on(void)
{
    return zwrite;
}

int lgd3d_is_zcompare_on(void)
{
    return zcompare;
}

double lgd3d_set_zbias(double new_bias)
{
   double old_bias = zbias;
   z1 += old_bias - new_bias;
   zbias = new_bias;
   return old_bias;
}

void lgd3d_push_zbias_i(int nZBias)
{
   if (zbias_stack_depth >= LGD3D_ZBIAS_STACK_DEPTH)
   {
      Warning(("lgd3d: z-bias stack overflow\n"));
      return;
   }
   if (nZBias < 0 || nZBias > 16)
   {
      Warning(("lgd3d: z-bias %d outside supported range 0..16\n", nZBias));
      nZBias = nZBias < 0 ? 0 : 16;
   }
   zbias_stack[zbias_stack_depth++] = zbias;
   lgd3d_set_zbias(zbias + (double)nZBias / 65536.0);
}

void lgd3d_pop_zbias(void)
{
   if (zbias_stack_depth <= 0)
   {
      Warning(("lgd3d: z-bias stack underflow\n"));
      return;
   }
   lgd3d_set_zbias(zbias_stack[--zbias_stack_depth]);
}


void lgd3d_set_znearfar(double znear, double zfar)
{
   z_near = znear;
   z_far = zfar;
   inv_z_far = 1.0 / z_far;
   z1 = (zfar / (zfar - znear)) - zbias;
   z2 = znear * z1;
}

static float x_offset = 0.0f;
static float y_offset = 0.0f;

#define setxy(p, __sx, __sy) \
do { \
   fix _sx = __sx + 0x8000;       \
   fix _sy = __sy + 0x8000;       \
   if (_sx > grd_gc.clip.f.right) \
      _sx = grd_gc.clip.f.right;  \
   if (_sx < grd_gc.clip.f.left)  \
      _sx = grd_gc.clip.f.left;   \
   if (_sy > grd_gc.clip.f.bot)   \
      _sy = grd_gc.clip.f.bot;    \
   if (_sy < grd_gc.clip.f.top)   \
      _sy = grd_gc.clip.f.top;    \
   (p)->sx = fix_float(_sx)+x_offset; \
   (p)->sy = fix_float(_sy)+y_offset; \
} while (0)

#define setz(_dest, z, w) \
do { \
   sLgd3dVertex *__dest = _dest; \
   if (zlinear) \
      __dest->sz = (float)z2d; \
   else if (lgd3d_z_normal) \
      __dest->sz = (float)(z * inv_z_far); \
   else { \
      __dest->sz = (float)(z1 - z2 * w); \
      if (__dest->sz > 1.0f) \
         __dest->sz = 1.0f;  \
      else if (__dest->sz < 0.0f) \
         __dest->sz = 0.0f;  }\
   __dest->rhw = (float)(w);  \
} while (0)

#define setxyz(dest, src) \
do { \
   sLgd3dVertex *_dest = dest; \
   r3s_point *_src = src;         \
   fix _sx = _src->grp.sx + 0x8000; \
   fix _sy = _src->grp.sy + 0x8000; \
   if (_sx > grd_gc.clip.f.right) \
      _sx = grd_gc.clip.f.right;  \
   if (_sx < grd_gc.clip.f.left)  \
      _sx = grd_gc.clip.f.left;   \
   if (_sy > grd_gc.clip.f.bot)   \
      _sy = grd_gc.clip.f.bot;    \
   if (_sy < grd_gc.clip.f.top)   \
      _sy = grd_gc.clip.f.top;    \
   _dest->sx = fix_float(_sx)+x_offset; \
   _dest->sy = fix_float(_sy)+y_offset; \
   setz(_dest, _src->p.z, _src->grp.w); \
} while (0)

void lgd3d_set_offsets(int x, int y)
{
   x_offset = (float)x;
   y_offset = (float)y;
}

//
// Macros for internal use
//

#define make_scolor(pColor, c0, intensity) \
do { \
   ulong __c0 = (c0);                                          \
   float __i = (intensity);                                    \
   *(pColor) = ((ulong )((__c0 & 0xff) * __i)) +               \
             (((ulong )(((__c0 >> 8) & 0xff) * __i)) << 8) +   \
             (((ulong )(((__c0 >> 16) & 0xff) * __i)) << 16) + \
             (__c0 & 0xff000000);                              \
} while (0)

static BOOL lgd3d_blend = FALSE;
static BOOL lgd3d_trans = BMF_TRANS;
static int lgd3d_alpha = 255;
static BOOL lgd3d_iterated_alpha = FALSE;

void lgd3d_set_alpha(float alpha)
{
   lgd3d_alpha = (int)(alpha * 255.0f);

   if (lgd3d_alpha > 255)
      lgd3d_alpha = 255;
   if (lgd3d_alpha < 0)
      lgd3d_alpha = 0;
}

void lgd3d_set_iterated_alpha(BOOL enabled)
{
   lgd3d_iterated_alpha = enabled;
}

static int get_vertex_alpha(const g2s_point *point)
{
   float alpha = (float)lgd3d_alpha;

   if (lgd3d_iterated_alpha)
      alpha *= point->a;
   if (alpha > 255.0)
      return 255;
   if (alpha < 0.0)
      return 0;
   return (int)alpha;
}

static BOOL use_palette = TRUE;

void lgd3d_disable_palette(void)
{
   use_palette = FALSE;
}

void lgd3d_enable_palette(void)
{
   use_palette = TRUE;
}

static uint32 get_color(void)
{
   uint32 color;
   if (use_palette) {
      int index = grd_gc.fcolor&0xff;

      switch (grd_gc.fill_type) {
      default:
         Warning(("lgd3d: unsupported fill type: %i\n", grd_gc.fill_type));
      case FILL_NORM:
         break;
      case FILL_CLUT:
         index = ((uchar *)grd_gc.fill_parm)[index];
         break;
      case FILL_SOLID:
         index = (int)grd_gc.fill_parm;
      }

      // This hack effectively simulates the lighting table 
      // hacks done in flight2
      if (lgd3d_clut != NULL)
         index = lgd3d_clut[index];

      index *= 3;
      color = PackColor(grd_pal[index], grd_pal[index+1],
                        grd_pal[index+2], lgd3d_alpha);
   } else {
      switch (grd_gc.fill_type) {
      default:
         Warning(("lgd3d: unsupported fill type: %i\n", grd_gc.fill_type));
      case FILL_NORM:
         color = grd_gc.fcolor;
         break;
      case FILL_SOLID:
         color = (uint32)grd_gc.fill_parm;
      }
      color = (color&0xffffff) + (lgd3d_alpha<<24);
   }
   return color;
}

static uint32 fog_specular = 0xff000000;

void lgd3d_set_fog_level(float fl)
{
   fog_specular = PackColor(0, 0, 0, (int)((1.0f - fl) * 255.0f));
}

static uint32 fog_color = 0x00cc0000;
static BOOL fog_enabled = FALSE;

void lgd3d_set_fog_color(int r, int g, int b)
{
   if (r > 255)
      r = 255;
   else if (r <0)
      r = 0;
   if (g > 255)
      g = 255;
   else if (g <0)
      g = 0;
   if (b > 255)
      b = 255;
   else if (b <0)
      b = 0;

   // Fog color is part of queued draw state in the active rendering backend.  Submit
   // primitives using the old color before changing it.
   Flush();
   fog_color = PackColor(r, g, b, 0);
   put_mono('a');
   RenderBackendSetFog(fog_enabled, fog_color);
   put_mono('.');
}

static void SetTransparent(int flags);

void lgd3d_set_zcompare(BOOL val)
{
   if (zcompare == val)
      return;

   put_mono('b');
   Flush();
   put_mono('.');
   zcompare = val;
   RenderBackendSetDepth(zcompare, zwrite);
}

void lgd3d_set_zwrite(BOOL val)
{
   if (zwrite == val)
      return;

   put_mono('c');
   Flush();
   zwrite=val;
   RenderBackendSetDepth(zcompare, zwrite);
   put_mono('.');
}

void lgd3d_zclear(void)
{
   RenderBackendClearDepth();
}

void lgd3d_blend_normal(void)
{
   Flush();
   RenderBackendSetBlend(lgd3d_blend || lgd3d_trans ? kRenderBackendBlendAlpha : kRenderBackendBlendOpaque);
}

void lgd3d_blend_multiply(int blend_mode)
{
   Flush();
   RenderBackendSetBlend(blend_mode == BLEND_SRC_DEST ? kRenderBackendBlendMultiply : kRenderBackendBlendAdd);
}

//
//
// Library internal functions
//
//

void lgd3d_render_init(lgd3ds_device_info *info)
{
   zbuffer = info->flags&LGD3DF_ZBUFFER;
   fog_tabledensity = 0.025f;
   fog_linear_distance = 0.0f;
   zbias_stack_depth = 0;
   lgd3d_set_zbias(0.0);
   zwrite = FALSE;
   zcompare = FALSE;
   RenderBackendSetDepth(zcompare, zwrite);

   // force init
   lgd3d_trans = BMF_TRANS;
   SetTransparent(0);
}

void lgd3d_set_fog_enable(BOOL enable)
{
   put_mono('e');
   Flush();
   fog_enabled = enable;
   RenderBackendSetFog(enable, fog_color);
   put_mono('.');
}


//
// Called once per frame from lgd3d_start_frame() to initialize render state.
//

int num_polys, tri_index, num_poly_verts;
static int num_points;

void lgd3d_render_start_frame(void)
{
   num_points = num_polys = tri_index = num_poly_verts = 0;
   lgd3d_clip.left = fix_float(grd_gc.clip.f.left)+x_offset;
   lgd3d_clip.right = fix_float(grd_gc.clip.f.right)+x_offset;
   lgd3d_clip.top = fix_float(grd_gc.clip.f.top)+y_offset;
   lgd3d_clip.bot = fix_float(grd_gc.clip.f.bot)+y_offset;

   lgd3d_set_fog_enable(FALSE);
   lgd3d_set_fog_level(0.0);
}

void lgd3d_render_end_frame(void)
{
   Flush();
}

void lgd3d_set_fog_density(float density)
{
   fog_tabledensity = (float)(density * z_far);

   put_mono('f');
   Flush();
   put_mono('.');
}

int lgd3d_is_fog_on(void)
{
    return fog_enabled;
}

int lgd3d_use_linear_table_fog(int bUseIt)
{
    // The shared renderer evaluates legacy table fog per vertex, using the
    // reciprocal view-space depth carried by the transformed vertex.
    int old = fog_linear_table;
    int enabled = bUseIt != 0;
    if (old != enabled) {
       Flush();
       fog_linear_table = enabled;
    }
    return old;
}

void lgd3d_set_linear_fog_distance(float fDistance)
{
    // Dark's portal renderer specifies the distance where fog becomes fully
    // opaque.  A non-positive value disables the distance ramp and preserves
    // the per-vertex fog level supplied by legacy callers.
    float distance = fDistance > 0.0f ? fDistance : 0.0f;
    if (fog_linear_distance != distance) {
       Flush();
       fog_linear_distance = distance;
    }
}

void lgd3d_set_texture_level(int n)
{
   texture_level = (n != 0);
}

//
// Interface to texture manager
//


static void SetTransparent(int trans)
{
   // BMF_TRANS is a binary color key. FILL_BLEND textures instead carry
   // continuous alpha (cloud masks, water, overlays), so applying the
   // color-key alpha test to them discards valid values below 0.5. Do this
   // before the legacy state-cache early-out because fill type can change
   // while the bitmap flags remain identical.
   RenderBackendSetAlphaTest((trans & BMF_TRANS) != 0 &&
                           gr_get_fill_type() != FILL_BLEND);

   if (lgd3d_trans == (int )trans)
      return;

   lgd3d_trans = trans;
   // The fixed-function renderers could not combine color-keying with useful
   // bilinear filtering.  The modern backend converts the key to alpha and
   // performs the alpha test in its shader, so point-sampling cutout foliage
   // only creates severe crawling and hard silhouettes as the camera moves.
   RenderBackendSetSampler(0,
                         lgd3d_get_texture_wrapping(0),
                         TRUE);
   RenderBackendSetBlend((trans || lgd3d_blend) ? kRenderBackendBlendAlpha : kRenderBackendBlendOpaque);
}


static int next_id=TDRV_ID_INVALID;
static int modern_next_id1=TDRV_ID_INVALID;
static int modern_tex_id1=TDRV_ID_INVALID;

#define SetPoly() next_id = TDRV_ID_SOLID

void SetTextureId(int n)
{
   // The legacy manager exposes one callback bitmap globally.  Deferring a
   // callback until draw time loses the first bitmap when both multitexture
   // levels request a new upload before the draw.  Resolve it while the
   // manager's callback bitmap still identifies this texture and retain the
   // resulting concrete ID in the appropriate texture level.
   if (n == TDRV_ID_CALLBACK) {
      g_tmgr->set_texture_callback();
      return;
   }
   if (texture_level != 0) {
      modern_next_id1 = n;
      return;
   }
   next_id = n;
}

// used when a texture is released to make sure state is reset

static int tex_id=TDRV_ID_INVALID;

void lgd3d_reset_texture_bindings(void)
{
   next_id=tex_id=TDRV_ID_INVALID;
   modern_next_id1=modern_tex_id1=TDRV_ID_INVALID;
}

static void doPolySetup(int n)
{
   int trans = 0;
   Flush();
   if (n == TDRV_ID_SOLID) {
      RenderBackendBindTexture(0, NULL);
   } else {
      AssertMsg1((n>=0)&&(n<LGD3D_MAX_TEXTURES), "Invalid texture id: %i", n);
      RenderBackendBindTexture(0, g_legacyTextures[n]);
      if (g_legacyBitmaps[n] != NULL)
         trans = g_legacyBitmaps[n]->flags & (BMF_TRANS|BMF_TLUC);
   }
   SetTransparent(trans);
}

void UnsetTextureId(int n)
{
   if (n==tex_id) {
      doPolySetup(tex_id=TDRV_ID_SOLID);
   }
   if (n==modern_tex_id1) {
      Flush();
      modern_tex_id1=TDRV_ID_SOLID;
      modern_next_id1=TDRV_ID_SOLID;
      RenderBackendBindTexture(1,NULL);
   }
}

BOOL lgd3d_punt_d3d = FALSE;

static void prim_setup(void)
{
   if (lgd3d_punt_d3d)
      return;

   if (next_id == TDRV_ID_CALLBACK) {
      Flush();
      g_tmgr->set_texture_callback();
   }

   if (tex_id != next_id)
      doPolySetup(tex_id = next_id);
}

static void modern_setup_second_texture(void)
{
   int n;
   if (modern_tex_id1 == modern_next_id1)
      return;
   Flush();
   n = modern_tex_id1 = modern_next_id1;
   if (n == TDRV_ID_SOLID)
      RenderBackendBindTexture(1, NULL);
   else {
      AssertMsg1((n>=0)&&(n<LGD3D_MAX_TEXTURES), "Invalid lightmap id: %i", n);
      RenderBackendBindTexture(1, g_legacyTextures[n]);
   }
   RenderBackendSetSampler(1, lgd3d_get_texture_wrapping(1), TRUE);
}

static void ModernConvertVertex(sRenderBackendVertex *d, const sLgd3dVertex *s)
{
   d->x=s->sx; d->y=s->sy; d->z=s->sz; d->rhw=s->rhw;
   d->r=((s->color>>16)&255)/255.0f;
   d->g=((s->color>>8)&255)/255.0f;
   d->b=(s->color&255)/255.0f;
   d->a=((s->color>>24)&255)/255.0f;
   d->fog=((s->specular>>24)&255)/255.0f;
   if (fog_linear_table && fog_linear_distance > 0.0f) {
      float depth = s->rhw > 0.0f ? 1.0f / s->rhw : fog_linear_distance;
      float visibility = 1.0f - depth / fog_linear_distance;
      if (visibility < 0.0f)
         visibility = 0.0f;
      else if (visibility > 1.0f)
         visibility = 1.0f;
      d->fog *= visibility;
   }
   d->u0=s->tu; d->v0=s->tv; d->u1=d->v1=0.0f;
}

#include <ps2zone.h>

static void ModernMaterialDraw(int primitive, sRenderBackendVertex *vertices, int count, BOOL second)
{
   grs_bitmap *bitmap = tex_id >= 0 && tex_id < LGD3D_MAX_TEXTURES ? g_legacyBitmaps[tex_id] : NULL;
   const sTextureMaterial *material = ResMaterialGet(bitmap);
   float u = 1;
   float v = 1;
   int i;
   BOOL wrap = lgd3d_get_texture_wrapping(0);
   if (!material)
   {
      RenderBackendDraw(primitive, vertices, count, second);
      return;
   }

   ResMaterialUvScale(bitmap, &u, &v);
   if (u != 1 || v != 1)
   {
      for (i = 0; i < count; ++i)
      {
         vertices[i].u0 *= u;
         vertices[i].v0 *= v;
      }
   }
   RenderBackendPushDrawState();
   if (material->uvClamp >= 0 && !ResMaterialIsTerrain(bitmap))
      wrap = !material->uvClamp;
   RenderBackendSetSampler(0, wrap, TRUE);
   if (material->fullAlpha == 1 && material->forceOpaque != 1)
   {
      RenderBackendSetAlphaTest(FALSE);
      RenderBackendSetBlend(kRenderBackendBlendAlpha);
   }
   RenderBackendDraw(primitive, vertices, count, second);
   if (primitive == kRenderBackendTriangles && material->illumination > 0)
   {
      void *illumination = LegacyMaterialIllumination(bitmap);
      if (illumination)
      {
         // illum_map is an unlit SRC_ALPHA/ONE pass over the base surface.
         sRenderBackendVertex *glow = (sRenderBackendVertex *)temp_malloc(count * sizeof(*glow));
         memcpy(glow, vertices, count * sizeof(*glow));
         for (i = 0; i < count; ++i)
         {
            glow[i].r = 1;
            glow[i].g = 1;
            glow[i].b = 1;
            glow[i].a *= material->illumination;
         }
         RenderBackendBindTexture(0, illumination);
         RenderBackendSetAlphaTest(FALSE);
         RenderBackendSetDepth(zcompare, FALSE);
         RenderBackendSetBlend(kRenderBackendBlendAdd);
         RenderBackendDraw(primitive, glow, count, FALSE);
         temp_free(glow);
      }
   }
   RenderBackendPopDrawState();
}

#ifdef DARK_PLATFORM_PS2
// Single-texture triangles go to the GS backend's VU1 path as lgd3d
// vertices (gs_backend.c, Ps2GsDrawLgd3d): no sRenderBackendVertex copy.
extern int Ps2GsDrawLgd3d(const void *vertices, const unsigned short *indices, int count,
                          int fogLinear, float fogDist);
extern int Ps2GsDrawLgd3dMT(const void *vertices, const unsigned short *indices, int count,
                            int fogLinear, float fogDist, int fan);
extern int g_ps2WorldFan;
#define PS2_VU_FAN_MAX 42   // VU_BATCH in gs_backend.c
static int ps2_vu_draw(const sLgd3dVertex *src, const ushort *indices, int count)
{
   grs_bitmap *bitmap = tex_id >= 0 && tex_id < LGD3D_MAX_TEXTURES ? g_legacyBitmaps[tex_id] : NULL;
   if (ResMaterialGet(bitmap))
      return 0;
   return Ps2GsDrawLgd3d(src, indices, count, fog_linear_table, fog_linear_distance);
}
#endif

static void ModernSubmitList(int primitive, int n, const sLgd3dVertex *src)
{
   int i;
   sRenderBackendVertex *dst=(sRenderBackendVertex *)temp_malloc(n*sizeof(*dst));
   for(i=0;i<n;++i) ModernConvertVertex(&dst[i],&src[i]);
   ModernMaterialDraw(primitive, dst, n, FALSE);
   temp_free(dst);
}

static void ModernSubmitFan(int n, const sLgd3dVertex *src)
{
   int i,j=0,count=(n-2)*3;
   sRenderBackendVertex *dst;
   if(n<3)return;
#ifdef DARK_PLATFORM_PS2
   if (n <= 64) {
      ushort fan[3 * 62];
      for (i = 2; i < n; ++i) {
         fan[j++] = 0; fan[j++] = (ushort)(i - 1); fan[j++] = (ushort)i;
      }
      if (ps2_vu_draw(src, fan, count))
         return;
      j = 0;
   }
#endif
   dst=(sRenderBackendVertex *)temp_malloc(count*sizeof(*dst));
   for(i=2;i<n;++i) {
      ModernConvertVertex(&dst[j++],&src[0]);
      ModernConvertVertex(&dst[j++],&src[i-1]);
      ModernConvertVertex(&dst[j++],&src[i]);
   }
   ModernMaterialDraw(kRenderBackendTriangles, dst, count, FALSE);
   temp_free(dst);
}

static void ModernSubmitIndexed(int count,const ushort *indices,const sLgd3dVertex *src)
{
   int i;
#ifdef DARK_PLATFORM_PS2
   if (ps2_vu_draw(src, indices, count))
      return;
#endif
   sRenderBackendVertex *dst=(sRenderBackendVertex *)temp_malloc(count*sizeof(*dst));
   for(i=0;i<count;++i)ModernConvertVertex(&dst[i],&src[indices[i]]);
   ModernMaterialDraw(kRenderBackendTriangles, dst, count, FALSE);
   temp_free(dst);
}

static void do_points(int n, sLgd3dVertex *vlist)
{
   if (lgd3d_punt_d3d) return;
   prim_setup(); ModernSubmitList(kRenderBackendPoints,n,vlist);
}

//
// guts of all polygon drawing routines
//

static void do_trifan(int n, sLgd3dVertex *vlist)
{
   AssertMsg(next_id>TDRV_ID_INVALID, "Current Texture is invalid!");
   if (lgd3d_punt_d3d) return;
   prim_setup(); ModernSubmitFan(n,vlist);
}

// 50 in the original; a mesh or MD model of ~80 visible vertices then
// needs several draws even without a state change, and each draw costs a
// VU state block and texture checks (~10 us on the PS2).
#define MAX_POLY_VERTS 256
#ifdef DARK_PLATFORM_PS2
// PS2: the polygon buffer (8 KB, as big as the EE's whole data cache) and
// its index list live in the 16 KB scratchpad by default: written per
// vertex here and read back once by the VU1 packer, so in RAM they evicted
// the model and world data around them.  The HUD overlay scan
// (gs_backend.c scan_rows_dma) also uses the scratchpad; it asks
// Ps2LgdSprBusy() and scans by CPU while polygons are pending there.
// `!lgdspr 0` keeps them in RAM.
static sLgd3dVertex ram_poly_vertex_buffer[MAX_POLY_VERTS];
static ushort ram_tri_index_buffer[3*MAX_POLY_VERTS];
#define SPR_POLY_VERTS ((sLgd3dVertex *)0x70000000)
#define SPR_TRI_INDEX ((ushort *)(0x70000000 + MAX_POLY_VERTS * sizeof(sLgd3dVertex)))
static sLgd3dVertex *poly_vertex_buffer = SPR_POLY_VERTS;
static ushort *tri_index_buffer = SPR_TRI_INDEX;
int Ps2LgdSprBusy(void)
{
   return poly_vertex_buffer == SPR_POLY_VERTS && num_poly_verts > 0;
}
#else
sLgd3dVertex poly_vertex_buffer[MAX_POLY_VERTS];
ushort tri_index_buffer[3*MAX_POLY_VERTS];
#endif

static void flush_polys(void)
{
   if (!num_polys)
      return;

   PS2_ZONE_BEGIN(zf);
   PS2_ZONE_COUNT("l:flushedpolys", num_polys);   // TEMP
   if (!lgd3d_punt_d3d) {
      if(num_polys==1)ModernSubmitFan(num_poly_verts,poly_vertex_buffer);
      else ModernSubmitIndexed(tri_index,tri_index_buffer,poly_vertex_buffer);
   }
   PS2_ZONE_END(zf, "l:flushpolys");
   {  // TEMP: flushes while a MD model is drawn
      extern int g_ps2InMdRender;
      if (g_ps2InMdRender) PS2_ZONE_COUNT("l:flushmd", 1);
   }

   num_polys = tri_index = num_poly_verts = 0;
}

#ifdef DARK_PLATFORM_PS2
// `!lgdspr`: switch the polygon buffer between scratchpad and RAM.
void Ps2LgdSetSpr(int on)
{
   flush_polys();
   poly_vertex_buffer = on ? SPR_POLY_VERTS : ram_poly_vertex_buffer;
   tri_index_buffer = on ? SPR_TRI_INDEX : ram_tri_index_buffer;
}
#endif

#define MAX_POINTS 50
sLgd3dVertex point_buffer[MAX_POINTS];

static void flush_points(void)
{
   if (!num_points)
      return;

   if (!lgd3d_punt_d3d) {
      ModernSubmitList(kRenderBackendPoints,num_points,point_buffer);
   }
   num_points = 0;
}

static void flush_primitives(void)
{
   flush_points();
   flush_polys();
   primitives_pending = FALSE;
}

void lgd3d_render_flush(void)
{
   Flush();
}


static sLgd3dVertex *PolyMalloc(int n)
{
   sLgd3dVertex *retval;
   int i;

   if (lgd3d_punt_buffer)
      return (sLgd3dVertex *)temp_malloc(n*sizeof(sLgd3dVertex));

   prim_setup();

   if (num_poly_verts + n > MAX_POLY_VERTS)
      flush_polys();

   AssertMsg(num_poly_verts + n <= MAX_POLY_VERTS, "PolyMalloc(): poly too large!");

   retval = &poly_vertex_buffer[num_poly_verts];

   // Do the fan index thing...
   tri_index_buffer[tri_index] = num_poly_verts;
   tri_index_buffer[tri_index+1] = num_poly_verts+1;
   tri_index_buffer[tri_index+2] = num_poly_verts+2;
   tri_index+=3;
   for (i=3; i<n; i++)
   {
      tri_index_buffer[tri_index] = num_poly_verts;
      tri_index_buffer[tri_index+1] = num_poly_verts+i-1;
      tri_index_buffer[tri_index+2] = num_poly_verts+i;
      tri_index+=3;
   }

   num_polys++;
   num_poly_verts += n;
   primitives_pending = TRUE;

   return retval;
}

static void PolyFree(int n, sLgd3dVertex *vlist)
{
   if (!lgd3d_punt_buffer)
      return;

   do_trifan(n, vlist);
   temp_free(vlist);
}

static sLgd3dVertex *PointMalloc(int n)
{
   sLgd3dVertex *retval;

   if (lgd3d_punt_buffer)
      return (sLgd3dVertex *)temp_malloc(n*sizeof(sLgd3dVertex));

   prim_setup();
   if (num_points + n > MAX_POINTS)
      flush_points();

   AssertMsg(num_points + n <= MAX_POINTS, "PointMalloc(): too many points!");

   retval = &point_buffer[num_points];

   num_points += n;
   primitives_pending = TRUE;

   return retval;
}

static void PointFree(int n, sLgd3dVertex *vlist)
{
   if (!lgd3d_punt_buffer)
      return;

   do_points(n, vlist);
   temp_free(vlist);
}


static BOOL zlinear = FALSE;
void lgd3d_set_zlinear(BOOL lin)
{
   zlinear = lin;
}

void lgd3d_set_blend(BOOL blend_enable)
{
   put_mono('k');
   if (lgd3d_blend != blend_enable) {
      lgd3d_blend = blend_enable;
      Flush();
      RenderBackendSetBlend((blend_enable||lgd3d_trans) ? kRenderBackendBlendAlpha : kRenderBackendBlendOpaque);
   }
   put_mono('.');
}

void lgd3d_draw_line(r3s_point *p0, r3s_point *p1)
{
   fix x10, y10;
   sLgd3dVertex *vlist;
   int i, save_id;
   uint32 c=get_color();
   fix temp, left, right, top, bot;
   float x0, x1, y0, y1;

   left = grd_gc.clip.f.left;
   right = grd_gc.clip.f.right;
   top = grd_gc.clip.f.top;
   bot = grd_gc.clip.f.bot;

   if (bot - top < FIX_UNIT)
      return;

   if (right - left < FIX_UNIT)
      return;

   save_id = next_id;

   SetPoly();

   vlist = PolyMalloc(4);

   for (i=0; i<4; i++) {
      vlist[i].color = c;
      vlist[i].specular = fog_specular;
      setz(&vlist[i], p0->p.z, p0->grp.w);
      vlist[i].tu = vlist[i].tv = 0.0;
   }

   x10 = p1->grp.sx - p0->grp.sx;
   y10 = p1->grp.sy - p0->grp.sy;
   if (x10 < 0) x10 = -x10;
   if (y10 < 0) y10 = -y10;

   if (y10 > x10) {
      left += 0x8000;
      right -= 0x8000;

      if (p0->grp.sy > p1->grp.sy) {
         r3s_point *tmp = p0;
         p0 = p1;
         p1 = tmp;
      }
   } else {
      top += 0x8000;
      bot -= 0x8000;
      if (p0->grp.sx > p1->grp.sx) {
         r3s_point *tmp = p0;
         p0 = p1;
         p1 = tmp;
      }
   }

   temp = p0->grp.sx + 0x8000;
   if (temp < left)
      temp = left;
   if (temp > right)
      temp = right;
   x0 = fix_float(temp)+x_offset;

   temp = p1->grp.sx + 0x8000;
   if (temp < left)
      temp = left;
   if (temp > right)
      temp = right;
   x1 = fix_float(temp)+x_offset;

   temp = p0->grp.sy + 0x8000;
   if (temp < top)
      temp = top;
   if (temp > bot)
      temp = bot;
   y0 = fix_float(temp)+y_offset;

   temp = p1->grp.sy + 0x8000;
   if (temp < top)
      temp = top;
   if (temp > bot)
      temp = bot;
   y1 = fix_float(temp)+y_offset;

   if (y10 > x10) {
      vlist[0].sx = x0 - 0.5f;
      vlist[1].sx = x0 + 0.5f;
      vlist[2].sx = x1 + 0.5f;
      vlist[3].sx = x1 - 0.5f;
      vlist[0].sy = y0;
      vlist[1].sy = y0;
      vlist[2].sy = y1;
      vlist[3].sy = y1;
   } else {
      vlist[0].sy = y0 + 0.5f;
      vlist[1].sy = y0 - 0.5f;
      vlist[2].sy = y1 - 0.5f;
      vlist[3].sy = y1 + 0.5f;
      vlist[0].sx = x0;
      vlist[1].sx = x0;
      vlist[2].sx = x1;
      vlist[3].sx = x1;
   }

   PolyFree(4, vlist);
   next_id = save_id;
}

static grs_bitmap *hack_light_bm = NULL;
static ushort hack_light_alpha_pal[16] =
{
   0x0fff, 0x1fff, 0x2fff, 0x3fff, 0x4fff, 0x5fff, 0x6fff, 0x7fff,
   0x8fff, 0x9fff, 0xafff, 0xbfff, 0xcfff, 0xdfff, 0xefff, 0xffff,
};

void lgd3d_render_shutdown(void)
{
   if (hack_light_bm != NULL) {
      lgd3d_unload_texture(hack_light_bm);
      gr_free(hack_light_bm);
      hack_light_bm = NULL;
   }
}


static void init_hack_light_bm(void)
{
   uchar *bits;
   int i,j;

   hack_light_bm = gr_alloc_bitmap(BMT_FLAT8, BMF_TLUC, 32, 32);
   bits = hack_light_bm->bits;
   for (i=0; i<32; i++) {
      for (j=0; j<32; j++) {
         float alpha = 8.0f * 16.0f / ((i-15.5f)*(i-15.5f) + (j-15.5f)*(j-15.5f));
         uchar val;
         if (alpha > 15.0f)
            val = 15;
         else {
            val = (uchar)alpha;
         }
         bits[j] = val;
      }
      bits += 32;
   }
}


// u0/v0/du/dv place the quad's 0..1 texture range inside bm, so that
// several light bitmaps can share one texture (no flush between quads).
static void do_quad_light(r3s_point *p, float r, grs_bitmap *bm,
                          float u0, float v0, float du, float dv)
{
   float x = fix_float(p->grp.sx)+x_offset;
   float y = fix_float(p->grp.sy)+y_offset;
   float x_right, x_left, y_top, y_bot;
   float u_right, u_left, v_top, v_bot;
   sLgd3dVertex *vl;
   uint32 c;

   if ((x+r < lgd3d_clip.left) || (x-r > lgd3d_clip.right) ||
       (y+r < lgd3d_clip.top) || (y-r > lgd3d_clip.bot))
      return;

   c = get_color()|0xff000000;

   gr_set_fill_type(FILL_BLEND);
   lgd3d_set_alpha_pal(hack_light_alpha_pal);
   lgd3d_set_texture(bm);

   x_right = x+r; x_left = x-r;
   u_left = 0; u_right = 1.0f;
   if (x_left < lgd3d_clip.left) {
      u_left = (lgd3d_clip.left - x_left) / (2*r);
      x_left = lgd3d_clip.left;
   }
   if (x_right > lgd3d_clip.right) {
      u_right = u_left + (u_right - u_left)*(lgd3d_clip.right - x_left) / (x_right - x_left);
      x_right = lgd3d_clip.right;
   }
   y_bot = y+r; y_top = y-r;
   v_top = 0; v_bot = 1.0f;
   if (y_top < lgd3d_clip.top) {
      v_top = (lgd3d_clip.top - y_top) / (2*r);
      y_top = lgd3d_clip.top;
   }
   if (y_bot > lgd3d_clip.bot) {
      v_bot = v_top + (1.0f - v_top)*(lgd3d_clip.bot - y_top) / (y_bot - y_top);
      y_bot = lgd3d_clip.bot;
   }
   u_left = u0 + u_left * du;  u_right = u0 + u_right * du;
   v_top  = v0 + v_top * dv;   v_bot   = v0 + v_bot * dv;
#ifdef DARK_PLATFORM_PS2
   {  // one GS sprite (gs_backend.c Ps2GsDrawSprite) instead of a quad
      extern int Ps2GsDrawSprite(const void *a, const void *b, int fogLinear, float fogDist);
      grs_bitmap *tb;
      sLgd3dVertex q[2];
      prim_setup();
      tb = tex_id >= 0 && tex_id < LGD3D_MAX_TEXTURES ? g_legacyBitmaps[tex_id] : NULL;
      if (!lgd3d_punt_d3d && !lgd3d_punt_buffer && !ResMaterialGet(tb)) {
         Flush();
         q[0].sx = x_left; q[0].sy = y_top; q[0].tu = u_left; q[0].tv = v_top;
         q[0].color = c; q[0].specular = fog_specular;
         setz(&q[0], p->p.z, p->grp.w);
         q[1] = q[0];
         q[1].sx = x_right; q[1].sy = y_bot; q[1].tu = u_right; q[1].tv = v_bot;
         if (Ps2GsDrawSprite(&q[0], &q[1], fog_linear_table, fog_linear_distance)) {
            gr_set_fill_type(FILL_NORM);   // as the end of this function
            return;
         }
      }
   }
#endif
   vl = PolyMalloc(4);

   vl[0].tu = u_left;
   vl[0].tv = v_top;
   vl[0].sx = x_left;
   vl[0].sy = y_top;
   vl[0].color = c;
   vl[0].specular = fog_specular;
   setz(&vl[0], p->p.z, p->grp.w);
   vl[1].tu = u_right;
   vl[1].tv = v_top;
   vl[1].sx = x_right;
   vl[1].sy = y_top;
   vl[1].color = c;
   vl[1].specular = fog_specular;
   setz(&vl[1], p->p.z, p->grp.w);
   vl[2].tu = u_right;
   vl[2].tv = v_bot;
   vl[2].sx = x_right;
   vl[2].sy = y_bot;
   vl[2].color = c;
   vl[2].specular = fog_specular;
   setz(&vl[2], p->p.z, p->grp.w);
   vl[3].tu = u_left;
   vl[3].tv = v_bot;
   vl[3].sx = x_left;
   vl[3].sy = y_bot;
   vl[3].color = c;
   vl[3].specular = fog_specular;
   setz(&vl[3], p->p.z, p->grp.w);

   PolyFree(4, vl);

   gr_set_fill_type(FILL_NORM);
}

int lgd3d_draw_point(r3s_point *p)
{
   fix sx = p->grp.sx + 0x8000;
   fix sy = p->grp.sy + 0x8000;
   sLgd3dVertex *vp;
   uint32 c=get_color()|0xff000000;
   int save_id;

   if ((sx > grd_gc.clip.f.right) || (sx < grd_gc.clip.f.left) ||
       (sy > grd_gc.clip.f.bot) || (sy < grd_gc.clip.f.top))
      return CLIP_ALL;

   save_id = next_id;
   SetPoly();

   vp = PointMalloc(1);
   vp->sx = fix_float(sx) + x_offset;
   vp->sy = fix_float(sy) + y_offset;
   vp->color = c;
   vp->specular = fog_specular;
   setz(vp, p->p.z, p->grp.w);

   PointFree(1, vp);

   next_id = save_id;
   return CLIP_NONE;
}

int lgd3d_draw_point_alpha(r3s_point *p, float alpha)
{
   fix sx = p->grp.sx + 0x8000;
   fix sy = p->grp.sy + 0x8000;
   sLgd3dVertex *vp;
   uint32 c=get_color()&0xffffff;
   int save_id;

   if ((sx > grd_gc.clip.f.right) || (sx < grd_gc.clip.f.left) ||
       (sy > grd_gc.clip.f.bot) || (sy < grd_gc.clip.f.top))
      return CLIP_ALL;

   c += ((int) (255 * alpha)) << 24;

   save_id = next_id;
   SetPoly();

   vp = PointMalloc(1);
   vp->sx = fix_float(sx) + x_offset;
   vp->sy = fix_float(sy) + y_offset;
   vp->color = c;
   vp->specular = fog_specular;
   setz(vp, p->p.z, p->grp.w);

   PointFree(1, vp);

   next_id = save_id;
   return CLIP_NONE;
}


void lgd3d_hack_light(r3s_point *p, float r)
{
   if (r <= 1.0) {
      lgd3d_draw_point(p);
   } else {
      if (hack_light_bm == NULL)
         init_hack_light_bm();

      do_quad_light(p,r, hack_light_bm, 0.0f, 0.0f, 1.0f, 1.0f);
   }
}

void lgd3d_hack_light_extra(r3s_point *p, float r, grs_bitmap *bm)
{
   if (r <= 1.0) {
      float alpha = r*r;
      // scale by the overall alpha for this guy: what a hack:
   alpha *= bm->bits[bm->row*(bm->h>>1) + (bm->w>>1)] / 15.0f;
      lgd3d_draw_point(p);
   } else
      do_quad_light(p,r,bm, 0.0f, 0.0f, 1.0f, 1.0f);
}

// As lgd3d_hack_light_extra, but the quad samples the rectangle
// (u0,v0)-(u0+du,v0+dv) of atlas instead of all of bm.  bm still gives
// the alpha for the point case.
#ifdef DARK_PLATFORM_PS2
// Particle groups as GS sprites (pgroup.c): do_quad_light's state is set
// once per group here, then every particle goes straight to the GS
// (gs_backend.c Ps2GsSpriteBegin/Ps2GsSpriteFast). *color receives the
// colour do_quad_light would use for the current r3 colour.
extern int Ps2GsSpriteBegin(void);
extern void Ps2GsSpriteFast(float x0, float y0, float x1, float y1,
                            float u0, float v0, float u1, float v1,
                            float sz, float rhw, uint32 col, uint32 fogA,
                            int fogLinear, float fogDist);

BOOL lgd3d_ps2_sprites_begin(grs_bitmap *bm, uint32 *color)
{
   grs_bitmap *tb;
   if (lgd3d_punt_d3d || lgd3d_punt_buffer)
      return FALSE;
   *color = get_color()|0xff000000;
   gr_set_fill_type(FILL_BLEND);
   lgd3d_set_alpha_pal(hack_light_alpha_pal);
   lgd3d_set_texture(bm);
   prim_setup();
   tb = tex_id >= 0 && tex_id < LGD3D_MAX_TEXTURES ? g_legacyBitmaps[tex_id] : NULL;
   if (lgd3d_punt_d3d || ResMaterialGet(tb)) {
      gr_set_fill_type(FILL_NORM);
      return FALSE;
   }
   Flush();
   if (!Ps2GsSpriteBegin()) {
      gr_set_fill_type(FILL_NORM);
      return FALSE;
   }
   return TRUE;
}

void lgd3d_ps2_sprites_end(void)
{
   gr_set_fill_type(FILL_NORM);
}

// One particle as do_quad_light draws it (r > 1).
void lgd3d_ps2_sprite(const r3s_point *p, float r, float u0, float v0,
                      float du, float dv, uint32 c)
{
   float x = fix_float(p->grp.sx)+x_offset;
   float y = fix_float(p->grp.sy)+y_offset;
   float x_right, x_left, y_top, y_bot;
   float u_right, u_left, v_top, v_bot;
   float sz, w = p->grp.w;

   if ((x+r < lgd3d_clip.left) || (x-r > lgd3d_clip.right) ||
       (y+r < lgd3d_clip.top) || (y-r > lgd3d_clip.bot))
      return;

   x_right = x+r; x_left = x-r;
   u_left = 0; u_right = 1.0f;
   if (x_left < lgd3d_clip.left) {
      u_left = (lgd3d_clip.left - x_left) / (2*r);
      x_left = lgd3d_clip.left;
   }
   if (x_right > lgd3d_clip.right) {
      u_right = u_left + (u_right - u_left)*(lgd3d_clip.right - x_left) / (x_right - x_left);
      x_right = lgd3d_clip.right;
   }
   y_bot = y+r; y_top = y-r;
   v_top = 0; v_bot = 1.0f;
   if (y_top < lgd3d_clip.top) {
      v_top = (lgd3d_clip.top - y_top) / (2*r);
      y_top = lgd3d_clip.top;
   }
   if (y_bot > lgd3d_clip.bot) {
      v_bot = v_top + (1.0f - v_top)*(lgd3d_clip.bot - y_top) / (y_bot - y_top);
      y_bot = lgd3d_clip.bot;
   }
   u_left = u0 + u_left * du;  u_right = u0 + u_right * du;
   v_top  = v0 + v_top * dv;   v_bot   = v0 + v_bot * dv;

   if (zlinear)   // as setz
      sz = (float)z2d;
   else if (lgd3d_z_normal)
      sz = (float)(p->p.z * inv_z_far);
   else
      sz = (float)(z1 - z2 * w);   // clamped by the backend
   Ps2GsSpriteFast(x_left, y_top, x_right, y_bot, u_left, v_top, u_right, v_bot,
                   sz, w, c, fog_specular >> 24, fog_linear_table, fog_linear_distance);
}
#endif

void lgd3d_hack_light_extra_uv(r3s_point *p, float r, grs_bitmap *bm, grs_bitmap *atlas,
                               float u0, float v0, float du, float dv)
{
   if (r <= 1.0)
      lgd3d_hack_light_extra(p, r, bm);
   else
      do_quad_light(p, r, atlas, u0, v0, du, dv);
}

//
// r3d-like api
//

static int lgd3d_poly(int n, r3s_point **ppl)
{
   sLgd3dVertex *vlist;
   int j;
   uint32 c = get_color();

   vlist = PolyMalloc(n);
   for (j=0; j<n; j++) {
      vlist[j].color = c;
      vlist[j].specular = fog_specular;
      setxyz(&vlist[j], ppl[j]);
   }

   PolyFree(n, vlist);

   return CLIP_NONE;
}

static int lgd3d_spoly(int n, r3s_point **ppl)
{
   sLgd3dVertex *vlist;
   int j;
   uint32 c0 = get_color();

//   if (grd_gc.fill_type == FILL_CLUT)
//      Warning(("lgd3d_spoly in FILL_CLUT mode!\n"));

   vlist = PolyMalloc(n );
   for (j=0; j<n; j++) {
      float i;

      i = ppl[j]->grp.i;
      if (i>1.0) i = 1.0;
      make_scolor(&vlist[j].color, c0, i);
      vlist[j].specular = fog_specular;
      setxyz(&vlist[j], ppl[j]);
   }

   PolyFree(n, vlist);

   return CLIP_NONE;
}

static int lgd3d_rgb_poly(int n, r3s_point **ppl)
{
   sLgd3dVertex *vlist;
   int j;
   uint32 c0 = get_color();
   int rc,gc,bc;
   rc = (c0 >> 16) & 255;
   gc = (c0 >>  8) & 255;
   bc = (c0 >>  0) & 255;

   start("l");
   vlist = PolyMalloc(n);
   for (j=0; j<n; j++) {
      int r,g,b;
      g2s_point *g2p = (g2s_point *) &ppl[j]->grp;
      r = (int)(rc*g2p->i); if (r>255) r = 255;
      g = (int)(gc*g2p->h); if (g>255) g = 255;
      b = (int)(bc*g2p->d); if (b>255) b = 255;
      vlist[j].color = PackColor(r, g, b, get_vertex_alpha(g2p));
      vlist[j].specular = fog_specular;
      setxyz(&vlist[j], ppl[j]);
   }

   PolyFree(n, vlist);

   end();
   return CLIP_NONE;
}

int lgd3d_lit_trifan(int n, r3s_point **ppl)
{
   sLgd3dVertex *vlist;
   int j;
   uint32 c0 = (lgd3d_alpha << 24) + 0xffffff;

   start("l");
   vlist = PolyMalloc(n);
   for (j=0; j<n; j++) {
      float u,v,i;
      u = ppl[j]->grp.u;
      v = ppl[j]->grp.v;
      i = ppl[j]->grp.i;
      if (i>1.0) i = 1.0;
      vlist[j].tu = u; 
      vlist[j].tv = v;
      make_scolor(&vlist[j].color, c0, i);
      vlist[j].specular = fog_specular;
      setxyz(&vlist[j], ppl[j]);
   }

   PolyFree(n, vlist);

   end();
   return CLIP_NONE;
}

static int lgd3d_rgblit_trifan(int n, r3s_point **ppl)
{
   sLgd3dVertex *vlist;
   int j;

   start("l");
   vlist = PolyMalloc(n);
   for (j=0; j<n; j++) {
      float u,v;
      int r,g,b;
      g2s_point *g2p = (g2s_point *) &ppl[j]->grp;
      u = ppl[j]->grp.u;
      v = ppl[j]->grp.v;
      vlist[j].tu = u; 
      vlist[j].tv = v;
      r = (int)(255*g2p->i); if (r>255) r = 255; else if (r<0) r = 0;
      g = (int)(255*g2p->h); if (g>255) g = 255; else if (g<0) g = 0;
      b = (int)(255*g2p->d); if (b>255) b = 255; else if (b<0) b = 0;
      vlist[j].color = PackColor(r, g, b, get_vertex_alpha(g2p));
      vlist[j].specular = fog_specular;
      setxyz(&vlist[j], ppl[j]);
   }

   PolyFree(n, vlist);

   end();
   return CLIP_NONE;
}

#ifdef DARK_PLATFORM_PS2
// PS2: one MD model polygon straight from the model's buffers into the
// polygon buffer (md/render.c md_render_pgon), instead of md writing light
// and u/v into the r3 points and r3_draw_poly -> lgd3d_convert -> the
// lgd3d_*trifan/_poly function reading them back.  Same arithmetic as
// those functions: bm != NULL is lgd3d_rgblit_trifan (rgb lit),
// lgd3d_lit_trifan (mono lit) or lgd3d_trifan (unlit); bm == NULL is
// lgd3d_rgb_poly, lgd3d_spoly or lgd3d_poly with the current colour.
// uv: 2 floats per corner (textured only); lit: 3 (rgb) or 1 float per
// corner, NULL = unlit.  The caller guarantees no clipping is needed.
// Returns 0 when it cannot draw (the caller takes the r3 path).
static grs_bitmap *ps2_md_bm;
static int ps2_md_id = TDRV_ID_INVALID;
static int ps2_md_mat;   // ps2_md_bm has a material (VU1 path skipped)

// Start of a model: forget the texture remembered from the last one.
void lgd3d_ps2_md_begin(void)
{
   ps2_md_bm = NULL;
   ps2_md_id = TDRV_ID_INVALID;
}

// VU1 model path (gs_backend.c Ps2GsDrawMdPoly, `!mdvu`): the polygon's
// r3 points are projected by VU1 with setxyz's arithmetic, set up here per
// model: ok = r3 is in projection space; xoff, yoff = r3's screen offsets
// (fix).  Only without lgd3d's linear z (2d mode).
extern int g_ps2MdVu;
extern int Ps2GsDrawMdPoly(int n, const float *const *pts, const float *uv, const uint32 *col,
                           const float *proj, int fogLinear, float fogDist);
static int ps2_md_proj_ok;
static float ps2_md_proj[8];
#define PS2_MD_VU_MAX 16

// setxyz's arithmetic as VU1 constants (vu1_lgd3d.vsm, model entry):
// kx, ky, kz, kw, cx, cy, cz; [7] (fog level) is set per draw.  0 with
// lgd3d's linear z.
static int ps2_calc_proj(float *proj, long xoff, long yoff)
{
   if (zlinear)
      return 0;
   proj[0] = proj[1] = 1.0f / 65536.0f;
   if (lgd3d_z_normal) {
      proj[2] = (float)inv_z_far; proj[3] = 0.0f; proj[6] = 0.0f;
   } else {
      proj[2] = 0.0f; proj[3] = -(float)z2; proj[6] = (float)z1;
   }
   proj[4] = (float)(xoff + 0x8000) / 65536.0f + x_offset;
   proj[5] = (float)(yoff + 0x8000) / 65536.0f + y_offset;
   return 1;
}

void lgd3d_ps2_md_proj(int ok, long xoff, long yoff)
{
   ps2_md_proj_ok = ok && ps2_calc_proj(ps2_md_proj, xoff, yoff);
}

// A lightmapped world polygon whose u/v VU1 computes (ptdrawhw.c,
// gs_backend.c Ps2GsDrawWorldFan): lgd3d_TrifanMTD's state setup, then the
// corners' r3 points (ppl), world points (wp) and the polygon's texture
// mapping (fc).  Returns 0 when it cannot (the caller computes the u/v and
// takes lgd3d_TrifanMTD).  r3 must be in projection space.
extern int g_ps2WorldVu;
extern int Ps2GsDrawWorldFan(int n, const float *const *wp, const float *const *pp,
                             const float *fc, const float *proj, uint32 color,
                             int fogLinear, float fogDist);
extern fix r3d_x_off, r3d_y_off;   // r3d/space.c

int lgd3d_ps2_world_fan(int n, r3s_point **ppl, const float *const *wp, const float *fc)
{
   const float *pp[64];
   float proj[8];
   int i;
   if (!g_ps2WorldVu || lgd3d_punt_d3d || lgd3d_punt_buffer || n > 64)
      return 0;
   prim_setup();
   modern_setup_second_texture();
   if (ResMaterialGet(tex_id >= 0 && tex_id < LGD3D_MAX_TEXTURES ? g_legacyBitmaps[tex_id] : NULL))
      return 0;
   if (!ps2_calc_proj(proj, r3d_x_off, r3d_y_off))
      return 0;
   proj[7] = (float)(fog_specular >> 24);
   Flush();
   for (i = 0; i < n; ++i)
      pp[i] = &ppl[i]->p.x;
   return Ps2GsDrawWorldFan(n, wp, pp, fc, proj, (lgd3d_alpha << 24) | 0xffffff,
                            fog_linear_table, fog_linear_distance);
}

// One polygon of the sky cube (ptdrawhw.c ps2_sky_pass). All of its draw
// state is set here, nothing is taken from what was drawn before: opaque
// white, no alpha test, no fog, clamped texture, z test on, z write off, and
// no clamp to the 2D clip rectangle. v: n corners of x, y, z (r3 projection
// space) and u, v (0..1 over the picture, moved to the texel centres here).
// Every corner gets the depth of ps2_sky_mark's polygons (zfar, wmin).
// Returns the polygon's area on screen in pixels, -1 when it has no texture.
float lgd3d_ps2_sky_poly(grs_bitmap *bm, int n, const float *v, float zfar, float wmin)
{
   sLgd3dVertex vl[16];
   ushort fan[3 * 14];
   float proj[8], sz, area = 0.0f;
   const int level = texture_level;
   int i, id, count = 0;
   if (lgd3d_punt_d3d || n < 3 || n > 16 || !ps2_calc_proj(proj, r3d_x_off, r3d_y_off))
      return -1.0f;
   Flush();
   // Before the state is saved: this can load the texture and unload others.
   texture_level = 0;
   g_tmgr->set_texture(bm);
   texture_level = level;
   id = next_id;
   if (id < 0 || id >= LGD3D_MAX_TEXTURES || !g_legacyTextures[id])
      return -1.0f;
   setz(&vl[0], zfar, wmin);
   sz = vl[0].sz;
   for (i = 0; i < n; ++i, v += 5) {
      const float w = 1.0f / v[2];
      vl[i].sx = v[0] * w * proj[0] + proj[4];
      vl[i].sy = v[1] * w * proj[1] + proj[5];
      vl[i].sz = sz;
      vl[i].rhw = w;
      vl[i].color = 0xffffffffu;
      vl[i].specular = 0xff000000u;
      vl[i].tu = (v[3] * (float)(bm->w - 1) + 0.5f) / (float)bm->w;
      vl[i].tv = (v[4] * (float)(bm->h - 1) + 0.5f) / (float)bm->h;
   }
   for (i = 2; i < n; ++i) {
      fan[count++] = 0; fan[count++] = (ushort)(i - 1); fan[count++] = (ushort)i;
      area += (vl[i - 1].sx - vl[0].sx) * (vl[i].sy - vl[0].sy) -
              (vl[i].sx - vl[0].sx) * (vl[i - 1].sy - vl[0].sy);
   }
   RenderBackendPushDrawState();
   RenderBackendBindTexture(0, g_legacyTextures[id]);
   RenderBackendSetSampler(0, FALSE, TRUE);
   RenderBackendSetBlend(kRenderBackendBlendOpaque);
   RenderBackendSetAlphaTest(FALSE);
   RenderBackendSetFog(FALSE, fog_color);
   RenderBackendSetDepth(TRUE, FALSE);
   if (!Ps2GsDrawLgd3d(vl, fan, count, FALSE, 0.0f)) {   // without VU1
      sRenderBackendVertex dst[3 * 14];
      for (i = 0; i < count; ++i) ModernConvertVertex(&dst[i], &vl[fan[i]]);
      RenderBackendDraw(kRenderBackendTriangles, dst, count, FALSE);
   }
   RenderBackendPopDrawState();
   return (area < 0.0f ? -area : area) * 0.5f;
}

// TEMP: the draw state as bits for the [sky] line (backend: Ps2GsStateBits):
// 12 texture level 1, 13 blending, 14 transparent texture, 15 alpha < 1,
// 16 fill type, 17 linear z, 18 clip rectangle smaller than the canvas,
// 19 drawing off, 20 polygon buffer off.
unsigned lgd3d_ps2_state_bits(void)
{
   extern unsigned Ps2GsStateBits(void);
   return Ps2GsStateBits() |
          (unsigned)(texture_level != 0) << 12 | (unsigned)(lgd3d_blend != 0) << 13 |
          (unsigned)(lgd3d_trans != 0) << 14 | (unsigned)(lgd3d_alpha != 255) << 15 |
          (unsigned)(gr_get_fill_type() != FILL_NORM) << 16 | (unsigned)(zlinear != 0) << 17 |
          (unsigned)(grd_gc.clip.f.left > 0 || grd_gc.clip.f.top > 0 ||
                     grd_gc.clip.f.right < fix_make(grd_bm.w, 0) ||
                     grd_gc.clip.f.bot < fix_make(grd_bm.h, 0)) << 18 |
          (unsigned)(lgd3d_punt_d3d != 0) << 19 | (unsigned)(lgd3d_punt_buffer != 0) << 20;
}

// The deferred world list (ptdrawhw.c ps2_world_flush): the projection once
// per list, the texture state only after a texture change.
static float ps2_wl_proj[8];
static int ps2_wl_ok, ps2_wl_mat;

int lgd3d_ps2_world_list_begin(void)
{
   ps2_wl_ok = g_ps2WorldVu && !lgd3d_punt_d3d && !lgd3d_punt_buffer &&
               ps2_calc_proj(ps2_wl_proj, r3d_x_off, r3d_y_off);
   return ps2_wl_ok;
}

extern int Ps2GsDrawWorldStatic(int n, const void *blk, const float *lslo, const float *proj,
                                const float *cam, uint32 color, int fogLinear, float fogDist);

// A baked polygon of the deferred list (ptdrawhw.c): blk its block, lslo
// the lightmap scale and offset, cam the object-to-camera transform.
int lgd3d_ps2_world_list_static(int n, const void *blk, const float *lslo, const float *cam,
                                int texChanged)
{
   if (!ps2_wl_ok)
      return 0;
   if (texChanged) {
      prim_setup();
      modern_setup_second_texture();
      ps2_wl_mat = ResMaterialGet(tex_id >= 0 && tex_id < LGD3D_MAX_TEXTURES ?
                                  g_legacyBitmaps[tex_id] : NULL) != NULL;
      Flush();
   }
   if (ps2_wl_mat)
      return 0;
   ps2_wl_proj[7] = (float)(fog_specular >> 24);
   return Ps2GsDrawWorldStatic(n, blk, lslo, ps2_wl_proj, cam, (lgd3d_alpha << 24) | 0xffffff,
                               fog_linear_table, fog_linear_distance);
}

extern int Ps2GsDrawWorldFlat(int n, const void *blk, uint32 color, const float *proj,
                              const float *cam, int fogLinear, float fogDist);

// A baked flat-lit polygon (draw_flat_lit's lgd3d_lit_trifan colour).
int lgd3d_ps2_world_list_flat(int n, const void *blk, int level, const float *cam,
                              int texChanged)
{
   uint32 c0 = (lgd3d_alpha << 24) + 0xffffff, color;
   float i = level * (1.0f / 255.0f);
   if (!ps2_wl_ok)
      return 0;
   if (texChanged) {
      prim_setup();
      ps2_wl_mat = ResMaterialGet(tex_id >= 0 && tex_id < LGD3D_MAX_TEXTURES ?
                                  g_legacyBitmaps[tex_id] : NULL) != NULL;
      Flush();
   }
   if (ps2_wl_mat)
      return 0;
   if (i > 1.0) i = 1.0;
   make_scolor(&color, c0, i);
   ps2_wl_proj[7] = (float)(fog_specular >> 24);
   return Ps2GsDrawWorldFlat(n, blk, color, ps2_wl_proj, cam,
                             fog_linear_table, fog_linear_distance);
}

int lgd3d_ps2_world_list_fan(int n, r3s_point **ppl, const float *const *wp, const float *fc,
                             int texChanged)
{
   const float *pp[64];
   int i;
   if (!ps2_wl_ok || n > 64)
      return 0;
   if (texChanged) {
      prim_setup();
      modern_setup_second_texture();
      ps2_wl_mat = ResMaterialGet(tex_id >= 0 && tex_id < LGD3D_MAX_TEXTURES ?
                                  g_legacyBitmaps[tex_id] : NULL) != NULL;
      Flush();
   }
   if (ps2_wl_mat)
      return 0;
   ps2_wl_proj[7] = (float)(fog_specular >> 24);
   for (i = 0; i < n; ++i)
      pp[i] = &ppl[i]->p.x;
   return Ps2GsDrawWorldFan(n, wp, pp, fc, ps2_wl_proj, (lgd3d_alpha << 24) | 0xffffff,
                            fog_linear_table, fog_linear_distance);
}

// Whole models (md/render.c md_ps2_list_draw, gs_backend.c Ps2GsMdList*).
// The colours of a model's lights for a textured polygon (as
// ps2_md_colors), argb[nl] = unlit; 0 when the model must take the
// per-polygon path (blending: the BSP order matters there).
extern void Ps2GsMdColorQw(int n, const uint32 *argb, uint32 *qw);
extern int Ps2GsMdListBegin(const float *proj, int fogLinear, float fogDist);

int lgd3d_ps2_md_list_colors(int nl, const float *lit, int rgb, uint32 *qw)
{
   uint32 argb[512];
   const uint32 c0 = 0xffffffffu;
   int j;
   if (!g_ps2MdVu || !ps2_md_proj_ok || lgd3d_punt_buffer || lgd3d_punt_d3d ||
       lgd3d_blend || lgd3d_alpha != 255 || lgd3d_iterated_alpha || nl >= 512)
      return 0;
   if (rgb) {
      for (j = 0; j < nl; ++j, lit += 3) {
         int r, g, b;
         r = (int)(255*lit[0]); if (r>255) r = 255; else if (r<0) r = 0;
         g = (int)(255*lit[1]); if (g>255) g = 255; else if (g<0) g = 0;
         b = (int)(255*lit[2]); if (b>255) b = 255; else if (b<0) b = 0;
         argb[j] = PackColor(r, g, b, 255);
      }
   } else {
      for (j = 0; j < nl; ++j) {
         float i = lit[j];
         if (i>1.0) i = 1.0;
         make_scolor(&argb[j], c0, i);
      }
   }
   argb[nl] = c0;
   Ps2GsMdColorQw(nl + 1, argb, qw);
   return 1;
}

// The state conditions of the list functions below (the mesh path checks
// them before it computes anything).
int lgd3d_ps2_md_list_ok(void)
{
   return g_ps2MdVu && ps2_md_proj_ok && !lgd3d_punt_buffer && !lgd3d_punt_d3d &&
          !lgd3d_blend && lgd3d_alpha == 255 && !lgd3d_iterated_alpha;
}

// A model's texture group: lgd3d_ps2_md_poly's texture and state setup,
// then the VU1 batch.  0: draw the group's polygons the usual way.
int lgd3d_ps2_md_list_tex(grs_bitmap *bm)
{
   int r;
   PS2_ZONE_BEGIN(zt);   // TEMP
   if (bm != ps2_md_bm || next_id != ps2_md_id || next_id < 0) {
      g_tmgr->set_texture(bm);
      ps2_md_bm = bm;
      ps2_md_id = next_id;
      ps2_md_mat = ResMaterialGet(bm) != NULL;
   }
   PS2_ZONE_LAP(zt, "mt:settex");
   if (ps2_md_mat || lgd3d_blend || lgd3d_alpha != 255)
      return 0;
   prim_setup();
   Flush();
   PS2_ZONE_LAP(zt, "mt:prim");
   ps2_md_proj[7] = (float)(fog_specular >> 24);
   r = Ps2GsMdListBegin(ps2_md_proj, fog_linear_table, fog_linear_distance);
   PS2_ZONE_END(zt, "mt:begin");
   return r;
}

// A model's group of untextured polygons in the current r3 colour: the
// colour of each light (as ps2_md_colors without a texture), then the batch.
int lgd3d_ps2_md_list_solid(int nl, const float *lit, int rgb, uint32 *qw)
{
   uint32 argb[512], c0;
   int j;
   if (lgd3d_blend || lgd3d_alpha != 255 || nl >= 512)
      return 0;
   SetPoly();
   ps2_md_bm = NULL;
   c0 = get_color();
   if (rgb) {
      const int rc = (c0 >> 16) & 255, gc = (c0 >> 8) & 255, bc = c0 & 255;
      for (j = 0; j < nl; ++j, lit += 3) {
         int r, g, b;
         r = (int)(rc*lit[0]); if (r>255) r = 255;
         g = (int)(gc*lit[1]); if (g>255) g = 255;
         b = (int)(bc*lit[2]); if (b>255) b = 255;
         argb[j] = PackColor(r, g, b, 255);
      }
   } else {
      for (j = 0; j < nl; ++j) {
         float i = lit[j];
         if (i>1.0) i = 1.0;
         make_scolor(&argb[j], c0, i);
      }
   }
   argb[nl] = c0;
   Ps2GsMdColorQw(nl + 1, argb, qw);
   PS2_ZONE_COUNT("mt:solid", 1);   // TEMP
   prim_setup();
   Flush();
   ps2_md_proj[7] = (float)(fog_specular >> 24);
   return Ps2GsMdListBegin(ps2_md_proj, fog_linear_table, fog_linear_distance);
}

// The colours lgd3d_ps2_md_poly computes below, for the VU1 path.
static void ps2_md_colors(int n, r3s_point **ppl, grs_bitmap *bm, const float *lit, int rgb,
                          uint32 *col)
{
   int j;
   if (bm) {
      uint32 c0 = (lgd3d_alpha << 24) + 0xffffff;
      if (lit && rgb) {
         for (j = 0; j < n; ++j, lit += 3) {
            int r, g, b;
            r = (int)(255*lit[0]); if (r>255) r = 255; else if (r<0) r = 0;
            g = (int)(255*lit[1]); if (g>255) g = 255; else if (g<0) g = 0;
            b = (int)(255*lit[2]); if (b>255) b = 255; else if (b<0) b = 0;
            col[j] = PackColor(r, g, b, get_vertex_alpha((g2s_point *)&ppl[j]->grp));
         }
      } else if (lit) {
         for (j = 0; j < n; ++j, ++lit) {
            float i = *lit;
            if (i>1.0) i = 1.0;
            make_scolor(&col[j], c0, i);
         }
      } else {
         for (j = 0; j < n; ++j)
            col[j] = c0;
      }
   } else {
      uint32 c0 = get_color();
      if (lit && rgb) {
         int rc = (c0 >> 16) & 255, gc = (c0 >> 8) & 255, bc = c0 & 255;
         for (j = 0; j < n; ++j, lit += 3) {
            int r, g, b;
            r = (int)(rc*lit[0]); if (r>255) r = 255;
            g = (int)(gc*lit[1]); if (g>255) g = 255;
            b = (int)(bc*lit[2]); if (b>255) b = 255;
            col[j] = PackColor(r, g, b, get_vertex_alpha((g2s_point *)&ppl[j]->grp));
         }
      } else if (lit) {
         for (j = 0; j < n; ++j, ++lit) {
            float i = *lit;
            if (i>1.0) i = 1.0;
            make_scolor(&col[j], c0, i);
         }
      } else {
         for (j = 0; j < n; ++j)
            col[j] = c0;
      }
   }
}

int lgd3d_ps2_md_poly(int n, r3s_point **ppl, grs_bitmap *bm,
                      const float *uv, const float *lit, int rgb)
{
   sLgd3dVertex *vlist;
   int j;

   static unsigned cyc_tex, cyc_alloc, cyc_conv, cyc_free, calls, verts;   // TEMP
   unsigned c0_, c1_, c2_, c3_, c4_;
   if (lgd3d_punt_buffer || lgd3d_punt_d3d)
      return 0;

   __asm__ volatile("mfc0 %0, $9" : "=r"(c0_));
   if (bm) {
      // the texture manager maps bm to a texture id (and may queue a load);
      // skip it while lgd3d still has the id this path set for bm
      if (bm != ps2_md_bm || next_id != ps2_md_id || next_id < 0) {
         g_tmgr->set_texture(bm);
         ps2_md_bm = bm;
         ps2_md_id = next_id;
         ps2_md_mat = ResMaterialGet(bm) != NULL;
      }
   } else {
      SetPoly();
      ps2_md_bm = NULL;
   }

   if (g_ps2MdVu && ps2_md_proj_ok && n <= PS2_MD_VU_MAX && (!bm || !ps2_md_mat)) {
      uint32 col[PS2_MD_VU_MAX];
      const float *pts[PS2_MD_VU_MAX];
      static unsigned vc[5], vcalls;   // TEMP
      unsigned t0, t1, t2, t3, t4;
      int ok;
      __asm__ volatile("mfc0 %0, $9" : "=r"(t1));
      for (j = 0; j < n; ++j)
         pts[j] = &ppl[j]->p.x;
      ps2_md_colors(n, ppl, bm, lit, rgb, col);
      __asm__ volatile("mfc0 %0, $9" : "=r"(t2));
      prim_setup();           // binds the texture (flushes lgd3d on a change)
      Flush();                // keep the order of lgd3d's pending polygons
      ps2_md_proj[7] = (float)(fog_specular >> 24);
      __asm__ volatile("mfc0 %0, $9" : "=r"(t3));
      ok = Ps2GsDrawMdPoly(n, pts, bm ? uv : NULL, col, ps2_md_proj,
                           fog_linear_table, fog_linear_distance);
      __asm__ volatile("mfc0 %0, $9" : "=r"(t4));
      t0 = c0_;
      vc[0] += t1 - t0; vc[1] += t2 - t1; vc[2] += t3 - t2; vc[3] += t4 - t3; vc[4] += n;
      if (++vcalls == 4000) {
         printf("[mdvu] per poly cycles: tex %u colors %u setup %u draw %u; %u verts/poly x100\n",
                vc[0] / vcalls, vc[1] / vcalls, vc[2] / vcalls, vc[3] / vcalls, vc[4] * 100 / vcalls);
         vc[0] = vc[1] = vc[2] = vc[3] = vc[4] = vcalls = 0;
      }
      if (ok)
         return 1;
   }

   __asm__ volatile("mfc0 %0, $9" : "=r"(c1_));
   vlist = PolyMalloc(n);
   __asm__ volatile("mfc0 %0, $9" : "=r"(c2_));
   if (bm) {
      if (lit && rgb) {
         for (j = 0; j < n; ++j, uv += 2, lit += 3) {
            int r, g, b;
            vlist[j].tu = uv[0];
            vlist[j].tv = uv[1];
            r = (int)(255*lit[0]); if (r>255) r = 255; else if (r<0) r = 0;
            g = (int)(255*lit[1]); if (g>255) g = 255; else if (g<0) g = 0;
            b = (int)(255*lit[2]); if (b>255) b = 255; else if (b<0) b = 0;
            vlist[j].color = PackColor(r, g, b,
                                       get_vertex_alpha((g2s_point *)&ppl[j]->grp));
            vlist[j].specular = fog_specular;
            setxyz(&vlist[j], ppl[j]);
         }
      } else if (lit) {
         uint32 c0 = (lgd3d_alpha << 24) + 0xffffff;
         for (j = 0; j < n; ++j, uv += 2, ++lit) {
            float i = *lit;
            if (i>1.0) i = 1.0;
            vlist[j].tu = uv[0];
            vlist[j].tv = uv[1];
            make_scolor(&vlist[j].color, c0, i);
            vlist[j].specular = fog_specular;
            setxyz(&vlist[j], ppl[j]);
         }
      } else {
         uint32 c0 = (lgd3d_alpha << 24) + 0xffffff;
         for (j = 0; j < n; ++j, uv += 2) {
            vlist[j].tu = uv[0];
            vlist[j].tv = uv[1];
            setxyz(&vlist[j], ppl[j]);
            vlist[j].color = c0;
            vlist[j].specular = fog_specular;
         }
      }
   } else {
      uint32 c0 = get_color();
      if (lit && rgb) {
         int rc = (c0 >> 16) & 255, gc = (c0 >> 8) & 255, bc = c0 & 255;
         for (j = 0; j < n; ++j, lit += 3) {
            int r, g, b;
            r = (int)(rc*lit[0]); if (r>255) r = 255;
            g = (int)(gc*lit[1]); if (g>255) g = 255;
            b = (int)(bc*lit[2]); if (b>255) b = 255;
            vlist[j].color = PackColor(r, g, b,
                                       get_vertex_alpha((g2s_point *)&ppl[j]->grp));
            vlist[j].specular = fog_specular;
            setxyz(&vlist[j], ppl[j]);
         }
      } else if (lit) {
         for (j = 0; j < n; ++j, ++lit) {
            float i = *lit;
            if (i>1.0) i = 1.0;
            make_scolor(&vlist[j].color, c0, i);
            vlist[j].specular = fog_specular;
            setxyz(&vlist[j], ppl[j]);
         }
      } else {
         for (j = 0; j < n; ++j) {
            vlist[j].color = c0;
            vlist[j].specular = fog_specular;
            setxyz(&vlist[j], ppl[j]);
         }
      }
   }
   __asm__ volatile("mfc0 %0, $9" : "=r"(c3_));
   PolyFree(n, vlist);
   __asm__ volatile("mfc0 %0, $9" : "=r"(c4_));
   cyc_tex += c1_ - c0_; cyc_alloc += c2_ - c1_; cyc_conv += c3_ - c2_; cyc_free += c4_ - c3_;
   verts += n;
   if (++calls == 4000) {
      printf("[mdpoly] per poly cycles: tex %u alloc+flush %u convert %u free %u; %u verts/poly x100\n",
             cyc_tex / calls, cyc_alloc / calls, cyc_conv / calls, cyc_free / calls, verts * 100 / calls);
      cyc_tex = cyc_alloc = cyc_conv = cyc_free = calls = verts = 0;
   }
   return 1;
}
#endif

int lgd3d_trifan(int n, r3s_point **ppl)
{
   sLgd3dVertex *vlist;
   uint32 c0 = (lgd3d_alpha << 24) + 0xffffff;
   int i;

   start("f");
   vlist = PolyMalloc(n);

   for (i=0; i<n; i++) {
      float u,v;
      u = ppl[i]->grp.u;
      v = ppl[i]->grp.v;

      vlist[i].tu = u; 
      vlist[i].tv = v;
      setxyz(&vlist[i], ppl[i]);
      vlist[i].color = c0;
      vlist[i].specular = fog_specular;
   }

   PolyFree(n, vlist);

   end();
   return CLIP_NONE;
}

//
// actual r3d interface: setup functions + global function ptr
//

int (*lgd3d_draw_poly_func)(int n, r3s_phandle *pl);

void lgd3d_lit_tmap_setup(grs_bitmap *bm)
{
   g_tmgr->set_texture(bm);
   lgd3d_draw_poly_func = lgd3d_lit_trifan;
}

void lgd3d_tmap_setup(grs_bitmap *bm)
{
   g_tmgr->set_texture(bm);
   lgd3d_draw_poly_func = lgd3d_trifan;
}

void lgd3d_rgblit_tmap_setup(grs_bitmap *bm)
{
   g_tmgr->set_texture(bm);
   lgd3d_draw_poly_func = lgd3d_rgblit_trifan;
}

void lgd3d_poly_setup(grs_bitmap *bm)
{
   SetPoly();
   lgd3d_draw_poly_func = lgd3d_poly;
}

void lgd3d_spoly_setup(grs_bitmap *bm)
{
   SetPoly();
   lgd3d_draw_poly_func = lgd3d_spoly;
}

void lgd3d_rgb_poly_setup(grs_bitmap *bm)
{
   SetPoly();
   lgd3d_draw_poly_func = lgd3d_rgb_poly;
}


//
// g2 - like interface: take g2s_point handle lists
//

int lgd3d_g2utrifan(int n, g2s_point **ppl)
{
   sLgd3dVertex *vlist;
   uint32 c0 = (lgd3d_alpha << 24) + 0xffffff;
   int i;

   vlist = PolyMalloc(n);
   for (i=0; i<n; i++) {
      float j = ppl[i]->i;
      setxy(&vlist[i], ppl[i]->sx, ppl[i]->sy);
      vlist[i].sz = (float)z2d;
      vlist[i].rhw = (float)w2d;
      make_scolor(&vlist[i].color, c0, j);
      vlist[i].specular = fog_specular;
      vlist[i].tu = ppl[i]->u;
      vlist[i].tv = ppl[i]->v;
   }

   PolyFree(n, vlist);

   return CLIP_NONE;
}


int lgd3d_g2upoly(int n, g2s_point **ppl)
{
   sLgd3dVertex *vlist;
   int j;
   uint32 c=get_color();

   vlist = PolyMalloc(n);
   for (j=0; j<n; j++) {
      vlist[j].color = c;
      vlist[j].specular = fog_specular;
      setxy(&vlist[j], ppl[j]->sx, ppl[j]->sy);
      vlist[j].sz = (float)z2d;
      vlist[j].rhw = (float)w2d;
//      vlist[j].tu = vlist[j].tv = 0.0;
   }

   PolyFree(n, vlist);

   return CLIP_NONE;
}


int lgd3d_g2poly(int n, g2s_point **ppl)
{
   int m, code;
   g2s_point **cpl=NULL;

   m = g2_clip_poly(n, G2C_CLIP_NONE, ppl, &cpl);

   if (m<3) {
      code = CLIP_ALL;
   } else {
      lgd3d_g2upoly(m, cpl);
      code = CLIP_NONE;
   }
   if ((cpl!=NULL)&&(cpl!=ppl))
      temp_free(cpl);

   return code;
}

int lgd3d_g2trifan(int n, g2s_point **ppl)
{
   int m, code;
   g2s_point **cpl=NULL;

   m = g2_clip_poly(n, G2C_CLIP_UVI, ppl, &cpl);

   if (m<3) {
      code = CLIP_ALL;
   } else {
      lgd3d_g2utrifan(m, cpl);
      code = CLIP_NONE;
   }
   if ((cpl!=NULL)&&(cpl!=ppl))
      temp_free(cpl);

   return code;
}

void lgd3d_clear(int c)
{
   sLgd3dVertex *vlist;
   float x0, y0, x1, y1;
   int i, save_id;
   int fc_save = gr_get_fcolor();

   save_id = next_id;
   SetPoly();

   vlist = PolyMalloc(4);

   gr_set_fcolor(c);

   c = get_color();

   gr_set_fcolor(fc_save);

   x0 = fix_float(grd_gc.clip.f.left) + x_offset;
   x1 = fix_float(grd_gc.clip.f.right) + x_offset;
   y0 = fix_float(grd_gc.clip.f.top) + y_offset;
   y1 = fix_float(grd_gc.clip.f.bot) + y_offset;

   for (i=0; i<4; i++)
      {
      vlist[i].sz = (float)z2d;
      vlist[i].rhw = (float)w2d;
      vlist[i].color = c;
      vlist[i].specular = fog_specular;
      }

   vlist[0].sx = x0;
   vlist[0].sy = y0;
   vlist[1].sx = x1;
   vlist[1].sy = y0;
   vlist[2].sx = x1;
   vlist[2].sy = y1;
   vlist[3].sx = x0;
   vlist[3].sy = y1;

   PolyFree(4, vlist);

   next_id = save_id;
}

int lgd3d_TrifanMTD(int n, r3s_point **ppl, LGD3D_tex_coord **uv2)
{
   int i,j=0,count;
   sRenderBackendVertex *v;
   if(n<3)return CLIP_ALL;
   PS2_ZONE_BEGIN(zl);
   prim_setup();
   modern_setup_second_texture();
   PS2_ZONE_LAP(zl, "l:setup");
   count=(n-2)*3;
#ifdef DARK_PLATFORM_PS2
   // VU1 path: each polygon vertex once, with both texture coordinates.
   if (n <= 64 && !ResMaterialGet(tex_id >= 0 && tex_id < LGD3D_MAX_TEXTURES ?
                                  g_legacyBitmaps[tex_id] : NULL)) {
      struct { sLgd3dVertex v; float u1, v1; } mv[64];
      ushort fan[3 * 62];
      const uint32 c = (lgd3d_alpha << 24) | 0xffffff;
      for (i = 0; i < n; ++i) {
         r3s_point *p = ppl[i];
         sLgd3dVertex *o = &mv[i].v;
         o->color = c;
         o->specular = fog_specular;
         o->tu = p->grp.u; o->tv = p->grp.v;
         setxyz(o, p);
         mv[i].u1 = uv2[i]->u;
         mv[i].v1 = uv2[i]->v;
      }
      PS2_ZONE_LAP(zl, "l:convert");
      if (g_ps2WorldFan && n <= PS2_VU_FAN_MAX &&
          Ps2GsDrawLgd3dMT(mv, NULL, n, fog_linear_table, fog_linear_distance, 1)) {
         PS2_ZONE_END(zl, "l:material+gs");
         return CLIP_NONE;
      }
      for (i = 2; i < n; ++i) {
         fan[j++] = 0; fan[j++] = (ushort)(i - 1); fan[j++] = (ushort)i;
      }
      if (Ps2GsDrawLgd3dMT(mv, fan, count, fog_linear_table, fog_linear_distance, 0)) {
         PS2_ZONE_END(zl, "l:material+gs");
         return CLIP_NONE;
      }
      j = 0;
   }
#endif
   v=(sRenderBackendVertex *)temp_malloc(count*sizeof(*v));
   for(i=2;i<n;++i) {
      int k,indices[3]={0,i-1,i};
      for(k=0;k<3;++k) {
         r3s_point *p=ppl[indices[k]];
         sLgd3dVertex old;
         old.color=(lgd3d_alpha<<24)|0xffffff;
         old.specular=fog_specular;
         old.tu=p->grp.u;old.tv=p->grp.v;
         setxyz(&old,p);
         ModernConvertVertex(&v[j],&old);
         v[j].u1=uv2[indices[k]]->u;
         v[j].v1=uv2[indices[k]]->v;
         ++j;
      }
   }
   PS2_ZONE_LAP(zl, "l:convert");
   ModernMaterialDraw(kRenderBackendTriangles, v, count, TRUE);
   PS2_ZONE_END(zl, "l:material+gs");
   temp_free(v);
   return CLIP_NONE;
}

