/*
 * $Source: x:/prj/tech/libsrc/md/RCS/render.c $
 * $Revision: 1.28 $
 * $Date: 1998/06/30 18:56:08 $
 *
 * Model Library rendering routines
 *
 */

#include <string.h>
#include <stdlib.h>
#include <stdio.h>

#include <md.h>
#include <md_.h>
#include <r3d.h>
#include <lg.h>
#include <mprintf.h>
#include <g2.h> // g2s_point
#include <lgd3d.h>

// These could be legitimately shared between objects recursing...
static int         def_vcolor_tab[MD_TAB_SIZE];
static r3s_texture def_vtext_tab[MD_TAB_SIZE];
static mdf_vcall   def_vcall_tab[MD_TAB_SIZE];
static mxs_vector  def_vhot_tab[MD_TAB_SIZE];

int *mdd_vcolor_tab = def_vcolor_tab;
r3s_texture *mdd_vtext_tab = def_vtext_tab;
mdf_vcall *mdd_vcall_tab = def_vcall_tab;
mxs_vector *mdd_vhot_tab = def_vhot_tab;


// Call if you want to reset the tables
// use only if you are sneaky
#include <ps2zone.h>

#ifdef DARK_PLATFORM_PS2
// Model polygons that need no clipping go straight into lgd3d's polygon
// buffer (lgd3d_ps2_md_poly) instead of through r3_draw_poly.  `!mddirect 0`
// = always the r3 path.
int g_ps2MdDirect = 1;
extern int g_r3Ps2Lgd3d;   // r3d/primfunc.c
extern int lgd3d_ps2_md_poly(int n, r3s_point **ppl, grs_bitmap *bm,
                             const float *uv, const float *lit, int rgb);
extern void lgd3d_ps2_md_begin(void);
extern void lgd3d_ps2_md_proj(int ok, long xoff, long yoff);
extern fix r3d_x_off, r3d_y_off;   // r3d/space.c
extern void r3_ps2_force_setup(void);
static int g_mdDirectUsed;
#define MD_DIRECT_MAX 16
#endif

void md_reset_tables()
{
   mdd_vcolor_tab = def_vcolor_tab;
   mdd_vtext_tab = def_vtext_tab;
   mdd_vcall_tab = def_vcall_tab;
   mdd_vhot_tab = def_vhot_tab;
}

// All the context that's fit to save
mds_con mdd;

// These are all kind of global
// These are for controlling the lighting type, and the
// primitive type
mds_parm   *mdd_parms;     // current parms
ubyte      mdd_type_and=0xFF;  // mask for pgon type at render time
ubyte      mdd_type_or=0;   // mask for pgon type at render time

// Texture
ulong       mdd_tmap_mode=R3_PL_TEXTURE;  // default to perspective

// global
static bool render_b2f = TRUE; //render back to front?

bool        mdd_rgb_lighting = FALSE; // if true, use RGB lighting

// Retail enables version 4 material translucency and self illumination by
// default.  The public setters survived in md.h, but the state and their
// implementations were missing from this reconstruction.
static bool use_alpha = TRUE;
static bool use_illum = TRUE;
static float alpha_scale = 1.0;

// Pgon callback, global
static mdf_pgon_cback pgon_callback=md_render_pgon;
static mdf_render_pgon_cback render_pgon_callback=0;

// Subobject callback, global
static mdf_subobj_cback mdd_subobj_cback=NULL;

// Lighting callback, global
static mdf_light_setup_cback mdd_light_setup_cback=NULL;
static mdf_light_cback mdd_light_cback=NULL;
static mdf_light_obj_cback mdd_light_obj_cback=NULL;

// Vertex list.  Pretty darn big.
// Temporary state
static r3s_phandle vlist[64];

// temporary
static int buff_light_off; // where the light vals start
static int buff_norm_off;  // where the norm values are start

// Model polygon offsets come from the model BSP and are normally trusted.
// Reject a damaged entry here so a bad model cannot turn into arbitrary
// indexed reads in either of the two polygon rendering paths.
static bool md_pgon_valid(mds_pgon *p)
{
   uchar *model_start;
   uchar *pgon_start;
   uchar *pgon_end;
   uchar *cursor;
   ulong bytes;
   int i;
   int norm_count;
   int light_count;
   int uv_count;
   int prim;

   if (!mdd.model || !p)
      return FALSE;

   model_start = (uchar *)mdd.model;
   pgon_start = model_start + mdd.model->pgon_off;
   pgon_end = model_start + mdd.model->node_off;
   cursor = (uchar *)p;

   if (cursor < pgon_start || cursor > pgon_end - sizeof(mds_pgon))
      goto invalid;

   prim = p->type & MD_PGON_PRIM_MASK;
   if (p->num == 0 || p->num > 64 || prim > MD_PGON_PRIM_TMAP)
      goto invalid;

   bytes = sizeof(mds_pgon) + 2 * p->num * sizeof(ushort);
   if (prim == MD_PGON_PRIM_TMAP)
      bytes += p->num * sizeof(ushort);
   if (mdd.model->ver > 3)
      bytes += sizeof(mds_pgon_aux);
   if (bytes > (ulong)(pgon_end - cursor))
      goto invalid;

   norm_count = (mdd.model->pgon_off - mdd.model->norm_off) / sizeof(mxs_vector);
   light_count = (mdd.model->norm_off - mdd.model->light_off) / sizeof(mds_light);
   uv_count = (mdd.model->vhot_off - mdd.model->uv_off) / sizeof(mds_uv);
   if (p->norm >= norm_count)
      goto invalid;

   for (i = 0; i < p->num; ++i) {
      if (p->verts[i] >= mdd.model->verts || p->verts[p->num + i] >= light_count)
         goto invalid;
      if (prim == MD_PGON_PRIM_TMAP && p->verts[2 * p->num + i] >= uv_count)
         goto invalid;
   }

   return TRUE;

invalid:
   {
      static int reports_left = 16;
      if (reports_left-- > 0) {
         char name[9];
         memcpy(name, mdd.model->name, 8);
         name[8] = '\0';
         fprintf(stderr, "Skipping invalid model polygon: model=%s offset=%ld\n",
                 name, (long)(cursor - pgon_start));
      }
   }
   return FALSE;
}

#ifndef SHIP
   #define TEST_VERSION(fname,model)   \
   do { \
      if (model->ver < MD_COMPATIBLE_VER || model->ver > MD_CUR_VER) { \
         char safename[10]; \
         strncpy(safename,model->name,8); \
         safename[8]='\0'; \
         CriticalMsg3("%s: model %s is old version %d",fname,safename,model->ver); \
         return; \
      } \
   } while(0)
#else
   #define TEST_VERSION(fname,model) 
#endif

// This is more or less global and doesn't have to be saved each time
ulong *mdd_index_table;  // an array of offsets into the buffer

void update_stride(mds_model *m)
{
   static int max_points;
   static int last_stride;
   BOOL recompute_index = FALSE;

   if (m->verts > max_points) {
      max_points = m->verts;

      if (mdd_index_table)
         Free(mdd_index_table);
      mdd_index_table = Malloc(sizeof(ulong) * max_points);
      recompute_index = TRUE;
   }

   if (last_stride != r3d_glob.cur_stride) {
      last_stride = r3d_glob.cur_stride;
      recompute_index = TRUE;
   }

   if (recompute_index) {
      int i,n;
      ulong cur,step;
      n = max_points;
      cur = 0;
      step = last_stride;
      for (i=0; i < n; ++i, cur += step)
         mdd_index_table[i] = cur;
   }
}

// set all the globals based on the model
// Can be called from outside if you are sneaky
void md_set_globals(mds_model *m)
{
   mdd.model = m;
   mdd.subs = md_subobj_list(m);
   mdd.mats  = md_mat_list(m);
   mdd.uvs   = (mds_uv*)((uchar *)m+m->uv_off);
   mdd.points= md_point_list(m);
   mdd.lights= md_light_list(m);
   mdd.norms = md_norm_list(m);
   mdd.pgons = (uchar *)((uchar *)m+m->pgon_off);
   mdd.nodes = (uchar *)((uchar *)m+m->node_off);

   mdd.use_alpha = use_alpha && md_has_alpha(m);
   mdd.alpha_scale = alpha_scale;
   mdd.use_illum = use_illum && md_has_illum(m);

   update_stride(m);
}


// Set the 3d stack for this subobj
// Both rotating and sliding subobjs need to transform into the plane of the
// axle, then rotate or slide about it
void md_start_subobj(int i)
{
   // this is the root node, already set
   switch(mdd.subs[i].type) {

      case MD_SUB_NONE:
         // nothing to see here, not really a subobject
         return;

      // This is a subobj on an axle
      case MD_SUB_ROT:
      {
         mxs_vector zero;
         mx_mk_vec(&zero,0,0,0);

         // first start object matrix
         r3_start_object_trans(&mdd.subs[i].trans);

         // then rotate about x
         // cast the float to an mxs_ang
         // the size the same
       	r3_start_object_x(&zero,mdd_parms[mdd.subs[i].parm].ang);

         if (mdd_light_obj_cback)
            mdd_light_obj_cback(MD_OBJ_PUSH);

         break;
      }

      // This is a subobj on a slider
      case MD_SUB_SLIDE:
      {
         mxs_vector v;

         // first start object matrix
         r3_start_object_trans(&mdd.subs[i].trans);

         mx_mk_vec(&v,mdd_parms[mdd.subs[i].parm].slide,0,0);
         r3_start_object(&v);

         if (mdd_light_obj_cback)
            mdd_light_obj_cback(MD_OBJ_PUSH);

         break;
      }
   }
}

// End the transform stack for this object
void md_end_subobj(int i)
{
   switch(mdd.subs[i].type) {

      case MD_SUB_NONE:
      {
         // nothing to see here, not really a subobject
         return;
      }

      // This is a subobj on an axle or 
      // slider.  Need two end_objects
      case MD_SUB_ROT:
      case MD_SUB_SLIDE:
      {
         // end the block
         r3_end_object();
         r3_end_object();

         if (mdd_light_obj_cback)
            mdd_light_obj_cback(MD_OBJ_POP);

      }
   }

}

// function type that gets recurred through
typedef void (* mdf_subrecur)(int i);

// Recurses through the subobject list starting
// with zero to allow point transform and others.
// It automatically sets up the 3d to be in the
// right coord system
// The caller is responsible for being in a block
void traverse_subobjs(mdf_subrecur cback,int i)
{
   // end of the rope, return
   if (i==-1) return;

   md_start_subobj(i);

   // call callback function
   cback(i);

   // go to child
   traverse_subobjs(cback,mdd.subs[i].child);

   md_end_subobj(i);
      
   // go to next
   traverse_subobjs(cback,mdd.subs[i].next);
}

#define STACK_SIZE 4
static mds_con stack[STACK_SIZE];
static int stack_index=0;
static void push_context()
{
   stack[stack_index++] = mdd;

   AssertMsg(stack_index<=STACK_SIZE,"Stack depth exceeded, raise this limit\n");
}

static void pop_context()
{
   mdd = stack[--stack_index];

   AssertMsg(stack_index>=0,"Stack depth negative, bad bug here\n");
}

// Render a node back to front, like usual.  There also exists a slightly
// modified version that goes front to back.

#define n_raw(c) ((mds_node_raw *)(c))
#define n_split(c) ((mds_node_split *)(c))
#define n_call(c) ((mds_node_call *)(c))
#define n_vcall(c) ((mds_node_vcall *)(c))
#define n_sub(c) ((mds_node_subobj *)(c))

// Renders a bsp tree from back to front, given the initial node
void render_node_b2f(uchar *n)
{
   static int i;  // so we need very little stack space

   switch (*n) {
      case MD_NODE_SUBOBJ:
      {
         // start a new 3d frame of reference
         r3_end_block();
         md_start_subobj(n_sub(n)->index);
         r3_start_block();

         // render the immediately following node
         render_node_b2f(n+sizeof(mds_node_subobj));

         // end the frame of reference
         r3_end_block();
         md_end_subobj(n_sub(n)->index);
         r3_start_block();

         return;
      }
      case MD_NODE_VCALL:
      {
         mdf_vcall cur_vcall;
         // Pass in the whole thing, including bounding
         // sphere and index and type, which you already 
         // know
         cur_vcall = mdd_vcall_tab[n_vcall(n)->index];

         if (cur_vcall) {
            cur_vcall(n_vcall(n));
         }

         break;
      }
      case MD_NODE_CALL:
      {
         // render polygons before
         for (i=0;i<n_call(n)->pgons_before;++i)
            pgon_callback((mds_pgon *)(mdd.pgons + n_call(n)->polys[i]));

         render_node_b2f((uchar *)mdd.nodes + n_call(n)->node_call);

         // render polygons after
         for (i=0;i<n_call(n)->pgons_after;++i)
            pgon_callback((mds_pgon *)(mdd.pgons + n_call(n)->polys[i + n_call(n)->pgons_before]));

         break;
      }
      case MD_NODE_SPLIT:
      {
         // render polygons before
         for (i=0;i<n_split(n)->pgons_before;++i)
            pgon_callback((mds_pgon *)(mdd.pgons + n_split(n)->polys[i]));

         if ((mdd.buff_norms[n_split(n)->norm] + n_split(n)->d) >= 0.0) {
            render_node_b2f((uchar *)mdd.nodes + n_split(n)->node_behind);
            render_node_b2f((uchar *)mdd.nodes + n_split(n)->node_front);
         } else {
            render_node_b2f((uchar *)mdd.nodes + n_split(n)->node_front);
            render_node_b2f((uchar *)mdd.nodes + n_split(n)->node_behind);
         }

         // render polygons after
         for (i=0;i<n_split(n)->pgons_after;++i)
            pgon_callback((mds_pgon *)(mdd.pgons + n_split(n)->polys[i+n_split(n)->pgons_before]));

         break;
      }
      case MD_NODE_RAW:
      {
         // Just render all the pgons in it
         for (i=0;i<n_raw(n)->num;++i)
            pgon_callback((mds_pgon *)(mdd.pgons + n_raw(n)->polys[i]));
         break;
      }
   }
}


void render_node_f2b(uchar *n)
{
   static int i;  // so we need very little stack space

   switch (*n) {
      case MD_NODE_SUBOBJ:
      {
         // start a new 3d frame of reference
         r3_end_block();
         md_start_subobj(n_sub(n)->index);
         r3_start_block();

         // render the immediately following node
         render_node_f2b(n+sizeof(mds_node_subobj));

         // end the frame of reference
         r3_end_block();
         md_end_subobj(n_sub(n)->index);
         r3_start_block();

         return;
      }
      case MD_NODE_VCALL:
      {
         mdf_vcall cur_vcall;

         // Pass in the whole thing, including bounding
         // sphere and index and type, which you already 
         // know
         cur_vcall = mdd_vcall_tab[n_vcall(n)->index];

         if (cur_vcall) {
            cur_vcall(n_vcall(n));
         }

         break;
      }
      case MD_NODE_CALL:
      {
         // render polygons after
         for (i=n_call(n)->pgons_after-1;i>=0;--i)
            pgon_callback((mds_pgon *)(mdd.pgons + n_call(n)->polys[i + n_call(n)->pgons_before]));

         render_node_f2b((uchar *)mdd.nodes + n_call(n)->node_call);

         // render polygons before
         for (i=n_call(n)->pgons_before-1;i>=0;--i)
            pgon_callback((mds_pgon *)(mdd.pgons + n_call(n)->polys[i]));

         break;
      }
      case MD_NODE_SPLIT:
      {
         // render polygons after
         for (i=n_split(n)->pgons_after-1;i>=0;--i)
            pgon_callback((mds_pgon *)(mdd.pgons + n_split(n)->polys[i+n_split(n)->pgons_before]));

         if ((mdd.buff_norms[n_split(n)->norm] + n_split(n)->d) >= 0.0) {
            render_node_f2b((uchar *)mdd.nodes + n_split(n)->node_front);
            render_node_f2b((uchar *)mdd.nodes + n_split(n)->node_behind);
         } else {
            render_node_f2b((uchar *)mdd.nodes + n_split(n)->node_behind);
            render_node_f2b((uchar *)mdd.nodes + n_split(n)->node_front);
         }

         // render polygons before
         for (i=n_split(n)->pgons_before-1;i>=0;--i)
            pgon_callback((mds_pgon *)(mdd.pgons + n_split(n)->polys[i]));

         break;
      }
      case MD_NODE_RAW:
      {
         // Just render all the pgons in it
         for (i=n_raw(n)->num-1;i>=0;--i)
            pgon_callback((mds_pgon *)(mdd.pgons + n_raw(n)->polys[i]));
         break;
      }
   }
}


// Reentrant call from a vcall...
// supposed to be used like a subobject
// pushes and pops context
void md_render_vcall(mds_model *m)
{
   void *buff;

   push_context();

   TEST_VERSION("md_render_vcall",m);

   // allocate space for the buffer
   buff = (void *)Malloc(md_buffsize(m));

   md_set_buff(m,buff);
   md_set_globals(m);

   r3_end_block();
   
   // Recurse through the subobjs, in the order of parents, then 
   // children, to get the transforms right.  
   traverse_subobjs(md_transform_subobj,0);

   r3_start_block();
   
   // render first node of first object
   if (render_b2f) 
      render_node_b2f((uchar *)mdd.nodes);
   else 
      render_node_f2b((uchar *)mdd.nodes);
   
   r3_end_block();

   Free(buff);

   pop_context();

   r3_start_block();
}

void md_use_lgd3d()
{
   // The original installed lgd3d material callbacks here.  This build has
   // a single lgd3d model path, so md_render_pgon applies the same state
   // directly.
}

// Normal way to render a model.  Pass in pointer to the model and parms
// list
int g_ps2InMdRender;   // TEMP: lgd3d counts flushes during MD rendering
void md_render_model(mds_model *m,mds_parm parms[])
{
   void *buff;

   TEST_VERSION("md_render_model",m);

   // allocate space for the buffer
   buff = (void *)Malloc(md_buffsize(m));

   md_set_buff(m,buff);
   
   // Now transform points and normals and lights
   PS2_ZONE_BEGIN(z);
   md_transform_only(m,parms);
   PS2_ZONE_LAP(z, "md:transform");
   // Now render the bastard
   g_ps2InMdRender = 1;   // TEMP
   md_render_only(m,parms);
   g_ps2InMdRender = 0;
   PS2_ZONE_END(z, "md:render");
   
   Free(buff);
}

// Given a model, returns the needed size of the buffer for it
int md_buffsize(mds_model *m)
{
   int size;

   // need space for transformed points
   size = m->verts * r3d_glob.cur_stride;
   buff_light_off = size;

   // space for lighting values
   size += (mdd_rgb_lighting ? 3*sizeof(float) : sizeof(float))
                 * (m->norm_off - m->light_off)/(sizeof(mds_light));
   buff_norm_off = size;

   // space for normal dot prods
   size += sizeof(float) * (m->pgon_off - m->norm_off);
   return size;
}


// Use this buffer for the next model rendered
void md_set_buff(mds_model *m,void *buff)
{
   // set all the global pointers to point at it
   mdd.buff = buff;

   // set the offsets
   md_buffsize(m);

   // points are kept at the top of the buffer
   mdd.buff_points = (r3s_point *)buff;

   // next is light values
   mdd.buff_lights = (float *)((uchar *)buff + buff_light_off);

   // next is normal values
   mdd.buff_norms = (float *)((uchar *)buff + buff_norm_off);

   update_stride(m);
}





// this gets called back by the subobj traverser
void md_transform_subobj(int i)
{
   int j;
   int light_start;
   mds_subobj *s;
   mxs_vector *viewer;
   
   s = &mdd.subs[i];

   // start the block
   PS2_ZONE_BEGIN(zx);
   r3_start_block();
   
   // transform into the buffer
   r3_transform_block(s->point_num, md_buff_point(s->point_start), &mdd.points[s->point_start]);

   // end your block
   r3_end_block();

   if (mdd_subobj_cback)
      mdd_subobj_cback(s);
   
   // transform the light values if set
   // passing in number of lights, i list, light list, and object space
   // and camera space points
   PS2_ZONE_LAP(zx, "md:xformpts");
   if (mdd_light_cback) {
      // RGB lighting stores three floats per model light.  The model's
      // light_start remains an index into mds_light entries, so scale only
      // the destination buffer offset.  The original executable does this;
      // using the scalar offset here overlaps subobjects' RGB triplets and
      // turns later materials dark or into unrelated colours.
      light_start = mdd_rgb_lighting ? 3 * s->light_start : s->light_start;
      mdd_light_cback(s->light_num
         ,&mdd.buff_lights[light_start]
         ,&mdd.lights[s->light_start]
         ,&mdd.points[s->point_start]
         ,md_buff_point(s->point_start) );
   }

   // transform the viewer into object space
   // now we can do dot prods
   PS2_ZONE_LAP(zx, "md:vlight");
   viewer = r3_get_view_in_obj();
   
   // transform the normals, just need to do once
   for (j=s->norm_start;j<s->norm_start+s->norm_num;++j) 
   {
      mdd.buff_norms[j] = mx_dot_vec(viewer,&mdd.norms[j]);
   }
}



// Only transforms points, polygon normals, and lighting values
// into the buffer.  Does not render.
void md_transform_only(mds_model *m,mds_parm p[])
{
   TEST_VERSION("md_transform_only",m);

   // Per object lighting setup
   PS2_ZONE_BEGIN(zs);   // TEMP
   if (mdd_light_setup_cback)
      mdd_light_setup_cback(&m->bmin,&m->bmax);
   PS2_ZONE_END(zs, "md:lsetup");   // TEMP

   md_set_globals(m);
   mdd_parms=p;

   // notify the lighting system about
   // root subobj
   if (mdd_light_obj_cback)
      mdd_light_obj_cback(MD_OBJ_PUSH);


   // Recurse through the subobjs, in the order of parents, then 
   // children, to get the transforms right.  
   traverse_subobjs(md_transform_subobj,0);

   // notify the lighting system
   if (mdd_light_obj_cback)
      mdd_light_obj_cback(MD_OBJ_POP);

}


void md_render_pgon(mds_pgon *p)
{
   int i;
   int j;
   ulong flag=0;
   ulong type;
   float alpha=0;

   PS2_ZONE_COUNT("md:pgonsin", 1);   // TEMP
   if (!md_pgon_valid(p)) return;

   // Bail if it isn't facing you
   // use the cached normal dot prod
   if ((mdd.buff_norms[p->norm] + p->d) <= 0.0) return;
   PS2_ZONE_BEGIN(zp);
   PS2_ZONE_COUNT("md:pgonverts", p->num);   // TEMP
   
   // Set vlist to contain the list of verts
   for (i=0;i<p->num;++i) {
      vlist[i] = md_buff_point(p->verts[i]);
   }

   // Set the type, accounting for rendering mode,
   // ie, no lighting, or a particular prim type
   type = (p->type&mdd_type_and)|mdd_type_or;

#ifdef DARK_PLATFORM_PS2
   if (g_ps2MdDirect && g_r3Ps2Lgd3d && p->num <= MD_DIRECT_MAX &&
       (mdd_tmap_mode == R3_PL_TEXTURE || mdd_tmap_mode == R3_PL_TEXTURE_LINEAR)) {
      const ulong prim = type&MD_PGON_PRIM_MASK;
      int blended = 0;
      if (mdd.use_alpha) {   // translucent material: r3 path (sets blend)
         int num_verts = p->num * (prim==MD_PGON_PRIM_TMAP ? 3 : 2);
         mds_pgon_aux *a = (mds_pgon_aux *)(&p->verts[num_verts]);
         blended = a->mat < mdd.model->mats && md_amat(mdd.model,a->mat)->trans > 0;
      }
      if (!blended && (prim == MD_PGON_PRIM_TMAP || prim == MD_PGON_PRIM_SOLID)) {
         ulong codes = 0;
         for (i=0;i<p->num;++i)
            codes |= vlist[i]->ccodes;
         if (!codes) {
            float uv[2*MD_DIRECT_MAX], lit[3*MD_DIRECT_MAX];
            const float *lp = NULL;
            grs_bitmap *bm = NULL;
            if (type&MD_PGON_LIGHT_ON) {
               if (mdd_rgb_lighting) {
                  for (i=0,j=p->num;i<p->num;++i,++j) {
                     const float *l = &mdd.buff_lights[p->verts[j] * 3];
                     lit[3*i] = l[0]; lit[3*i+1] = l[1]; lit[3*i+2] = l[2];
                  }
               } else {
                  for (i=0,j=p->num;i<p->num;++i,++j)
                     lit[i] = mdd.buff_lights[p->verts[j]];
               }
               lp = lit;
            }
            if (prim == MD_PGON_PRIM_SOLID) {
               if ((type&MD_PGON_COLOR_MASK) == MD_PGON_COLOR_PAL)
                  r3_set_color(p->data);
               else if ((type&MD_PGON_COLOR_MASK) == MD_PGON_COLOR_VCOL)
                  r3_set_color(mdd_vcolor_tab[p->data]);
            } else {
               for (i=0,j=2*p->num;i<p->num;++j,++i) {
                  uv[2*i] = mdd.uvs[p->verts[j]].u;
                  uv[2*i+1] = mdd.uvs[p->verts[j]].v;
               }
               bm = mdd_vtext_tab[p->data];
            }
            PS2_ZONE_LAP(zp, "md:directprep");
            if (lgd3d_ps2_md_poly(p->num, vlist, bm, uv, lp,
                                  (type&MD_PGON_LIGHT_ON) && mdd_rgb_lighting)) {
               // lgd3d's texture may differ from r3's now: a later polygon
               // that takes the r3 path must run r3's setup again
               g_mdDirectUsed = 1;
               r3_ps2_force_setup();
               PS2_ZONE_END(zp, "md:direct");
               return;
            }
         }
      }
   }
#endif

   // lighting on
   if (type&MD_PGON_LIGHT_ON) {
      // Set lighting values
      if (!mdd_rgb_lighting) {
         flag |= R3_PL_GOURAUD;
         for (i=0,j=p->num;i<p->num;++i,++j) {
            vlist[i]->grp.i = mdd.buff_lights[p->verts[j]];
         }
      } else {
         flag |= R3_PL_RGB_GOURAUD;
         for (i=0,j=p->num;i<p->num;++i,++j) {
            int offset = p->verts[j] * 3;
            g2s_point *g2p = (g2s_point *) &vlist[i]->grp;
            g2p->i = mdd.buff_lights[offset];
            g2p->h = mdd.buff_lights[offset+1];
            g2p->d = mdd.buff_lights[offset+2];
         }
      }
   }

   // Version 4 polygons carry their material index after the variable vertex
   // data.  Apply the authored material translucency around this draw, as the
   // retail lgd3d callback does.
   if (mdd.use_alpha) {
      int num_verts = p->num *
         ((type&MD_PGON_PRIM_MASK)==MD_PGON_PRIM_TMAP ? 3 : 2);
      mds_pgon_aux *a = (mds_pgon_aux *)(&p->verts[num_verts]);
      if (a->mat < mdd.model->mats)
         alpha = md_amat(mdd.model,a->mat)->trans;
      if (alpha>0) {
         lgd3d_set_alpha(alpha * mdd.alpha_scale);
         lgd3d_set_blend(TRUE);
      }
   }

   switch (type&MD_PGON_COLOR_MASK) {
      case MD_PGON_COLOR_PAL:
      {
         // punt stupid encoding
         r3_set_color(p->data);
         break;
      }   
      case MD_PGON_COLOR_VCOL:
      {
         r3_set_color(mdd_vcolor_tab[p->data]);
         break;
      }
   }


   switch(type&MD_PGON_PRIM_MASK) {
      case MD_PGON_PRIM_SOLID:
      {
         r3_set_polygon_context(flag | R3_PL_POLYGON);
         r3_draw_poly(p->num,vlist);
         break;
      }
      case MD_PGON_PRIM_WIRE:
      {
         j = p->num-1;
         for (i=0;i<p->num;++i) {
            r3_draw_line(vlist[j],vlist[i]);
            j = i;
         }
         break;
      }
      case MD_PGON_PRIM_TMAP: 
      {   
         for (i=0,j=2*p->num;i<p->num;++j,++i) {
            vlist[i]->grp.u = mdd.uvs[p->verts[j]].u;
            vlist[i]->grp.v = mdd.uvs[p->verts[j]].v;
         }
         // Set the requested texture map and context
         {  // TEMP: how often a model switches texture between polygons
            static r3s_texture last_tex;
            if (mdd_vtext_tab[p->data] != last_tex) {
               PS2_ZONE_COUNT("md:texswitch", 1);
               last_tex = mdd_vtext_tab[p->data];
            }
         }
         r3_set_texture(mdd_vtext_tab[p->data]);
         r3_set_polygon_context(flag | R3_PL_POLYGON | mdd_tmap_mode);
         PS2_ZONE_LAP(zp, "md:pgonprep");
         r3_draw_poly(p->num,vlist);
         PS2_ZONE_LAP(zp, "md:drawpoly");
         break;
      }
   }

   if (alpha>0) {
      lgd3d_set_alpha(1.0);
      lgd3d_set_blend(FALSE);
   }
   PS2_ZONE_END(zp, "md:pgonrest");
}

void md_render_pgon_render_callback(mds_pgon *p)
{
   int i,j;
   grs_bitmap *bm;
   ulong color;
   ulong type;
   float alpha=0;

   if (!md_pgon_valid(p)) return;

   // Bail if it isn't facing you
   // use the cached normal dot prod
   if ((mdd.buff_norms[p->norm] + p->d) <= 0.0) return;
   
   // Set vlist to contain the list of verts
   for (i=0;i<p->num;++i) {
      vlist[i] = md_buff_point(p->verts[i]);
   }

   // Set the type, accounting for rendering mode,
   // ie, no lighting, or a particular prim type
   type = (p->type&mdd_type_and)|mdd_type_or;

   // lighting on
   if (type&MD_PGON_LIGHT_ON) {
      // Set lighting values
      if (!mdd_rgb_lighting) {
         for (i=0,j=p->num;i<p->num;++i,++j) {
            vlist[i]->grp.i = mdd.buff_lights[p->verts[j]];
         }
      } else {
         for (i=0,j=p->num;i<p->num;++i,++j) {
            int offset = p->verts[j] * 3;
            g2s_point *g2p = (g2s_point *) &vlist[i]->grp;
            g2p->i = mdd.buff_lights[offset];
            g2p->h = mdd.buff_lights[offset+1];
            g2p->d = mdd.buff_lights[offset+2];
         }
      }
   }

   if ((type & MD_PGON_COLOR_MASK) == MD_PGON_COLOR_VCOL)
      color = mdd_vcolor_tab[p->data];
   else
      color = p->data;

   if ((type & MD_PGON_PRIM_MASK) == MD_PGON_PRIM_TMAP) {
      for (i=0,j=2*p->num;i<p->num;++j,++i) {
         vlist[i]->grp.u = mdd.uvs[p->verts[j]].u;
         vlist[i]->grp.v = mdd.uvs[p->verts[j]].v;
      }
      bm = mdd_vtext_tab[p->data];
   } else
      bm = 0;

   if (mdd.use_alpha) {
      int num_verts = p->num *
         ((type&MD_PGON_PRIM_MASK)==MD_PGON_PRIM_TMAP ? 3 : 2);
      mds_pgon_aux *a = (mds_pgon_aux *)(&p->verts[num_verts]);
      if (a->mat < mdd.model->mats)
         alpha = md_amat(mdd.model,a->mat)->trans;
      if (alpha>0) {
         lgd3d_set_alpha(alpha * mdd.alpha_scale);
         lgd3d_set_blend(TRUE);
      }
   }

   render_pgon_callback(p, vlist, bm, color, type);

   if (alpha>0) {
      lgd3d_set_alpha(1.0);
      lgd3d_set_blend(FALSE);
   }
}


// Force all solid or wire, and turn off colorization
void md_set_render_prim(ubyte rmode)
{
   switch (rmode) {
      case MD_RMODE_NORMAL:
         mdd_type_and |= MD_PGON_PRIM_MASK;
         mdd_type_or &= ~MD_PGON_PRIM_MASK;
         mdd_type_and |= MD_PGON_COLOR_MASK;
         mdd_type_or &= ~MD_PGON_COLOR_MASK;
         break;
      case MD_RMODE_SOLID:
         mdd_type_and &= ~MD_PGON_PRIM_MASK;
         mdd_type_or  |= MD_PGON_PRIM_SOLID;
         mdd_type_and &= ~MD_PGON_COLOR_MASK;
         mdd_type_or &= ~MD_PGON_COLOR_MASK;
         break;
      case MD_RMODE_WIRE:         
         mdd_type_and &= ~MD_PGON_PRIM_MASK;
         mdd_type_or  |= MD_PGON_PRIM_WIRE;      
         mdd_type_and &= ~MD_PGON_COLOR_MASK;
         mdd_type_or &= ~MD_PGON_COLOR_MASK;
         break;
   }
}

// For disabling lighting.  Can't create
// it if not already there.
void md_set_render_light(bool l)
{
   if (l) {
      mdd_type_and |= MD_PGON_LIGHT_ON;
   } else {
      mdd_type_and &= ~MD_PGON_LIGHT_ON;
   }   
}





void md_set_alpha(bool l)
{
   use_alpha = l;
}

void md_set_alpha_scale(float s)
{
   alpha_scale = s;
}

void md_set_illum(bool l)
{
   use_illum = l;
}

// Only render the model, assumes it has been transformed, and in fact,
// only works then.
#ifdef DARK_PLATFORM_PS2
// ---- Whole models at once (`!mdlist`, default 1)
// The engine walks a model's BSP tree per frame and hands each polygon to
// r3/lgd3d with its own texture, state and batch checks (~6 us each).
// With the z buffer on and nothing blended the order does not matter, so
// each model's polygons are baked once into corner lists grouped by
// texture, and a frame draws them group by group straight into VU1
// batches: back-face test from the normal dot products, colours once per
// light.  Models with other primitives, vcalls or blended materials, and
// frames where a point is behind the camera or far off screen, take the
// old path.
int g_ps2MdList = 1;
extern int lgd3d_ps2_md_list_colors(int nl, const float *lit, int rgb, uint32 *qw);
extern int lgd3d_ps2_md_list_tex(grs_bitmap *bm);
extern int lgd3d_ps2_md_list_solid(int nl, const float *lit, int rgb, uint32 *qw);
extern void Ps2GsMdListPoly(int n, const uint32 *c, const uchar *pts, const ulong *ofs,
                            const uint32 *colQw);

#define MDB_SLOTS 48
#define MDB_MAXP  1024
typedef struct {
   mds_model *m;
   ushort verts, pgons;
   ulong pgon_off, node_off;
   int ok, hasTrans;
   uint32 *words;     // groups: data, polys, words; polys: n|norm<<16, d, pgon, corners
   int nwords;
   uint32 use;
} sMdBake;
static sMdBake g_mdb[MDB_SLOTS];
static uint32 g_mdbClock;
static uint32 g_mdColQw[4 * 513] __attribute__((aligned(16)));
static uint32 g_mdSolidQw[4 * 513] __attribute__((aligned(16)));
// group key: texture index, or MDB_SOLID | colour mode | colour
#define MDB_SOLID 0x80000000u

typedef struct { uint32 key; ushort idx; ushort off; } sMdbPoly;
static sMdbPoly g_mdbList[MDB_MAXP];
static int g_mdbN, g_mdbBad;

static void mdb_walk(uchar *n, int depth)
{
   int i, cnt = 0;
   ushort *polys = NULL;
   if (g_mdbBad) return;
   if (depth > 64 || n < mdd.nodes ||
       n >= (uchar *)mdd.model + mdd.model->mod_size) { g_mdbBad = 1; return; }
   switch (*n) {
      case MD_NODE_SUBOBJ:
         mdb_walk(n + sizeof(mds_node_subobj), depth + 1);
         return;
      case MD_NODE_VCALL:
         g_mdbBad = 100;
         return;
      case MD_NODE_CALL:
         cnt = n_call(n)->pgons_before + n_call(n)->pgons_after;
         polys = n_call(n)->polys;
         mdb_walk((uchar *)mdd.nodes + n_call(n)->node_call, depth + 1);
         break;
      case MD_NODE_SPLIT:
         cnt = n_split(n)->pgons_before + n_split(n)->pgons_after;
         polys = n_split(n)->polys;
         mdb_walk((uchar *)mdd.nodes + n_split(n)->node_behind, depth + 1);
         mdb_walk((uchar *)mdd.nodes + n_split(n)->node_front, depth + 1);
         break;
      case MD_NODE_RAW:
         cnt = n_raw(n)->num;
         polys = n_raw(n)->polys;
         break;
      default:
         g_mdbBad = 1;
         return;
   }
   for (i = 0; i < cnt && !g_mdbBad; ++i) {
      ushort off = polys[i];
      mds_pgon *p = (mds_pgon *)(mdd.pgons + off);
      if (!md_pgon_valid(p)) continue;   // never drawn
      const int prim = p->type & MD_PGON_PRIM_MASK, cm = p->type & MD_PGON_COLOR_MASK;
      if (!(prim == MD_PGON_PRIM_TMAP ||
            (prim == MD_PGON_PRIM_SOLID && (cm == MD_PGON_COLOR_PAL || cm == MD_PGON_COLOR_VCOL))) ||
          p->num > 16 || g_mdbN == MDB_MAXP) { g_mdbBad = 2 + prim * 10; return; }
      g_mdbList[g_mdbN].key = prim == MD_PGON_PRIM_TMAP ? p->data :
                              MDB_SOLID | ((uint32)cm << 16) | p->data;
      g_mdbList[g_mdbN].idx = (ushort)g_mdbN;
      g_mdbList[g_mdbN].off = off;
      ++g_mdbN;
   }
}

static int mdb_compare(const void *a, const void *b)
{
   const sMdbPoly *x = (const sMdbPoly *)a, *y = (const sMdbPoly *)b;
   if (x->key != y->key) return x->key < y->key ? -1 : 1;
   return x->idx - y->idx;
}

static void mdb_bake(sMdBake *b, mds_model *m)
{
   const int nl = (m->norm_off - m->light_off) / sizeof(mds_light);
   int i, j, words, g;
   uint32 *w;
   b->ok = 0; b->hasTrans = 0; b->words = NULL;
   g_mdbN = g_mdbBad = 0;
   mdb_walk((uchar *)mdd.nodes, 0);
   if (g_mdbBad || !g_mdbN || nl >= 512) {   // TEMP print
      printf("[mdb] %.8s not baked: bad %d polys %d lights %d\n", m->name, g_mdbBad, g_mdbN, nl);
      return;
   }
   qsort(g_mdbList, g_mdbN, sizeof(g_mdbList[0]), mdb_compare);
   words = 1;
   for (i = 0; i < g_mdbN; ++i) {
      mds_pgon *p = (mds_pgon *)(mdd.pgons + g_mdbList[i].off);
      words += 3 + 3 * p->num + 3;   // + a group header at most per polygon
   }
   w = b->words = (uint32 *)Malloc(words * sizeof(uint32));
   if (!w) return;
   w[0] = 0;
   g = -1;
   j = 1;
   for (i = 0; i < g_mdbN; ++i) {
      mds_pgon *p = (mds_pgon *)(mdd.pgons + g_mdbList[i].off);
      int k, n = p->num;
      float d = p->d;
      if (g < 0 || w[g] != g_mdbList[i].key) {
         g = j; j += 3;
         w[g] = g_mdbList[i].key; w[g + 1] = 0; w[g + 2] = 0;
         ++w[0];
      }
      if (md_has_alpha(m)) {
         mds_pgon_aux *a = (mds_pgon_aux *)(&p->verts[n *
            ((p->type & MD_PGON_PRIM_MASK) == MD_PGON_PRIM_TMAP ? 3 : 2)]);
         if (a->mat < m->mats && md_amat(m, a->mat)->trans > 0) b->hasTrans = 1;
      }
      w[j] = (uint32)n | ((uint32)p->norm << 16);
      memcpy(&w[j + 1], &d, 4);
      w[j + 2] = g_mdbList[i].off;
      j += 3;
      for (k = 0; k < n; ++k, j += 3) {
         uint32 li = (p->type & MD_PGON_LIGHT_ON) ? p->verts[n + k] : (uint32)nl;
         if (li > (uint32)nl) li = nl;
         w[j] = p->verts[k] | (li << 16);
         if ((p->type & MD_PGON_PRIM_MASK) == MD_PGON_PRIM_TMAP) {
            memcpy(&w[j + 1], &mdd.uvs[p->verts[2 * n + k]].u, 4);
            memcpy(&w[j + 2], &mdd.uvs[p->verts[2 * n + k]].v, 4);
         } else
            w[j + 1] = w[j + 2] = 0;
      }
      ++w[g + 1];
      w[g + 2] += 3 + 3 * n;
   }
   b->nwords = j;
   b->ok = 1;
}

static sMdBake *mdb_get(mds_model *m)
{
   sMdBake *b, *old = &g_mdb[0];
   int i;
   ++g_mdbClock;
   for (i = 0; i < MDB_SLOTS; ++i) {
      b = &g_mdb[i];
      if (b->m == m && b->verts == m->verts && b->pgons == m->pgons &&
          b->pgon_off == m->pgon_off && b->node_off == m->node_off) {
         b->use = g_mdbClock;
         return b;
      }
      if (b->use < old->use) old = b;
   }
   b = old;
   if (b->words) Free(b->words);
   b->m = m; b->verts = m->verts; b->pgons = m->pgons;
   b->pgon_off = m->pgon_off; b->node_off = m->node_off;
   b->use = g_mdbClock;
   PS2_ZONE_COUNT("md:bake", 1);   // TEMP
   mdb_bake(b, m);
   return b;
}

static int md_ps2_list_draw(mds_model *m)
{
   sMdBake *b;
   const uint32 *w;
   int i, g, groups, nl;
   float gx, gy;
   if (!g_ps2MdList || !g_r3Ps2Lgd3d || pgon_callback != md_render_pgon || render_pgon_callback ||
       mdd_type_and != 0xff || mdd_type_or ||
       (mdd_tmap_mode != R3_PL_TEXTURE && mdd_tmap_mode != R3_PL_TEXTURE_LINEAR) ||
       r3_get_space() != R3_PROJECT_SPACE) {
      PS2_ZONE_COUNT("ml:rstate", 1);   // TEMP
      return 0;
   }
   PS2_ZONE_BEGIN(zl);   // TEMP
   b = mdb_get(m);
   PS2_ZONE_LAP(zl, "ml:get");
   if (!b->ok || (b->hasTrans && mdd.use_alpha)) {
      PS2_ZONE_COUNT(!b->ok ? "ml:rbake" : "ml:rtrans", 1);   // TEMP
      return 0;
   }
   // every point in front and within the GS guard band (4 half-screens)
   gx = 4.0f * r3d_glob.x_clip; gy = 4.0f * r3d_glob.y_clip;
   for (i = 0; i < m->verts; ++i) {
      const r3s_point *pt = md_buff_point(i);
      if (pt->ccodes) {
         const float z = pt->p.z;
         if ((pt->ccodes & 16) ||   // R3C_BEHIND
             pt->p.x > gx * z || pt->p.x < -gx * z || pt->p.y > gy * z || pt->p.y < -gy * z) {
            PS2_ZONE_COUNT("ml:rclip", 1);   // TEMP
            return 0;
         }
      }
   }
   PS2_ZONE_LAP(zl, "ml:points");
   nl = (m->norm_off - m->light_off) / sizeof(mds_light);
   if (!lgd3d_ps2_md_list_colors(nl, mdd.buff_lights, mdd_rgb_lighting, g_mdColQw)) {
      PS2_ZONE_COUNT("ml:rcolor", 1);   // TEMP
      return 0;
   }
   PS2_ZONE_LAP(zl, "ml:colors");
   w = b->words;
   groups = (int)w[0];
   w += 1;
   for (g = 0; g < groups; ++g) {
      const int polys = (int)w[1], len = (int)w[2];
      const uint32 key = w[0];
      const uint32 *col = g_mdColQw, *q = w + 3;
      int ok;
      if (key & MDB_SOLID) {
         const int data = key & 0xffff;
         r3_set_color((key >> 16 & MD_PGON_COLOR_MASK) == MD_PGON_COLOR_PAL ? data :
                      mdd_vcolor_tab[data]);
         ok = lgd3d_ps2_md_list_solid(nl, mdd.buff_lights, mdd_rgb_lighting, g_mdSolidQw);
         col = g_mdSolidQw;
      } else
         ok = lgd3d_ps2_md_list_tex(mdd_vtext_tab[key]);
      PS2_ZONE_LAP(zl, "ml:group");
      for (i = 0; i < polys; ++i) {
         const int n = (int)(q[0] & 0xffff);
         // d from the model itself: a scaled copy (rendobj.cpp render_md)
         // may sit at the address of an earlier frame's copy
         const float d = ((mds_pgon *)(mdd.pgons + q[2]))->d;
         if (mdd.buff_norms[q[0] >> 16] + d > 0.0f) {
            if (ok)
               Ps2GsMdListPoly(n, q + 3, (const uchar *)mdd.buff_points, mdd_index_table, col);
            else
               md_render_pgon((mds_pgon *)(mdd.pgons + q[2]));
         }
         q += 3 + 3 * n;
      }
      w += 3 + len;
      PS2_ZONE_LAP(zl, "ml:polys");
   }
   g_mdDirectUsed = 1;
   return 1;
}
#endif

void md_render_only(mds_model *m,mds_parm pm[])
{

   TEST_VERSION("md_render_only",m);

   md_set_globals(m);
   mdd_parms = pm;

   // notify the lighting system
   if (mdd_light_obj_cback)
      mdd_light_obj_cback(MD_OBJ_PUSH);

   r3_start_block();
#ifdef DARK_PLATFORM_PS2
   lgd3d_ps2_md_begin();
   lgd3d_ps2_md_proj(r3_get_space() == R3_PROJECT_SPACE, r3d_x_off, r3d_y_off);
   g_mdDirectUsed = 0;
   if (!md_ps2_list_draw(m))
#endif
   // render first node of first object
   if (render_b2f) 
      render_node_b2f((uchar *)mdd.nodes);
   else 
      render_node_f2b((uchar *)mdd.nodes);

   r3_end_block();
#ifdef DARK_PLATFORM_PS2
   if (g_mdDirectUsed)
      r3_ps2_force_setup();
#endif

   // Reset the polygon callback, so
   // we don't use it again
   pgon_callback = md_render_pgon;
   render_pgon_callback = NULL;

   // notify the lighting system
   if (mdd_light_obj_cback)
      mdd_light_obj_cback(MD_OBJ_POP);

   // reset the tmap mode
   mdd_tmap_mode = R3_PL_TEXTURE;
}


void md_eval_vhot_subobj(int i)
{
   mds_vhot *v;
   int j;
   int e = mdd.subs[i].vhot_start+mdd.subs[i].vhot_num;

   // don't need to be in a block for this
   // since non rendering op
   for (j=mdd.subs[i].vhot_start;j<e;++j) {
      v = mdd.vhots+j;         
      r3_transform_o2w(&mdd_vhot_tab[v->id],&v->v);
   }
}


// Just evaluate the vhots, stuffing them into their positions.
void md_eval_vhots(mds_model *m,mds_parm p[])
{
   // set the parms global for md_start_subobj
   mdd_parms = p;
   // find the vhots
   mdd.vhots = md_vhot_list(m);
   mdd.subs = md_subobj_list(m);

   traverse_subobjs(md_eval_vhot_subobj,0);
}


// Set the polygon callback function.  Gets reset at the end of the
// next rendering.
mdf_pgon_cback md_set_pgon_callback(mdf_pgon_cback func)
{
   mdf_pgon_cback last;

   last = pgon_callback;
   pgon_callback = func;

   return last;
}

mdf_pgon_cback md_set_render_pgon_callback(mdf_render_pgon_cback func)
{
   mdf_pgon_cback last;

   last = md_set_pgon_callback(md_render_pgon_render_callback);
   render_pgon_callback = func;
   return last;
}

// By default is set true, you can set it false here, and change the render order for doing craziness like span 
// clipping, and potentially Z buffer.
void md_render_back_to_front(bool f)
{
   render_b2f = f;
}

// per subobject callback.  Use it for whatever you want; my personal reason is for hazing...
mdf_subobj_cback md_set_subobj_callback(mdf_subobj_cback c)
{
   mdf_subobj_cback old = mdd_subobj_cback;

   mdd_subobj_cback = c;

   return old;
}

// Set the per object setup callback, returns the
// last one
mdf_light_setup_cback md_set_light_setup_callback(mdf_light_setup_cback c)
{
   mdf_light_setup_cback last;

   last = mdd_light_setup_cback;
   mdd_light_setup_cback = c;
   return last;
}


mdf_light_cback md_set_light_callback(mdf_light_cback l)
{
   mdf_light_cback old = mdd_light_cback;

   mdd_light_cback = l;

   return old;
}


mdf_light_obj_cback md_set_light_obj_callback(mdf_light_obj_cback l)
{
   mdf_light_obj_cback old = mdd_light_obj_cback;

   mdd_light_obj_cback = l;

   return old;
}


void md_norm2light(ulong *l,mxs_vector *n)
{
   uint x,y,z;
   int sx,sy,sz;

   // A direct negative-float-to-unsigned conversion is undefined when the
   // value is outside the unsigned range.  MSVC/x86 happened to preserve the
   // two's-complement bits expected by this packed normal format, while
   // Clang/ARM64 commonly produced zero.  Scaled models consequently lost
   // every negative lighting-normal component and rendered at ambient only.
   // Convert through the signed domain first, then deliberately retain the
   // packed low bits.
#ifdef DARK_PLATFORM_PS2
   // Both point into packed model data (md_scale_model, md_shear_model):
   // copy through memcpy so the EE doesn't trap on misaligned words.
   mxs_vector nv;
   memcpy(&nv, n, sizeof(nv));
   n = &nv;
#endif
   sx = (int)(16384.0f*n->x);
   sy = (int)(16384.0f*n->y);
   sz = (int)(16384.0f*n->z);
   x = (((uint)sx & 0xFFC0) << 16);
   y = (((uint)sy & 0xFFC0) << 6);
   z = (((uint)sz & 0xFFC0) >> 4);

#ifdef DARK_PLATFORM_PS2
   {
      const ulong packed = x | y | z;
      memcpy(l, &packed, sizeof(packed));
   }
#else
   *l = x | y | z;
#endif
}



// You should set to R3_PL_TEXTURE or R3_PL_LINEAR
void md_set_tmap_linear(bool l)
{
   mdd_tmap_mode = l?R3_PL_TEXTURE_LINEAR:R3_PL_TEXTURE;
}

