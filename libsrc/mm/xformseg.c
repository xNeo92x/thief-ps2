// $Header: x:/prj/tech/libsrc/mm/RCS/xformseg.c 1.7 1998/06/30 18:59:27 buzzard Exp $
// this module contains the various segment transforming routines

#include <lg.h>
#include <xformseg.h>
#include <r3d.h>
#include <mm.h>
#include <mm_.h>
#include <g2.h>
#include <ps2zone.h>
#include <math.h>


static void set_uvs(int num, int pt_start, mms_uvn *uvns)
{
   r3s_point *p_ptr;
   mms_uvn *uvn_ptr=uvns;
   int i;
   PS2_ZONE_BEGIN(zu);

   num+=pt_start;
   for(i = pt_start; i < num; i++, uvn_ptr++)
   {
      p_ptr=mmd_buff_point(i);
      p_ptr->grp.u=uvn_ptr->u;
      p_ptr->grp.v=uvn_ptr->v;      
   }
   PS2_ZONE_END(zu, "mm:uvs");
}

#ifdef DARK_PLATFORM_PS2
// A segment chunk has ~10 vertices; a Malloc/Free pair per chunk cost more
// than the lighting itself (~15 ms/s with a guard in view).  !mlbuf 0: old.
int g_ps2MmLightBuf = 1;
#define MM_LBUF 768
static float mm_lbuf[MM_LBUF];
#endif

void handle_light_cback(int num,r3s_point *pts,mms_uvn *uvns,mxs_vector *loc)
{
   int j;
   float *output;
#ifdef DARK_PLATFORM_PS2
   const int heap = !(g_ps2MmLightBuf && 3 * num <= MM_LBUF);
#define MM_LALLOC(sz) (heap ? Malloc(sz) : mm_lbuf)
#else
#define MM_LALLOC(sz) Malloc(sz)
#endif
   PS2_ZONE_BEGIN(zl);
#ifdef DARK_PLATFORM_PS2
   PS2_ZONE_COUNT("mm:litverts", num);   // TEMP
#endif
   if (mmd_rgb_lighting) {
      output = MM_LALLOC(3 * num * sizeof(*output));
      PS2_ZONE_LAP(zl, "mm:lmalloc");   // TEMP
      mmd_light_cback(num, output, uvns, loc);
      PS2_ZONE_LAP(zl, "mm:lcback");   // TEMP
      for (j=0; j < num; ++j) {
         g2s_point *g2p = (g2s_point *) &pts->grp;
         g2p->i = output[j*3+0];
         g2p->h = output[j*3+1];
         g2p->d = output[j*3+2];
         pts = (r3s_point *) ((char *) pts + r3d_glob.cur_stride);
      }
   } else {
      output = MM_LALLOC(num * sizeof(*output));
      mmd_light_cback(num, output, uvns, loc);
      for (j=0; j < num; ++j) {
         pts->grp.i = output[j];
         pts = (r3s_point *) ((char *) pts + r3d_glob.cur_stride);
      }
   }
#ifdef DARK_PLATFORM_PS2
   if (heap)
#endif
   Free(output);
   PS2_ZONE_END(zl, "mm:light");
}

#define BIG_FLOAT 10000.0

// The rotated points of a weighted chunk go to a sink per batch: r3's
// buffer (mm_transform_weighted_data_chunk) or, on PS2, the compact buffers
// of mm_ps2_render.  Returns the sinks' results or'ed.
typedef int (*mm_wsink)(int nb, int first, mxs_vector *vbuf, void *ctx);

static int mm_wsink_r3(int nb, int first, mxs_vector *vbuf, void *ctx)
{
   r3_transform_block(nb, mmd_buff_point(first), vbuf);
   return 0;
}

static int mm_weighted_verts(mms_data_chunk *d, quat *qchild, mm_wsink sink, void *ctx)
{
   int i, k, b, nb, res = 0;
   quat q,qid,qs;
   float cos_omega, omega = 0.0f, sin_omega = 1.0f;
   BOOL fast;
   // Vertices of a chunk share few distinct weights: keep the rotation of
   // the last ones.  The same weight gives the same matrix.
#define MM_WCACHE 4
   float cw[MM_WCACHE];
   mxs_matrix cm[MM_WCACHE];
   int nc = 0, next = 0;
#define MM_WBATCH 64
   mxs_vector vbuf[MM_WBATCH];

   quat_identity(&qid);

   // quat_slerp(&q, &qid, qchild, t) for every vertex: the arc (qs, omega)
   // does not depend on t, so compute it once; per vertex only the two
   // sines remain.  Same expressions as quat_slerp, same results.
   {
      quat sum, dif;
      float s1, s2;
      sum.w = qid.w + qchild->w; sum.x = qid.x + qchild->x;
      sum.y = qid.y + qchild->y; sum.z = qid.z + qchild->z;
      dif.w = qid.w - qchild->w; dif.x = qid.x - qchild->x;
      dif.y = qid.y - qchild->y; dif.z = qid.z - qchild->z;
      s1 = dif.w * dif.w + dif.x * dif.x + dif.y * dif.y + dif.z * dif.z;
      s2 = sum.w * sum.w + sum.x * sum.x + sum.y * sum.y + sum.z * sum.z;
      if (s1 > s2) {
         qs.w = -qchild->w; qs.x = -qchild->x; qs.y = -qchild->y; qs.z = -qchild->z;
      } else
         qs = *qchild;
      cos_omega = qid.w * qs.w + qid.x * qs.x + qid.y * qs.y + qid.z * qs.z;
      fast = ((1.0 + cos_omega) > 0.00001) && ((1.0 - cos_omega) > 0.00001);
      if (fast) {
         omega = acosf(cos_omega);
         sin_omega = sinf(omega);
      }
   }

   PS2_ZONE_BEGIN(zw);
   // calculate the orientations based on vertex weight.
   for (b = 0; b < d->verts; b += MM_WBATCH)
   {
      nb = d->verts - b;
      if (nb > MM_WBATCH) nb = MM_WBATCH;
      for (i = 0; i < nb; i++)
      {
         // The weights sit in the packed model data and may be unaligned
         // (a plain lwc1 trapped ~3300 times a second with a guard in view).
         const float t = ((const struct { float f; } __attribute__((packed)) *)
                          &mmd_weights[d->weight_start+b+i])->f;
         for (k = 0; k < nc; ++k)
            if (cw[k] == t) break;
         if (k == nc) {
            if (fast) {
               const float s1 = sinf((1.0f - t) * omega) / sin_omega;
               const float s2 = sinf(t * omega) / sin_omega;
               q.w = s1 * qid.w + s2 * qs.w;
               q.x = s1 * qid.x + s2 * qs.x;
               q.y = s1 * qid.y + s2 * qs.y;
               q.z = s1 * qid.z + s2 * qs.z;
            } else
               quat_slerp(&q,&qid,qchild,t);
            k = next;
            quat_to_matrix(&cm[k],&q);
            cw[k] = t;
            if (nc < MM_WCACHE) ++nc;
            next = (next + 1) % MM_WCACHE;
         }
         mx_mat_mul_vec(&vbuf[i], &cm[k], &mmd_vert_vecs[b+i+d->vert_start]);
      }
      res |= sink(nb, b + d->vert_start, vbuf, ctx);
   }
   PS2_ZONE_END(zw, "mm:wverts");
   return res;
}

// XXX normals are not computed here, since they may depend on vertices from
// other segments.
static void mm_transform_weighted_data_chunk(mms_data_chunk *d,
                                             mxs_vector *viewer, quat *qchild)
{
   mm_weighted_verts(d, qchild, mm_wsink_r3, NULL);
   // use parent joint's orientation.  Can get fancy later if necessary
   if(mmd_light_cback)
   {
      handle_light_cback(d->verts, mmd_buff_point(d->vert_start),
                      mmd_vert_uvns + d->vert_start, 
                      mmd_vert_vecs + d->vert_start);
   }
   // set (u,v)'s
   set_uvs(d->verts,d->vert_start,&mmd_vert_uvns[d->vert_start]);
}


static void mm_transform_data_chunk(mms_data_chunk *d,mxs_vector *viewer)
{
   int j;

   if(!d->verts)
      return;

   PS2_ZONE_BEGIN(zr);
   r3_transform_block(d->verts, mmd_buff_point(d->vert_start),
                      &mmd_vert_vecs[d->vert_start]);
   PS2_ZONE_END(zr, "mm:rverts");

   PS2_ZONE_BEGIN(zn);
   // transform the normals, just need to do once
   for (j=d->pgon_start;j<d->pgon_start+d->pgons;j++) 
   {
      mmd_buff_norms[j] = mx_dot_vec(viewer,&mmd_norms[j]);
   }
   PS2_ZONE_END(zn, "mm:rnorms");
   if(mmd_light_cback) 
   {
      handle_light_cback(d->verts, mmd_buff_point(d->vert_start),
                      mmd_vert_uvns+d->vert_start, mmd_vert_vecs+d->vert_start);
      
   }
   // set (u,v)'s
   set_uvs(d->verts,d->vert_start,&mmd_vert_uvns[d->vert_start]);
}

void mm_transform_stretchy_normals(mms_segment *s)
{
   int i, j;
   mms_mapping *map;
   mms_pgon *p;
   mms_data_chunk *d;

   // XXX THIS IS A HACK!  normal is only used to determine visibility, and
   // we don't have normal sharing, so just make buff value be really
   // negative if screen coords of triangle aren't oriented correctly.
   // TO DO: change mmd_buff_norms to be true/false buffer of whether poly
   // is facing.
   map=&mmd_mappings[s->map_start];
   for(i=0;i<s->smatsegs;i++,map++)
   {
      d = &mmd_smatsegs[*map].data;
      p = &mmd_pgons[d->pgon_start];

      for (j=d->pgon_start; j<d->pgon_start+d->pgons; p++,j++) 
      {
         grs_point *a = &mmd_buff_point(p->v[0])->grp;
         grs_point *b = &mmd_buff_point(p->v[1])->grp;
         grs_point *c = &mmd_buff_point(p->v[2])->grp;

         // If the triangle has some vertices in front of the camera,
         // and others not, we say it's visible and let the low-level
         // rendering routines backface cull.
         mmd_buff_norms[j] = -BIG_FLOAT;

         // We have to right-shift some numbers to fit our products into
         // 16-16 fixed ints.
         if (a->w >= 0.0 || b->w >= 0.0 || c->w >= 0.0) // punt if all behind
            if (a->w < 0.0 || a->w > 1.0
             || b->w < 0.0 || b->w > 1.0
             || c->w < 0.0 || c->w > 1.0
             || (fix_mul((b->sx - a->sx) >> 8, (c->sy - a->sy) >> 8)
               - fix_mul((b->sy - a->sy) >> 8, (c->sx - a->sx) >> 8) <= 0))
               mmd_buff_norms[j] = BIG_FLOAT;
      }
   }
}


#ifdef DARK_PLATFORM_PS2
// mm_ps2_render (render.c): a weighted chunk's points with the arithmetic
// above into the compact buffers (x, y, z, w per point; sx, sy); nonzero
// if a point needs clipping.
typedef struct { const mxs_trans *o2c; float *pts; int *sxy; } sMmPs2Sink;
extern int r3_ps2_xform_pts(int n, const mxs_trans *o2c, const mxs_vector *src, float *dst, int *sxy);

static int mm_wsink_ps2(int nb, int first, mxs_vector *vbuf, void *ctx)
{
   const sMmPs2Sink *k = (const sMmPs2Sink *)ctx;
   return r3_ps2_xform_pts(nb, k->o2c, vbuf, k->pts + 4 * first, k->sxy + 2 * first);
}

// `!mmwfast` (default 1): mm_weighted_verts without newlib's sines.  Nearly
// every weighted vertex has its own weight (merchant: 68 vertices, 55
// weights), so the weight cache rarely hits and each vertex paid two sinf,
// two divisions, quat_to_matrix and mx_mat_mul_vec as calls (~1080 cycles).
// Here: the same slerp from the identity (the arc once per chunk, as there),
// the sines from mm_sin_0pi, one reciprocal of sin(omega) per chunk, and
// quat_to_matrix's matrix applied inline in mx_mat_mul_vec's order.  The
// points differ from the exact path in the last bits.
int g_ps2MmWFast = 1;

// sin(x) for 0 <= x <= pi (the slerp's arguments t * omega): reflected onto
// [0, pi/2], then an odd polynomial of degree 9 (least-squares fit; the
// error in float is below 2e-7 over [0, pi]).
static inline float mm_sin_0pi(float x)
{
   float x2;
   if (x > 1.57079632679f)
      x = 3.14159265359f - x;
   x2 = x * x;
   return x * (1.0f + x2 * (-1.666665708e-1f + x2 * (8.333045771e-3f +
               x2 * (-1.980925216e-4f + x2 * 2.606377566e-6f))));
}

typedef struct { float f; } __attribute__((packed)) mm_uf;   // packed model data

static int mm_weighted_verts_fast(mms_data_chunk *d, quat *qchild, mm_wsink sink, void *ctx)
{
   int i, b, nb, res = 0;
   quat qs;
   float omega = 0.0f, rs = 1.0f;
   int fast;
   mxs_vector vbuf[MM_WBATCH];
   PS2_ZONE_BEGIN(zw);
   {   // the arc, as in mm_weighted_verts with qid = (1, 0, 0, 0)
      const float dw = 1.0f - qchild->w, sw = 1.0f + qchild->w;
      const float xyz = qchild->x * qchild->x + qchild->y * qchild->y + qchild->z * qchild->z;
      float cos_omega;
      if (dw * dw + xyz > sw * sw + xyz) {
         qs.w = -qchild->w; qs.x = -qchild->x; qs.y = -qchild->y; qs.z = -qchild->z;
      } else
         qs = *qchild;
      cos_omega = qs.w;
      fast = ((1.0f + cos_omega) > 0.00001f) && ((1.0f - cos_omega) > 0.00001f);
      if (fast) {
         omega = acosf(cos_omega);
         rs = 1.0f / sinf(omega);
      }
   }
   PS2_ZONE_LAP(zw, "mm:warc");   // TEMP
   for (b = 0; b < d->verts; b += MM_WBATCH) {
      const mm_uf *wt = (const mm_uf *)&mmd_weights[d->weight_start + b];
      const mm_uf *v = (const mm_uf *)&mmd_vert_vecs[b + d->vert_start];
      nb = d->verts - b;
      if (nb > MM_WBATCH) nb = MM_WBATCH;
      for (i = 0; i < nb; i++, v += 3) {
         const float t = wt[i].f;
         float qw, qx, qy, qz;
         if (fast) {
            const float s1 = mm_sin_0pi((1.0f - t) * omega) * rs;
            const float s2 = mm_sin_0pi(t * omega) * rs;
            qw = s1 + s2 * qs.w; qx = s2 * qs.x; qy = s2 * qs.y; qz = s2 * qs.z;
         } else {
            quat q, qid;
            quat_identity(&qid);
            quat_slerp(&q, &qid, qchild, t);
            qw = q.w; qx = q.x; qy = q.y; qz = q.z;
         }
         {   // quat_to_matrix, then mx_mat_mul_vec
            const float xs = qx * 2.0f, ys = qy * 2.0f, zs = qz * 2.0f;
            const float wx = qw * xs, wy = qw * ys, wz = qw * zs;
            const float xx = qx * xs, xy = qx * ys, xz = qx * zs;
            const float yy = qy * ys, yz = qy * zs, zz = qz * zs;
            const float vx = v[0].f, vy = v[1].f, vz = v[2].f;
            vbuf[i].x = (1.0f - (yy + zz)) * vx + (xy + wz) * vy + (xz - wy) * vz;
            vbuf[i].y = (xy - wz) * vx + (1.0f - (xx + zz)) * vy + (yz + wx) * vz;
            vbuf[i].z = (xz + wy) * vx + (yz - wx) * vy + (1.0f - (xx + yy)) * vz;
         }
      }
      PS2_ZONE_LAP(zw, "mm:wslerp");   // TEMP
      res |= sink(nb, b + d->vert_start, vbuf, ctx);
      PS2_ZONE_LAP(zw, "mm:wsink");   // TEMP
   }
   if (!fast) PS2_ZONE_COUNT("mm:wnofast", 1);   // TEMP
   PS2_ZONE_END(zw, "mm:wverts");
   return res;
}

int mm_ps2_weighted_points(mms_data_chunk *d, quat *qchild, const mxs_trans *o2c,
                           float *pts, int *sxy)
{
   sMmPs2Sink k;
   k.o2c = o2c; k.pts = pts; k.sxy = sxy;
   if (g_ps2MmWFast)
      return mm_weighted_verts_fast(d, qchild, mm_wsink_ps2, &k);
   return mm_weighted_verts(d, qchild, mm_wsink_ps2, &k);
}

// mm_transform_stretchy_normals on the compact buffers (same arithmetic).
void mm_ps2_stretchy_normals(mms_segment *s, const float *pts, const int *sxy, float *norms)
{
   int i, j;
   mms_mapping *map;
   mms_pgon *p;
   mms_data_chunk *d;

   map=&mmd_mappings[s->map_start];
   for(i=0;i<s->smatsegs;i++,map++)
   {
      d = &mmd_smatsegs[*map].data;
      p = &mmd_pgons[d->pgon_start];

      for (j=d->pgon_start; j<d->pgon_start+d->pgons; p++,j++)
      {
         const int ia = p->v[0], ib = p->v[1], ic = p->v[2];
         const float aw = pts[4 * ia + 3], bw = pts[4 * ib + 3], cw = pts[4 * ic + 3];
         const fix asx = sxy[2 * ia], asy = sxy[2 * ia + 1];
         const fix bsx = sxy[2 * ib], bsy = sxy[2 * ib + 1];
         const fix csx = sxy[2 * ic], csy = sxy[2 * ic + 1];

         norms[j] = -BIG_FLOAT;
         if (aw >= 0.0 || bw >= 0.0 || cw >= 0.0)
            if (aw < 0.0 || aw > 1.0
             || bw < 0.0 || bw > 1.0
             || cw < 0.0 || cw > 1.0
             || (fix_mul((bsx - asx) >> 8, (csy - asy) >> 8)
               - fix_mul((bsy - asy) >> 8, (csx - asx) >> 8) <= 0))
               norms[j] = BIG_FLOAT;
      }
   }
}
#endif


static void _mm_transform_attachments(mxs_trans *segment_trans,
                                      int segment_index)
{
   int num_attachments = mmd_custom_data->num_attachments;

   if (num_attachments) {
      int i;
      mxs_trans *trans = mmd_buff_attach_trans;
      mms_attachment *attachment = mmd_custom_data->attachment_list;

      for (i = 0; i < num_attachments; ++i) {
         if (attachment->segment_index == segment_index)
            mx_mul_trans(trans, segment_trans, &attachment->relative_trans);

         ++trans;
         ++attachment;
      }
   }
}


void mm_transform_seg_any(mms_segment *s, int segment_index)
{
   int i;
   mms_mapping *map;
   mxs_trans trans;
   mxs_vector  *viewer;
   int num_smatsegs = s->smatsegs;
   int num_attachments = mmd_custom_data->num_attachments;

   if (!num_smatsegs && !num_attachments)
      return;
   PS2_ZONE_BEGIN(zseg);

   // transform the viewer into object space now we can do dot prods
   // on pgon normals
   viewer = r3_get_view_in_obj();
   PS2_ZONE_LAP(zseg, "mm:viewer");   // TEMP

   map=&mmd_mappings[s->map_start];

   if(s->flags&MMSEG_FLAG_STRETCHY)
   {
      quat q;

      PS2_ZONE_BEGIN(zj);
      stretchy_joint_cback(mmd_model, s->joint_id, &trans, &q);
      PS2_ZONE_END(zj, "mm:joint");
      PS2_ZONE_BEGIN(zo);   // TEMP
      r3_start_object_trans(&trans);
      r3_start_block();
      PS2_ZONE_END(zo, "mm:objpush");
      for(i = 0; i < num_smatsegs; ++map, ++i)
      {
         mm_transform_weighted_data_chunk(&mmd_smatsegs[*map].data,viewer,&q);
      }

      r3_end_block();
      r3_end_object();
   } else
   {
      PS2_ZONE_BEGIN(zj);
      joint_pos_cback(mmd_model, s->joint_id, &trans);
      PS2_ZONE_END(zj, "mm:joint");
      PS2_ZONE_BEGIN(zo);   // TEMP
      // XXX should make this a start and stop function?
      r3_start_object_trans(&trans);
      r3_start_block();
      PS2_ZONE_END(zo, "mm:objpush");
      for(i = 0; i < num_smatsegs; ++map, ++i)
      {
         mm_transform_data_chunk(&mmd_smatsegs[*map].data,viewer);
      }

      r3_end_block();
      r3_end_object();
   }

   PS2_ZONE_LAP(zseg, "mm:segbody");   // TEMP
   if (num_attachments)
      _mm_transform_attachments(&trans, segment_index);
   PS2_ZONE_END(zseg, "mm:seg");
}


///////////////////////////////////////////////////////////////
// world-space rotation for mesh-ray intersection--does not deal
// w/(u,v)s, normals, or attachments, just vertices
static void mm_o2w_weighted_data_chunk(mms_data_chunk *d, quat *qchild)
{
   int i;
   quat q,qid;
   mxs_matrix delta;
   mxs_vector v;  // our vertex in object space, from the weighted quat

   quat_identity(&qid);

   // calculate the orientations based on vertex weight
   for (i = 0; i < d->verts; ++i) {
      quat_slerp(&q, &qid, qchild,
                 ((const struct { float f; } __attribute__((packed)) *)
                  &mmd_weights[d->weight_start + i])->f);   // may be unaligned
      quat_to_matrix(&delta, &q);
      mx_mat_mul_vec(&v, &delta, &mmd_vert_vecs[d->vert_start + i]);
      r3_transform_o2w(&mmd_buff_point(d->vert_start + i)->p, &v);
   }
}


static void mm_o2w_data_chunk(mms_data_chunk *d)
{
   int i;

   if(!d->verts)
      return;

   for (i = 0; i < d->verts; ++i) {
      r3_transform_o2w(&mmd_buff_point(d->vert_start + i)->p,
                       &mmd_vert_vecs[d->vert_start + i]);
   }
}


void mm_o2w_seg_any(mms_segment *s)
{
   int i;
   mms_mapping *map;
   mxs_trans trans;
   int num_smatsegs = s->smatsegs;

   if (!num_smatsegs)
      return;

   map = &mmd_mappings[s->map_start];

   if(s->flags & MMSEG_FLAG_STRETCHY) {
      quat q;

      stretchy_joint_cback(mmd_model, s->joint_id, &trans, &q);
      r3_start_object_trans(&trans);
      r3_start_block();

      for(i = 0; i < num_smatsegs; ++map, ++i)
         mm_o2w_weighted_data_chunk(&mmd_smatsegs[*map].data, &q);

      r3_end_block();
      r3_end_object();
   } else {
      joint_pos_cback(mmd_model, s->joint_id, &trans);
      r3_start_object_trans(&trans);
      r3_start_block();

      for(i = 0; i < num_smatsegs; ++map, ++i)
         mm_o2w_data_chunk(&mmd_smatsegs[*map].data);

      r3_end_block();
      r3_end_object();
   }
}
