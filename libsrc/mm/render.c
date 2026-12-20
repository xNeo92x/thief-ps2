// $Header: x:/prj/tech/libsrc/mm/RCS/render.c 1.7 1998/06/30 18:59:26 buzzard Exp $
// XXX TO DO: go through all the loops and make them more efficient
#include <mm.h>
#include <lg.h>
#include <sortpoly.h>
#include <xformseg.h>
#include <r3d.h>
#include <mmd.h>
#include <string.h>

// global variables
int current_smatr_id=-1;
mmf_joint_pos_cback joint_pos_cback;   
mmf_stretchy_joint_cback stretchy_joint_cback;
mmf_block_render_cback block_render_cback;

// lighting callbacks
mmf_light_setup_cback mmd_light_setup_cback=NULL;
mmf_light_cback mmd_light_cback=NULL;

// custom callbacks (ones which depend on data separate from the model)
mmf_attachment_cback mmd_attachment_cback=NULL;

// globals set from the model
mms_model   *mmd_model;       // pointer to the model
mms_smatr   *mmd_smatrs;      // single material regions list
mms_segment *mmd_segs;        // segment list
mms_mapping *mmd_mappings;
mms_smatseg *mmd_smatsegs;
mms_uvn     *mmd_vert_uvns;   // uv and normal list
mxs_vector  *mmd_vert_vecs;   // vertex list
mms_pgon    *mmd_pgons;       // pgon list
mxs_vector  *mmd_norms;       // pgon normal list
mms_weight  *mmd_weights;     // weight list
static ulong mmd_model_version = MM_CUR_VER;

// something like the above pointers, only passed in from the app rather
// than coming from the model
mms_custom_data *mmd_custom_data; // things to modify the model

// globals for object buffer
void        *mmd_buff;
r3s_point   *mmd_buff_points;
float       *mmd_buff_norms;   // a pointer to the normal dot product results
mms_pgon    *mmd_buff_sorted_pgons;  // a pointer to sorted polygons
mxs_trans   *mmd_buff_attach_trans;  // attachments are oriented by segment


// Texture
ulong       mmd_tmap_mode=R3_PL_TEXTURE;  // default to perspective

// A mesh material's handle is part of the legacy on-disk format and must stay
// 32 bits wide.  It used to contain a bitmap pointer, which is not viable in a
// 64-bit process.  These tables give the field an architecture-neutral token
// while retaining constant-time lookup in both directions.
typedef struct _mms_texture_entry
{
   r3s_texture texture;
   ulong handle;
} mms_texture_entry;

static mms_texture_entry *mmd_texture_hash;
static uint mmd_texture_hash_capacity;
static uint mmd_texture_hash_count;
static r3s_texture *mmd_textures_by_handle;
static uint mmd_texture_handle_capacity;
static uint mmd_texture_handle_count;

static uint mm_texture_hash(r3s_texture texture)
{
   size_t value = (size_t) texture;

   value ^= value >> 4;
   value ^= value >> 9;
   value ^= value >> 17;
   return (uint) value;
}

static BOOL mm_grow_texture_hash(uint new_capacity)
{
   mms_texture_entry *new_hash;
   uint i;

   new_hash = (mms_texture_entry *) Malloc(new_capacity * sizeof(*new_hash));
   if (!new_hash)
      return FALSE;
   memset(new_hash, 0, new_capacity * sizeof(*new_hash));

   for (i = 0; i < mmd_texture_hash_capacity; ++i)
   {
      mms_texture_entry entry = mmd_texture_hash[i];
      uint slot;

      if (!entry.texture)
         continue;
      slot = mm_texture_hash(entry.texture) & (new_capacity - 1);
      while (new_hash[slot].texture)
         slot = (slot + 1) & (new_capacity - 1);
      new_hash[slot] = entry;
   }

   if (mmd_texture_hash)
      Free(mmd_texture_hash);
   mmd_texture_hash = new_hash;
   mmd_texture_hash_capacity = new_capacity;
   return TRUE;
}

static BOOL mm_grow_texture_handles(uint new_capacity)
{
   r3s_texture *new_handles;

   new_handles = (r3s_texture *) Malloc(new_capacity * sizeof(*new_handles));
   if (!new_handles)
      return FALSE;
   if (mmd_texture_handle_count)
      memcpy(new_handles, mmd_textures_by_handle,
             mmd_texture_handle_count * sizeof(*new_handles));
   if (mmd_textures_by_handle)
      Free(mmd_textures_by_handle);
   mmd_textures_by_handle = new_handles;
   mmd_texture_handle_capacity = new_capacity;
   return TRUE;
}

ulong mm_register_texture(r3s_texture texture)
{
   uint slot;
   ulong handle;

   if (!texture)
      return 0;

   if (!mmd_texture_hash_capacity && !mm_grow_texture_hash(256))
   {
      CriticalMsg("Could not allocate mesh texture token table");
      return 0;
   }
   if ((mmd_texture_hash_count + 1) * 4 >= mmd_texture_hash_capacity * 3
       && !mm_grow_texture_hash(mmd_texture_hash_capacity * 2))
   {
      CriticalMsg("Could not grow mesh texture token table");
      return 0;
   }

   slot = mm_texture_hash(texture) & (mmd_texture_hash_capacity - 1);
   while (mmd_texture_hash[slot].texture)
   {
      if (mmd_texture_hash[slot].texture == texture)
         return mmd_texture_hash[slot].handle;
      slot = (slot + 1) & (mmd_texture_hash_capacity - 1);
   }

   if (mmd_texture_handle_count == mmd_texture_handle_capacity)
   {
      uint new_capacity = mmd_texture_handle_capacity
                        ? mmd_texture_handle_capacity * 2 : 256;
      if (!mm_grow_texture_handles(new_capacity))
      {
         CriticalMsg("Could not grow mesh texture handle table");
         return 0;
      }
   }

   handle = (ulong) ++mmd_texture_handle_count;
   mmd_textures_by_handle[handle - 1] = texture;
   mmd_texture_hash[slot].texture = texture;
   mmd_texture_hash[slot].handle = handle;
   ++mmd_texture_hash_count;
   return handle;
}

r3s_texture mm_resolve_texture(ulong handle)
{
   if (!handle || handle > mmd_texture_handle_count)
   {
      Warning(("Invalid mesh texture token %lu\n", handle));
      return NULL;
   }
   return mmd_textures_by_handle[handle - 1];
}

static void mm_clear_texture_handles(void)
{
   if (mmd_texture_hash)
      Free(mmd_texture_hash);
   if (mmd_textures_by_handle)
      Free(mmd_textures_by_handle);
   mmd_texture_hash = NULL;
   mmd_texture_hash_capacity = 0;
   mmd_texture_hash_count = 0;
   mmd_textures_by_handle = NULL;
   mmd_texture_handle_capacity = 0;
   mmd_texture_handle_count = 0;
}

// internal for knowing where stuff is
static int buff_norm_off;  // where the norm values are start
static int buff_spgon_off; // where sorted polygons start
static int buff_attach_off;// transforms for attachments

// other misc globals
static BOOL use_debug=FALSE;
bool mmd_rgb_lighting;

// renderer pipeline stuff

// predeclarations are grouped by pipeline

// polygon pipeline
static void _mm_poly_transform(mms_model *m, ulong flags);
static void _mm_poly_sort(mms_model *m, ulong flags);
static void _mm_poly_render(mms_model *m);
static int _mm_poly_buffsize(mms_model *m, mms_custom_data *d);
static void _mm_poly_set_buff(mms_model *m, mms_custom_data *d, void *buff);

// hardware pipeline (uses poly transform func)
static void _mm_hardware_sort(mms_model *m, ulong flags);
static void _mm_hardware_render(mms_model *m);
static int _mm_hardware_buffsize(mms_model *m, mms_custom_data *d);
static void _mm_hardware_set_buff(mms_model *m, mms_custom_data *d, void *buff);

typedef void(*mmf_transform_func)(mms_model *m, ulong flags);
typedef void(*mmf_sort_func)(mms_model *m, ulong flags);
typedef void(*mmf_render_func)(mms_model *m);
typedef int(*mmf_buffsize_func)(mms_model *m, mms_custom_data *d);
typedef void(*mmf_set_buff_func)(mms_model *m, mms_custom_data *d, 
                                 void *buff);

typedef struct mms_render_pipeline
{
   mmf_transform_func transform;
   mmf_sort_func sort;
   mmf_render_func render;
   mmf_buffsize_func buffsize;
   mmf_set_buff_func set_buff;
} mms_render_pipeline;


// If we have no model instance, we use this one.  It has the safe,
// do-nothing values for all fields.
static mms_custom_data _mm_dummy_custom_data
= { 0, 0, };

// array indexed by rendering pipeline mode

// Any mode we're supporting should have actual functions for all five
// fields, if only dummies.  We check for the presence of a transform
// function to test a pipeline mode setting for validity.
mms_render_pipeline mmd_rpipelines[] = {
   // MM_RPIPE_POLYSORT
   { _mm_poly_transform, _mm_poly_sort, _mm_poly_render,
     _mm_poly_buffsize, _mm_poly_set_buff },

   // MM_RPIPE_ZBUFFER
   { NULL, NULL, NULL, NULL, NULL },

   // MM_RPIPE_HARDWARE
   { _mm_poly_transform, _mm_hardware_sort, _mm_hardware_render,
     _mm_hardware_buffsize, _mm_hardware_set_buff },
};

int mmd_num_rpipes = sizeof(mmd_rpipelines) / sizeof(mms_render_pipeline);

mms_render_pipeline *render_pipeline = NULL;



// segment transform stuff

typedef void(*mmf_seg_transform)(mms_segment *seg, int segment_index);

// array indexed by model layout
// XXX may want to take into account lod when doing vertex weighting
mmf_seg_transform mmd_model_transforms[] = { \
   mm_transform_seg_any,
   mm_transform_seg_any,
};
mmf_seg_transform transform_seg = NULL;

#define SET_SEG_TRANSFORM(layout,flags) \
   (transform_seg=mmd_model_transforms[(layout)])

// XXX TO DO: make this better
extern void mm_transform_stretchy_normals(mms_segment *s);


// segment rotation

typedef void(*mmf_seg_o2w)(mms_segment *);

mmf_seg_o2w mmd_model_o2ws[] = {
   mm_o2w_seg_any,
   mm_o2w_seg_any,
};
mmf_seg_o2w o2w_seg=NULL;

#define SET_SEG_O2W(layout, flags) (o2w_seg = mmd_model_o2ws[(layout)])



// poly sorting stuff

typedef void(*mmf_polysort)(mms_model *);

// array indexed by model layout
// XXX may want to take into account lod when deciding how good sort needs to be
mmf_polysort mmd_polysorts[] = { \
   mm_polysort_global,
   mm_polysort_global, 
};
mmf_polysort polysort=NULL;

#define SET_POLYSORT(layout,flags) (polysort=mmd_polysorts[(layout)])

// segment render stuff


BOOL mm_punt_render;
BOOL mm_punt_sort;
BOOL mm_punt_xform;

#ifndef SHIP
   #define TEST_VERSION(fname,model)   \
   do { \
      if (model->version < MM_ACCLD_VER || model->version > MM_CUR_VER) { \
         CriticalMsg2("%s: unsupported model version %d",fname,model->version); \
         return; \
      } \
   } while(0)
#else
   #define TEST_VERSION(fname,model) 
#endif


//// INITIALIZATION

quat dum_quat;
mxs_trans dum_trans;

void dummy_stretchy_joint_cback(const mms_model *m,int joint_id, mxs_trans *t,quat *q)
{
   mx_identity_trans(t);
   quat_identity(q);
}

void dummy_joint_pos_cback(const mms_model *m,int joint_id, mxs_trans *t)
{
   mx_identity_trans(t);
}

void dummy_light_cback(int num,float *tpts,mms_uvn *uvns,mxs_vector *pts)
{
   float *pptr=tpts;

   if (mmd_rgb_lighting) num *= 3;

   while(num--)
   {
      *pptr++ = 1.0;
   }
}

void dummy_attachment_cback(mxs_trans *trans, mms_attachment *attachment)
{
   Warning(("Attachment to mesh model not being rendered: no callback"));
}


void mm_init()
{
   // set defaults
   mm_set_render_pipeline(MM_RPIPE_POLYSORT);
   mm_set_joint_pos_cback(dummy_joint_pos_cback);
   mm_set_stretchy_joint_cback(dummy_stretchy_joint_cback);
   mm_set_light_callback(dummy_light_cback);
   mm_set_block_render_cback(mm_render_pgon_block);
   mm_set_attachment_cback(dummy_attachment_cback);
}

void mm_close()
{
   mm_clear_texture_handles();
}

// returns previous one
mmf_joint_pos_cback mm_set_joint_pos_cback(mmf_joint_pos_cback func)
{
   mmf_joint_pos_cback old;

   old=joint_pos_cback;
   joint_pos_cback=func;
   return old;
}

// returns previous one
mmf_stretchy_joint_cback mm_set_stretchy_joint_cback(mmf_stretchy_joint_cback func)
{
   mmf_stretchy_joint_cback old;

   old=stretchy_joint_cback;
   stretchy_joint_cback=func;
   return old;
}

// returns previous one
mmf_block_render_cback mm_set_block_render_cback(mmf_block_render_cback func)
{
   mmf_block_render_cback old;

   old=block_render_cback;
   block_render_cback=func;
   return old;
}

mmf_light_setup_cback mm_set_light_setup_callback(mmf_light_setup_cback func)
{
   mmf_light_setup_cback old = mmd_light_setup_cback;

   mmd_light_setup_cback = func;

   return old;
}

mmf_light_cback mm_set_light_callback(mmf_light_cback func)
{
   mmf_light_cback old = mmd_light_cback;

   mmd_light_cback = func;

   return old;
}

mmf_attachment_cback mm_set_attachment_cback(mmf_attachment_cback func)
{
   mmf_attachment_cback old = mmd_attachment_cback;

   mmd_attachment_cback = func;

   return old;
}

// only has an effect in debug build of mesh renderer
void mm_debug_toggle()
{
   use_debug=!use_debug;
}


static void _mm_set_globals(mms_model *m, mms_custom_data *d)
{
   mmd_model=m;
   mmd_model_version=m->version;
   mmd_smatrs=mm_smatr_list(m);
   mmd_segs=mm_segment_list(m);
   mmd_smatsegs=mm_smatseg_list(m);
   mmd_mappings=mm_mapping_list(m);
   mmd_vert_uvns=mm_vert_uvn_list(m);
   mmd_vert_vecs=mm_vert_vec_list(m);
   mmd_pgons=mm_pgon_list(m);
   mmd_norms=mm_norm_list(m);
   mmd_weights=mm_weight_list(m);
   if (d)
      mmd_custom_data = d;
   else 
      mmd_custom_data = &_mm_dummy_custom_data;
}


//// PIPELINES
void mm_set_render_pipeline(ubyte pipe)
{
   if (pipe >= mmd_num_rpipes || !mmd_rpipelines[pipe].transform)
   {
      CriticalMsg1("mm_set_render_pipeline: pipeline %d not supported\n",pipe);
      return;
   }
   render_pipeline = &mmd_rpipelines[pipe];
}


#include <ps2zone.h>
#ifdef DARK_PLATFORM_PS2
#include <g2.h>
// ---- Creature meshes the PS2 way (`!mmfast`, default 1; 2 = compute both
// ways, count differences in mf:bad*, draw the old way)
// The engine transforms a mesh per segment through r3's object stack,
// lights each chunk through the light callback with r3's transforms and
// hands every triangle to r3_draw_poly -> lgd3d: ~2 ms per guard.  Here
// each segment's transforms come from the same matrix calls without the
// stack (r3_ps2_object_trans), the points from r3's VU0 loop into compact
// buffers (r3_ps2_xform_pts, same values), the light values from mlight's
// own loop with the segment's transform (mm_ps2_multi_light), and the
// visible triangles go into the MD model VU1 batches (gs_backend.c
// Ps2GsMdListPoly) from corner lists baked once per model.  Frames in
// which a point is behind the camera or far off screen take the old path.
int g_ps2MmFast = 1;
extern int r3_ps2_xform_pts(int n, const mxs_trans *o2c, const mxs_vector *src, float *dst, int *sxy);
extern void r3_ps2_object_trans(const mxs_trans *t, mxs_trans *o2w, mxs_trans *o2c, mxs_vector *vino);
extern int r3_ps2_mesh_space(void);
extern void r3_ps2_force_setup(void);
extern int g_r3Ps2Lgd3d;              // r3d/primfunc.c
extern fix r3d_x_off, r3d_y_off;      // r3d/space.c
extern void lgd3d_ps2_md_begin(void);
extern void lgd3d_ps2_md_proj(int ok, long xoff, long yoff);
extern int lgd3d_ps2_md_list_ok(void);
extern int lgd3d_ps2_md_list_colors(int nl, const float *lit, int rgb, uint32 *qw);
extern int lgd3d_ps2_md_list_tex(grs_bitmap *bm);
extern int lgd3d_ps2_md_list_solid(int nl, const float *lit, int rgb, uint32 *qw);
extern void Ps2GsMdListPoly(int n, const uint32 *c, const uchar *pts, const ulong *ofs,
                            const uint32 *colQw);
extern int mm_ps2_weighted_points(mms_data_chunk *d, quat *qchild, const mxs_trans *o2c,
                                  float *pts, int *sxy);
extern void mm_ps2_stretchy_normals(mms_segment *s, const float *pts, const int *sxy, float *norms);
static void mm_setup_material(int index);

static mmf_light_cback mmd_ps2_light_base;
static mmf_ps2_light_cback mmd_ps2_light;

void mm_ps2_set_light_callback(mmf_light_cback base, mmf_ps2_light_cback func)
{
   mmd_ps2_light_base = base;
   mmd_ps2_light = func;
}

#define MMF_MAXV 511     // lgd3d_ps2_md_list_colors takes < 512
#define MMF_MAXP 1024
#define MMF_MAXA 16
#define MMF_SLOTS 16

typedef struct {
   mms_model *m;
   ushort verts, pgons;
   ulong pgon_off, uvn_off;
   int ok;
   uint32 *corners;   // per polygon (v | v << 16, u, v) of v[2], v[1], v[0]
   ushort *toff;      // per polygon 16 * v[2], v[1], v[0] (Ps2GsMdListTris)
   void *uvraw;       // uvq's block
   float *uvq;        // per vertex (u, v, 0, 0), 16-byte aligned
   uint32 use;
} sMmfBake;
static sMmfBake g_mmf[MMF_SLOTS];
static uint32 g_mmfClock;

static float g_mmfPts[MMF_MAXV][4] __attribute__((aligned(16)));   // x, y, z, w
static int g_mmfSxy[MMF_MAXV][2];                                    // grp.sx, sy
static float g_mmfLit[3 * MMF_MAXV];
static float g_mmfNorms[MMF_MAXP];
static uint32 g_mmfColQw[4 * (MMF_MAXV + 1)] __attribute__((aligned(16)));
static uint32 g_mmfSolidQw[4 * (MMF_MAXV + 1)] __attribute__((aligned(16)));
static mxs_trans g_mmfAttach[MMF_MAXA];
static ulong g_mmfOfs[MMF_MAXV];     // point i at 16 i in g_mmfPts
// !mftri (default 1): triangles straight from the point, uv and colour
// arrays through Ps2GsMdListTris; 0 = Ps2GsMdListPoly per triangle.
int g_ps2MmTri = 1;
static ushort g_mmfTri[3 * MMF_MAXP];
extern void Ps2GsMdListTris(int ntri, const ushort *off, const uchar *pts,
                            const uchar *uvq, const uchar *col);
// Odd while mm_ps2_render asks for one model's joints, a new value per model
// (creature.cpp looks the creature up once per model).
int g_mmPs2Gen;
static uchar g_mmfR3[3][sizeof(r3s_point) + 2 * sizeof(float)];

static void mmf_material(int index, ulong *handle, mme_mat *type)
{
   // as mm_setup_material: version 1 models have the shorter record
   if (mmd_model_version == MM_ACCLD_VER) {
      mms_ssmatr *r = &((mms_ssmatr *)mmd_smatrs)[index];
      *handle = r->handle; *type = r->type;
   } else {
      mms_smatr *r = &mmd_smatrs[index];
      *handle = r->handle; *type = r->type;
   }
}

static void mmf_bake(sMmfBake *b, mms_model *m)
{
   int i, k;
   uint32 *w;
   b->ok = 0;
   if (b->corners) { Free(b->corners); b->corners = NULL; }
   if (b->toff) { Free(b->toff); b->toff = NULL; }
   if (b->uvraw) { Free(b->uvraw); b->uvraw = NULL; b->uvq = NULL; }
   if (m->verts > MMF_MAXV || m->pgons > MMF_MAXP) return;
   for (i = 0; i < m->segs; ++i) {   // every chunk within the model
      const mms_segment *sg = &mmd_segs[i];
      for (k = 0; k < sg->smatsegs; ++k) {
         const mms_data_chunk *d = &mmd_smatsegs[mmd_mappings[sg->map_start + k]].data;
         if (mmd_mappings[sg->map_start + k] >= m->smatsegs ||
             d->vert_start + d->verts > m->verts || d->pgon_start + d->pgons > m->pgons ||
             ((sg->flags & MMSEG_FLAG_STRETCHY) && d->weight_start + d->verts > m->weights))
            return;
      }
   }
   for (i = 0; i < m->pgons; ++i)
      if (mmd_pgons[i].norm >= m->pgons || mmd_pgons[i].smatr_id >= m->smatrs)
         return;
   w = b->corners = (uint32 *)Malloc(m->pgons * 9 * sizeof(uint32));
   b->toff = (ushort *)Malloc(m->pgons * 3 * sizeof(ushort));
   b->uvraw = Malloc(m->verts * 16 + 15);
   if (!w || !b->toff || !b->uvraw) return;
   b->uvq = (float *)(((ulong)b->uvraw + 15) & ~15ul);
   for (i = 0; i < m->pgons; ++i) {
      const mms_pgon *p = &mmd_pgons[i];
      for (k = 2; k >= 0; --k, w += 3) {   // mm_render_pgon_block's order
         const uint32 v = p->v[k];
         if (v >= m->verts) return;
         w[0] = v | (v << 16);
         memcpy(&w[1], &mmd_vert_uvns[v].u, 4);
         memcpy(&w[2], &mmd_vert_uvns[v].v, 4);
         b->toff[3 * i + 2 - k] = (ushort)(16 * v);
      }
   }
   for (i = 0; i < m->verts; ++i) {
      memcpy(&b->uvq[4 * i], &mmd_vert_uvns[i].u, 4);
      memcpy(&b->uvq[4 * i + 1], &mmd_vert_uvns[i].v, 4);
      b->uvq[4 * i + 2] = b->uvq[4 * i + 3] = 0.0f;
   }
   b->ok = 1;
}

static sMmfBake *mmf_get(mms_model *m)
{
   sMmfBake *b, *old = &g_mmf[0];
   int i;
   ++g_mmfClock;
   for (i = 0; i < MMF_SLOTS; ++i) {
      b = &g_mmf[i];
      if (b->m == m && b->verts == m->verts && b->pgons == m->pgons &&
          b->pgon_off == m->pgon_off && b->uvn_off == m->vert_uvn_off) {
         b->use = g_mmfClock;
         return b;
      }
      if (b->use < old->use) old = b;
   }
   b = old;
   b->m = m; b->verts = m->verts; b->pgons = m->pgons;
   b->pgon_off = m->pgon_off; b->uvn_off = m->vert_uvn_off;
   b->use = g_mmfClock;
   PS2_ZONE_COUNT("mf:bake", 1);   // TEMP
   mmf_bake(b, m);
   return b;
}

// A material group could not take the VU1 batch: its visible polygons as
// the engine draws them (r3_draw_poly), from the compact buffers.
static void mmf_draw_r3(const mms_pgon *p, int rgb)
{
   r3s_point *vl[3];
   int k;
   for (k = 0; k < 3; ++k) {
      const int v = p->v[2 - k];
      r3s_point *r = (r3s_point *)g_mmfR3[k];
      g2s_point *g = (g2s_point *)&r->grp;
      memset(r, 0, sizeof(g_mmfR3[k]));
      r->p.x = g_mmfPts[v][0]; r->p.y = g_mmfPts[v][1]; r->p.z = g_mmfPts[v][2];
      r->grp.sx = g_mmfSxy[v][0]; r->grp.sy = g_mmfSxy[v][1]; r->grp.w = g_mmfPts[v][3];
      r->grp.u = mmd_vert_uvns[v].u; r->grp.v = mmd_vert_uvns[v].v;
      if (rgb) { g->i = g_mmfLit[3 * v]; g->h = g_mmfLit[3 * v + 1]; g->d = g_mmfLit[3 * v + 2]; }
      else g->i = g_mmfLit[v];
      vl[k] = r;
   }
   r3_start_block();
   r3_draw_poly(3, vl);
   r3_end_block();
}

// Computes the model (points, light values, facing) into the compact
// buffers and, with draw, draws it.  0: the old path must do it (nothing
// has been drawn then).
static int mm_ps2_render(mms_model *m, mms_custom_data *d, int draw)
{
   const int rgb = mmd_rgb_lighting ? 1 : 0;
   const int ls = rgb ? 3 : 1;   // light values per point
   const int na = d ? d->num_attachments : 0;
   mxs_trans *att = d ? g_mmfAttach : NULL;
   sMmfBake *b;
   mms_segment *seg;
   int s, i, bad = 0;

   if (!g_r3Ps2Lgd3d || render_pipeline != &mmd_rpipelines[MM_RPIPE_HARDWARE] ||
       block_render_cback != mm_render_pgon_block || use_debug || !joint_pos_cback ||
       !stretchy_joint_cback || !mmd_light_cback || mmd_light_cback != mmd_ps2_light_base ||
       !mmd_ps2_light || m->verts > MMF_MAXV || m->pgons > MMF_MAXP || na > MMF_MAXA ||
       grd_gc.fill_type != FILL_NORM || !r3_ps2_mesh_space()) {
      PS2_ZONE_COUNT("mf:rstate", 1);   // TEMP
      return 0;
   }
   if (draw) {
      lgd3d_ps2_md_begin();
      lgd3d_ps2_md_proj(1, r3d_x_off, r3d_y_off);
      if (!lgd3d_ps2_md_list_ok()) {
         PS2_ZONE_COUNT("mf:rlgd", 1);   // TEMP
         return 0;
      }
   }
   PS2_ZONE_BEGIN(zf);   // TEMP
   _mm_set_globals(m, d);
   b = mmf_get(m);
   if (!b->ok) {
      PS2_ZONE_COUNT("mf:rbake", 1);   // TEMP
      return 0;
   }
   if (!g_mmfOfs[1])
      for (i = 0; i < MMF_MAXV; ++i) g_mmfOfs[i] = 16 * i;
   r3_start_block();   // w2c valid for r3_ps2_object_trans
   r3_end_block();
   PS2_ZONE_LAP(zf, "mf:setup");
   // mm_transform_seg_any per segment, without r3's stack
   g_mmPs2Gen = (g_mmPs2Gen + 1) | 1;   // odd: inside
   for (s = 0, seg = mmd_segs; s < m->segs; ++s, ++seg) {
      const int nss = seg->smatsegs;
      const mms_mapping *map = &mmd_mappings[seg->map_start];
      mxs_trans trans, o2w, o2c;
      mxs_vector vino;
      quat q;
      int c;
      if (!nss && !na) continue;
      PS2_ZONE_BEGIN(zs);   // TEMP
      if (seg->flags & MMSEG_FLAG_STRETCHY)
         stretchy_joint_cback(m, seg->joint_id, &trans, &q);
      else
         joint_pos_cback(m, seg->joint_id, &trans);
      PS2_ZONE_LAP(zs, "mf:joint");
      r3_ps2_object_trans(&trans, &o2w, &o2c, &vino);
      PS2_ZONE_LAP(zs, "mf:otrans");
      for (c = 0; c < nss; ++c) {
         mms_data_chunk *dc = &mmd_smatsegs[map[c]].data;
         const int v0 = dc->vert_start;
         if (!dc->verts) continue;
         if (seg->flags & MMSEG_FLAG_STRETCHY) {
            bad |= mm_ps2_weighted_points(dc, &q, &o2c, g_mmfPts[0], g_mmfSxy[0]);
            PS2_ZONE_LAP(zs, "mf:wpts");
         } else {
            int j;
            bad |= r3_ps2_xform_pts(dc->verts, &o2c, &mmd_vert_vecs[v0], g_mmfPts[v0], g_mmfSxy[v0]);
            PS2_ZONE_LAP(zs, "mf:rpts");
            for (j = dc->pgon_start; j < dc->pgon_start + dc->pgons; j++)
               g_mmfNorms[j] = mx_dot_vec(&vino, &mmd_norms[j]);
            PS2_ZONE_LAP(zs, "mf:rnorm");
         }
         mmd_ps2_light(dc->verts, &g_mmfLit[ls * v0], mmd_vert_uvns + v0, mmd_vert_vecs + v0, &o2w);
         PS2_ZONE_LAP(zs, "mf:light");
      }
      PS2_ZONE_END(zs, "mf:segatt");
      if (na) {   // _mm_transform_attachments
         int a;
         for (a = 0; a < na; ++a)
            if (d->attachment_list[a].segment_index == s)
               mx_mul_trans(&att[a], &trans, &d->attachment_list[a].relative_trans);
      }
   }
   ++g_mmPs2Gen;   // even: outside
   PS2_ZONE_LAP(zf, "mf:segs");
   if (bad) {
      PS2_ZONE_COUNT("mf:rclip", 1);   // TEMP
      PS2_ZONE_END(zf, "mf:bail");
      return 0;
   }
   for (s = 0, seg = mmd_segs; s < m->segs; ++s, ++seg)
      if (seg->flags & MMSEG_FLAG_STRETCHY)
         mm_ps2_stretchy_normals(seg, g_mmfPts[0], g_mmfSxy[0], g_mmfNorms);
   PS2_ZONE_LAP(zf, "mf:snorms");
   if (!draw) {
      PS2_ZONE_END(zf, "mf:check");
      return 1;
   }
   if (!lgd3d_ps2_md_list_colors(m->verts, g_mmfLit, rgb, g_mmfColQw)) {
      PS2_ZONE_COUNT("mf:rcolor", 1);   // TEMP
      PS2_ZONE_END(zf, "mf:bail");
      return 0;
   }
   PS2_ZONE_LAP(zf, "mf:colors");
   // _mm_hardware_render -> mm_render_pgon_block, polygons in model order
   {
      const uint32 *w = b->corners;
      const mms_pgon *p = mmd_pgons;
      const uint32 *col = g_mmfColQw;
      int cur = -1, ok = 0, drawn = 0, tri = 0, ntri = 0;
      for (i = 0; i < m->pgons; ++i, ++p, w += 9) {
         if ((g_mmfNorms[p->norm] + p->d) <= 0.0)
            continue;
         if (p->smatr_id != cur) {
            ulong handle;
            mme_mat type;
            if (ntri) {
               Ps2GsMdListTris(ntri, g_mmfTri, (const uchar *)g_mmfPts, (const uchar *)b->uvq,
                               (const uchar *)col);
               ntri = 0;
            }
            cur = p->smatr_id;
            mmf_material(cur, &handle, &type);
            tri = 0;
            if (type == MM_MAT_TMAP) {
               grs_bitmap *bm = (grs_bitmap *)mm_resolve_texture(handle);
               col = g_mmfColQw;
               ok = bm && lgd3d_ps2_md_list_tex(bm);
            } else {
               r3_set_color(((cur+50)%255)+1);
               col = g_mmfSolidQw;
               ok = lgd3d_ps2_md_list_solid(m->verts, g_mmfLit, rgb, g_mmfSolidQw);
            }
            tri = ok && g_ps2MmTri;
            if (!ok) {
               PS2_ZONE_COUNT("mf:r3group", 1);   // TEMP
               r3_ps2_force_setup();
               mm_setup_material(cur);
            }
         }
         if (tri) {
            const ushort *o = &b->toff[3 * i];
            g_mmfTri[3 * ntri] = o[0]; g_mmfTri[3 * ntri + 1] = o[1]; g_mmfTri[3 * ntri + 2] = o[2];
            ++ntri;
         } else if (ok)
            Ps2GsMdListPoly(3, w, (const uchar *)g_mmfPts, g_mmfOfs, col);
         else
            mmf_draw_r3(p, rgb);
         ++drawn;
      }
      if (ntri)
         Ps2GsMdListTris(ntri, g_mmfTri, (const uchar *)g_mmfPts, (const uchar *)b->uvq,
                         (const uchar *)col);
      PS2_ZONE_COUNT("mf:polys", drawn);   // TEMP
      PS2_ZONE_LAP(zf, "mf:draw");
      r3_ps2_force_setup();
      if (cur >= 0)
         mm_setup_material(cur);   // r3's context as the engine leaves it
   }
   for (i = na - 1; i >= 0; --i)
      (*mmd_attachment_cback)(&att[i], &d->attachment_list[i]);
   current_smatr_id = -1;
   mmd_tmap_mode = R3_PL_TEXTURE;
   PS2_ZONE_END(zf, "mf:attach");
   return 1;
}

// !mmfast 2: the engine's transform has just filled its buffers; compute
// the same model the PS2 way and count the differences (bitwise).
static void mm_ps2_check(mms_model *m, mms_custom_data *d)
{
   const int rgb = mmd_rgb_lighting ? 1 : 0;
   int i, bv = 0, bs = 0, bl = 0, bn = 0, ba = 0, bv4 = 0, bs4 = 0, bl4 = 0;
   if (!mm_ps2_render(m, d, 0)) {
      PS2_ZONE_COUNT("mf:cskip", 1);
      return;
   }
   for (i = 0; i < m->verts; ++i) {
      const r3s_point *p = mmd_buff_point(i);
      const g2s_point *g = (const g2s_point *)&p->grp;
      if (memcmp(&p->p, g_mmfPts[i], 12) || memcmp(&p->grp.w, &g_mmfPts[i][3], 4)) ++bv;
      if (p->grp.sx != g_mmfSxy[i][0] || p->grp.sy != g_mmfSxy[i][1]) ++bs;
      {   // beyond rounding: 1e-5 of the point's size (x and y are scaled to
          // the screen in projection space), a quarter pixel (16.16), half a
          // colour step of light
         const float *q = g_mmfPts[i];
         const float ax = p->p.x < 0 ? -p->p.x : p->p.x, ay = p->p.y < 0 ? -p->p.y : p->p.y;
         const float az = p->p.z < 0 ? -p->p.z : p->p.z;
         const float tol = 1e-5f * (ax + ay + az + 1.0f);
         int c;
         const float dx = p->p.x - q[0], dy = p->p.y - q[1], dz = p->p.z - q[2];
         const int ex = p->grp.sx - g_mmfSxy[i][0], ey = p->grp.sy - g_mmfSxy[i][1];
         if (dx > tol || -dx > tol || dy > tol || -dy > tol || dz > tol || -dz > tol) ++bv4;
         if (ex > 0x4000 || -ex > 0x4000 || ey > 0x4000 || -ey > 0x4000) ++bs4;
         for (c = 0; c < (rgb ? 3 : 1); ++c) {
            const float *gl = rgb ? (c == 0 ? &g->i : c == 1 ? &g->h : &g->d) : &g->i;
            const float dl = *gl - g_mmfLit[(rgb ? 3 : 1) * i + c];
            if (dl > 1.0f / 512 || -dl > 1.0f / 512) { ++bl4; break; }
         }
      }
      if (rgb ? (memcmp(&g->i, &g_mmfLit[3 * i], 4) || memcmp(&g->h, &g_mmfLit[3 * i + 1], 4) ||
                 memcmp(&g->d, &g_mmfLit[3 * i + 2], 4))
              : memcmp(&g->i, &g_mmfLit[i], 4)) ++bl;
   }
   for (i = 0; i < m->pgons; ++i) {
      const mms_pgon *p = &mmd_pgons[i];
      const int a = (mmd_buff_norms[p->norm] + p->d) <= 0.0;
      const int c = (g_mmfNorms[p->norm] + p->d) <= 0.0;
      if (a != c) ++bn;
   }
   for (i = 0; d && i < d->num_attachments; ++i)
      if (memcmp(&mmd_buff_attach_trans[i], &g_mmfAttach[i], sizeof(mxs_trans))) ++ba;
   PS2_ZONE_COUNT("mf:chk", 1);
   if (bv) PS2_ZONE_COUNT("mf:badpt", bv);
   if (bv4) PS2_ZONE_COUNT("mf:badpt4", bv4);
   if (bs4) PS2_ZONE_COUNT("mf:badsxy4", bs4);
   if (bl4) PS2_ZONE_COUNT("mf:badlit4", bl4);
   if (bs) PS2_ZONE_COUNT("mf:badsxy", bs);
   if (bl) PS2_ZONE_COUNT("mf:badlit", bl);
   if (bn) PS2_ZONE_COUNT("mf:badface", bn);
   if (ba) PS2_ZONE_COUNT("mf:badatt", ba);
}
#endif

#include <ps2zone.h>
void mm_render_model(mms_model *m, mms_custom_data *d, ulong flags)
{
   void *buff;

   TEST_VERSION("mm_render_model", m);

   AssertMsg(render_pipeline,
             "must call mm_init before rendering mesh model\n");
#ifdef DARK_PLATFORM_PS2
   if (g_ps2MmFast == 1) {
      int r;
      PS2_ZONE_BEGIN(zp);   // TEMP
      r = mm_ps2_render(m, d, 1);
      PS2_ZONE_END(zp, "mf:all");
      if (r) return;
   }
#endif

   // The real work, as you can see, varies by pipeline.
   {
      // allocate space for the buffer
      buff = (void *)Malloc(render_pipeline->buffsize(m, d));
      render_pipeline->set_buff(m, d, buff);
      _mm_set_globals(m, d);

#ifdef DARK_PLATFORM_PS2
      PS2_ZONE_COUNT("mm:polys", m->pgons);   // TEMP
      PS2_ZONE_COUNT("mm:verts", m->verts);   // TEMP
#endif
      // transform points per segment, as well as normals and lights
      PS2_ZONE_BEGIN(z0);
      render_pipeline->transform(m, flags);
      PS2_ZONE_END(z0, "mm:xform");
#ifdef DARK_PLATFORM_PS2
      if (g_ps2MmFast == 2)
         mm_ps2_check(m, d);
#endif

      // sort--or not
      PS2_ZONE_BEGIN(z1);
      render_pipeline->sort(m, flags);
      PS2_ZONE_END(z1, "mm:sort");

      // call appropriate render func
      PS2_ZONE_BEGIN(z2);
      render_pipeline->render(m);
      PS2_ZONE_END(z2, "mm:render");
   }

   Free(buff);
}


///// PIPELINE COMPONENTS WHICH ARE ALSO EXTERNALLY CALLABLE

///// WRAPPERS TO EXPORT THE CURRENT BUFFER MANAGEMENT, TRANSFORM,
///// SORT, AND RENDER FUNCTIONS

void mm_transform_only(mms_model *m, ulong flags)
{
   TEST_VERSION("mm_transform_only", m);
   _mm_set_globals(m, mmd_custom_data);
   render_pipeline->transform(m, flags);
}


void mm_sort_only(mms_model *m, ulong flags)
{
   TEST_VERSION("mm_sort_only", m);
   _mm_set_globals(m, mmd_custom_data);
   render_pipeline->sort(m, flags);
}


void mm_render_only(mms_model *m)
{
   TEST_VERSION("mm_render_only", m);
   _mm_set_globals(m, mmd_custom_data);
   render_pipeline->render(m);
}


int mm_buffsize(mms_model *m, mms_custom_data *d)
{
   return render_pipeline->buffsize(m, d);
}


void mm_set_buff(mms_model *m, mms_custom_data *d, void *buff)
{
   render_pipeline->set_buff(m, d, buff);
}


///// POLYSORT PIPELINE (INTERNAL)

// When we sort by polygon we render the model by transforming all of
// the points for all segments and then sorting the polys and
// rendering them.  The sorting method chosen is based on model
// layout.

static void _mm_poly_transform(mms_model *m, ulong flags)
{
   int i;
   mms_segment *segptr;

#if 0 // need bounding data fields in mesh structure
   // Per object lighting setup
   if (mmd_light_setup_cback)
      mmd_light_setup_cback(&m->bmin,&m->bmax);
#endif

   // decide which segment transformer to use
   SET_SEG_TRANSFORM(m->layout, flags);

   segptr = mmd_segs;
   // iterate through segs, transforming vertex positions and normals,
   // and setting uvs.
   for(i = 0; i < m->segs; i++, segptr++)
   {
      transform_seg(segptr, i);
   }
   // calc normals for stretchy segments.  must be done after all segment
   // vertices have been transformed, since triangles may have vertices in
   // more than one segment.
   segptr = mmd_segs;
   for(i = 0; i < m->segs; i++, segptr++)
   {
      if(segptr->flags & MMSEG_FLAG_STRETCHY)
      {
         PS2_ZONE_BEGIN(zn);
         mm_transform_stretchy_normals(segptr);
         PS2_ZONE_END(zn, "mm:snorms");
      }
   }
}


static void _mm_poly_sort(mms_model *m, ulong flags)
{
   SET_POLYSORT(m->layout, flags);
   polysort(m);
}


static void _mm_poly_render(mms_model *m)
{
   int i;
   current_smatr_id=-1; // cached material value;

   block_render_cback(mmd_buff_sorted_pgons, m->pgons);
//   if(m->smatrs==1) // don't bother 
//   {
//      mm_setup_material(0);
//      mm_render_pgon_smatr_block(mmd_buff_sorted_pgons,m->pgons);
//   } else
//   {
//      mm_render_pgon_block(mmd_buff_sorted_pgons,m->pgons);
//   }

   for (i = mmd_custom_data->num_attachments - 1; i >= 0; --i)
      (*mmd_attachment_cback)(&mmd_buff_attach_trans[i],
                              &mmd_custom_data->attachment_list[i]);

   current_smatr_id=-1; // cached material value;
   if(use_debug) // draw joint positions
   {
      mm_dbg_draw_joints(m);
   }
   // reset the tmap mode
   // @TODO: figger out why this is here (Mat, 3/9/98)
   mmd_tmap_mode = R3_PL_TEXTURE;
}


static int _mm_poly_buffsize(mms_model *m, mms_custom_data *d)
{
   int size;

   // need space for transformed points
   size=m->verts*r3d_glob.cur_stride;

   // space for normal dot prods
   buff_norm_off = size;
   size+=sizeof(float)*(m->pgons);

   // space for sorted pgons
   buff_spgon_off = size;
   size+=sizeof(mms_pgon)*(m->pgons);

   buff_attach_off = size;
   if (d) 
      size += sizeof(mxs_trans) * (d->num_attachments);

   return size;
}


static void _mm_poly_set_buff(mms_model *m, mms_custom_data *d, void *buff)
{
   mmd_buff=buff;
   mmd_buff_points=buff;
   mmd_buff_norms = (float *)((uchar *)buff + buff_norm_off);
   mmd_buff_sorted_pgons=(mms_pgon *)((uchar *)buff + buff_spgon_off);
   mmd_buff_attach_trans = (mxs_trans *)((uchar*)buff + buff_attach_off);
}


///// HARDWARE PIPELINE (INTERNAL)

// Our hardware rendering assumes that we are letting the hardware
// zbuffer sort our polygons for us.  We render in material order.

// We have no separate transform function, reusing the one for poly
// sorting.

static void _mm_hardware_sort(mms_model *m, ulong flags)
{
#ifndef SHIP
   if (m->layout != MM_LAYOUT_MAT)
      Warning(("_mm_hardware_sort: mesh model not in material order.\n"));
#endif // ~SHIP

   return;
}


static void _mm_hardware_render(mms_model *m)
{
   int i;

   current_smatr_id = -1; // cached material value;

   block_render_cback(mmd_pgons, m->pgons);

   current_smatr_id = -1; // cached material value;

   // use callback to render any attachments
   for (i = mmd_custom_data->num_attachments - 1; i >= 0; --i)
      (*mmd_attachment_cback)(&mmd_buff_attach_trans[i],
                              &mmd_custom_data->attachment_list[i]);

   if (use_debug) // draw joint positions
      mm_dbg_draw_joints(m);

   // reset the tmap mode
   mmd_tmap_mode = R3_PL_TEXTURE;
}


static int _mm_hardware_buffsize(mms_model *m, mms_custom_data *d)
{
   int size;

   // need space for transformed points
   size = m->verts * r3d_glob.cur_stride;

   // space for normal dot prods
   buff_norm_off = size;
   size += sizeof(float) * (m->pgons);

   buff_attach_off = size;
   if (d) 
      size +=sizeof(mxs_trans) * (d->num_attachments);

   return size;
}


static void _mm_hardware_set_buff(mms_model *m, mms_custom_data *d, 
                                  void *buff)
{
   mmd_buff = buff;
   mmd_buff_points = buff;
   mmd_buff_norms = (float *)((uchar *)buff + buff_norm_off);
   mmd_buff_attach_trans = (mxs_trans *)((uchar*)buff + buff_attach_off);
}


///////////

// currently assumes always gouraud shaded.
static void mm_setup_material(int index)
{
   ulong handle;
   mme_mat type;
   int gouraud = mmd_rgb_lighting ? R3_PL_RGB_GOURAUD : R3_PL_GOURAUD;

   // Gold's stock creature meshes use the version-1 material record.  The
   // rest of the mesh layout is shared with version 2, but the v2 material
   // inserts alpha/self-illumination fields before the texture handle.  Read
   // the record with the layout declared by the model instead of indexing it
   // as the larger v2 structure.
   if (mmd_model_version == MM_ACCLD_VER)
   {
      mms_ssmatr *r = &((mms_ssmatr *)mmd_smatrs)[index];
      handle = r->handle;
      type = r->type;
   }
   else
   {
      mms_smatr *r = &mmd_smatrs[index];
      handle = r->handle;
      type = r->type;
   }

   if(type==MM_MAT_TMAP)
   {
      r3s_texture texture = mm_resolve_texture(handle);
      r3_set_polygon_context(gouraud | R3_PL_POLYGON | mmd_tmap_mode);
      r3_set_texture(texture);
   } else
   {
      r3_set_polygon_context(gouraud | R3_PL_POLYGON);
      r3_set_color(((index+50)%255)+1);
   }
   current_smatr_id=index;
}

static void setup_fake_material(int index)
{
   r3_set_polygon_context(R3_PL_UNLIT | R3_PL_POLYGON | R3_PL_SOLID);
   r3_set_color(((index+50)%255)+1);
}

static r3s_phandle vlist[3];

// XXX TO DO: make these for loops better
void mm_render_pgon_block(mms_pgon *pgons, int num)
{
   int i;
   mms_pgon *p = pgons;

   // unset previously set material.
   current_smatr_id=-1;

   r3_start_block();
   for(i = num + 1; --i; p++) // iterate num times
   {
      // Bail if it isn't facing you
      // use the cached normal dot prod
      if ((mmd_buff_norms[p->norm] + p->d) <= 0.0)
         continue;
    
      // set context if material has changed
      if(p->smatr_id!=current_smatr_id)
      {
         mm_setup_material(p->smatr_id);
      }

#ifdef DBG_ON
      if(use_debug)
      {
         setup_fake_material(p->norm);
      }
#endif
      // Set vlist to contain the list of verts
      vlist[2] = mmd_buff_point(p->v[0]);
      vlist[1] = mmd_buff_point(p->v[1]);
      vlist[0] = mmd_buff_point(p->v[2]);

      r3_draw_poly(3,vlist);
   }
   r3_end_block();
}

#if 0 // don't maintain this separately.  extra IF per poly isn't going to kill 'ya
static void mm_render_pgon_smatr_block(mms_pgon *pgons,int num)
{
   int i;
   mms_pgon *p=pgons;

   r3_start_block();
   for(i=0;i<num;i++,p++)
   {
      // Bail if it isn't facing you
      // use the cached normal dot prod
      if ((mmd_buff_norms[p->norm] + p->d) <= 0.0)
         continue;

#ifdef DBG_ON
      if(use_debug)
      {
         setup_fake_material(p->norm);
      }
#endif
    
      // Set vlist to contain the list of verts
      vlist[2] = mmd_buff_point(p->v[0]);
      vlist[1] = mmd_buff_point(p->v[1]);
      vlist[0] = mmd_buff_point(p->v[2]);

      r3_draw_poly(3,vlist);
   }
   r3_end_block();
}
#endif


// not supported yet
// both may require poly sort mapping
void mm_render_smatr(mms_smatr *r);
void mm_render_segment(mms_segment *s);


// You should set to R3_PL_TEXTURE or R3_PL_TEXTURE_LINEAR
void mm_set_tmap_mode(ulong mode)
{
   mmd_tmap_mode = mode;
}

////// UTILITIES TO HELP APP PARSE MESH MODEL FORMAT

// returns -1 if none found
int mm_segment_from_joint(mms_model *m, uint joint_index)
{
   int i;
   int num_segs = m->segs;
   mms_segment *seg = mm_segment_list(m);

   for(i = 0; i < num_segs; ++seg, ++i)
      if (seg->joint_id == joint_index)
         return i;

   return -1;
}


int mm_rigid_segment_from_joint(mms_model *m, uint joint_index)
{
   int i;
   int num_segs = m->segs;
   mms_segment *seg = mm_segment_list(m);

   for(i = 0; i < num_segs; ++seg, ++i)
      if (seg->joint_id == joint_index
       && !(seg->flags & MMSEG_FLAG_STRETCHY))
         return i;

   return -1;
}

float mm_set_global_alpha(float fNewGlobalAlpha)
{
    return 0.0f; // TODO
}

float mm_set_global_glow_level(float fNewGlowLevel)
{
    return 0.0f; // TODO
}



///// RAYCAST AGAINST MESH MODEL


// a hatful of globals
static mxs_vector g_ray;
static mxs_vector g_ray_normal;       // unit vector parallel to ray
static float g_ray_length;


static bool test_ray_against_segment(mms_segment *segment,
                                     mms_ray_hit_detect_info *detect_info)
{
   int i, j, list_end;
   mms_mapping *map;
   mms_pgon *polygon;
   mms_data_chunk *data;
   mxs_plane plane;
   mxs_vector *a, *b, *c;
   mxs_vector ab, bc, ca;
   mxs_real dist_to_start, dist_to_end;
   float intersection_time;
   mxs_vector intersection_point;
   mxs_vector vert_to_intersection;
   mxs_vector cross_test;
   bool hit = FALSE;

   map = &mmd_mappings[segment->map_start];
   for(i = 0; i < segment->smatsegs; ++map, ++i) {
      data = &mmd_smatsegs[*map].data;
      polygon = &mmd_pgons[data->pgon_start];
      list_end = data->pgon_start + data->pgons;

      for (j = data->pgon_start; j < list_end; ++polygon, ++j) {
         a = &mmd_buff_point(polygon->v[0])->p;
         b = &mmd_buff_point(polygon->v[1])->p;
         c = &mmd_buff_point(polygon->v[2])->p;

         // We need the plane which contains our triangle and faces
         // out.
         mx_sub_vec(&ab, b, a);
         mx_sub_vec(&bc, c, b);
         mx_cross_vec(&plane.v, &bc, &ab);
         mx_negeq_vec(&plane.v);

         // backface check
         if (mx_dot_vec(&plane.v, &g_ray_normal) > 0.0)
            continue;

         mx_normeq_vec(&plane.v);
         plane.d = -mx_dot_vec(&plane.v, a);

         // Next, we intersect the ray against the plane.  dist_to_end
         // should actually be negative if the plane is on our cast.
         dist_to_start = mx_dot_vec(detect_info->start, &plane.v) + plane.d;
         if (dist_to_start < 0.0)
            continue;

         dist_to_end = mx_dot_vec(detect_info->end, &plane.v) + plane.d;
         if (dist_to_end > 0.0)
            continue;

         intersection_time = dist_to_start / (dist_to_start - dist_to_end);
         if (intersection_time > detect_info->hit_time)
            continue;

         mx_scale_add_vec(&intersection_point, detect_info->start,
                          &g_ray, intersection_time);

         // And now the traditional are-we-to-the-right-of-every-edge
         // test.  Since our polygons are always triangles we unroll
         // this into three tests.

         // first side: ab
         mx_sub_vec(&vert_to_intersection, &intersection_point, a);
         mx_cross_vec(&cross_test, &vert_to_intersection, &ab);
         if (mx_dot_vec(&cross_test, &g_ray) < 0.0)
            continue;

         // second side: bc
         mx_sub_vec(&vert_to_intersection, &intersection_point, b);
         mx_cross_vec(&cross_test, &vert_to_intersection, &bc);
         if (mx_dot_vec(&cross_test, &g_ray) < 0.0)
            continue;

         // third side: ca
         mx_sub_vec(&ca, a, c);

         mx_sub_vec(&vert_to_intersection, &intersection_point, c);
         mx_cross_vec(&cross_test, &vert_to_intersection, &ca);
         if (mx_dot_vec(&cross_test, &g_ray) < 0.0)
            continue;

         detect_info->polygon_index = j;
         detect_info->hit_point = intersection_point;
         detect_info->hit_normal = plane.v;
         detect_info->hit_time = intersection_time;

         hit = TRUE;
         if (detect_info->early_out)
            return TRUE;
      }
   }

   return hit;
}


static int ray_sphere_test(mms_ray_hit_detect_info *detect_info)
{
   float proj, center_to_ray_2;
   mxs_vector center_to_start;

   // Is the bounding sphere past either end of our ray?
   mx_sub_vec(&center_to_start, detect_info->bound_center,
              detect_info->start);
   proj = mx_dot_vec(&center_to_start, &g_ray_normal);

   if (proj < -detect_info->bound_radius
    || proj > (g_ray_length + detect_info->bound_radius))
      return FALSE;

   // Is the sphere center further than the radius from the ray?
   center_to_ray_2 = mx_mag2_vec(&center_to_start) - (proj * proj);
   if (center_to_ray_2
     > (detect_info->bound_radius * detect_info->bound_radius))
      return FALSE;

   return TRUE;
}


// This is a raycast against a mesh model.  Before it is called, the
// client app should make sure the joint callbacks are all in place.
BOOL mm_ray_hit_detect(mms_model *model,
                       mms_ray_hit_detect_info *detect_info)
{
   mms_segment *segment;
   int i, num_segments;

   mx_sub_vec(&g_ray, detect_info->end, detect_info->start);
   g_ray_length = mx_norm_vec(&g_ray_normal, &g_ray);
   detect_info->result = FALSE;
   detect_info->hit_time = 1.0;

   _mm_set_globals(model, NULL);
   SET_SEG_O2W(model->layout, flags);

   // @TODO: bounding sphere test
   if (!ray_sphere_test(detect_info))
      return FALSE;

   // We traverse the multiped one segment at a time, rotating our
   // segments incrementally in case we're doing the early-out thing.
   // We handle all non-stretchy segments first, since the stretchy
   // ones can depend on them.  This is only really an optimization if
   // we're allowing an early exit.
   num_segments = model->segs;

   segment = mmd_segs;
   for (i = 0; i < num_segments; ++segment, ++i)
      if (!(segment->flags & MMSEG_FLAG_STRETCHY))
         (*o2w_seg)(segment);

   segment = mmd_segs;
   for (i = 0; i < num_segments; ++segment, ++i)
      if (!(segment->flags & MMSEG_FLAG_STRETCHY))
         if (test_ray_against_segment(segment, detect_info)) {
            detect_info->result = TRUE;
            detect_info->segment_index = i;
            if (detect_info->early_out)
               goto done;
         }

   segment = mmd_segs;
   for (i = 0; i < num_segments; ++segment, ++i)
      if (segment->flags & MMSEG_FLAG_STRETCHY)
         (*o2w_seg)(segment);

   segment = mmd_segs;
   for (i = 0; i < num_segments; ++segment, ++i)
      if (segment->flags & MMSEG_FLAG_STRETCHY)
         if (test_ray_against_segment(segment, detect_info)) {
            detect_info->result = TRUE;
            detect_info->segment_index = i;
            if (detect_info->early_out)
               goto done;
         }

done:
   return detect_info->result;
}
