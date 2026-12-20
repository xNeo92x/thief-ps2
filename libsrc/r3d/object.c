/*
 * $Source: x:/prj/tech/libsrc/r3d/RCS/object.c $
 * $Revision: 1.14 $
 * $Author: KEVIN $
 * $Date: 1997/06/30 16:34:08 $
 *
 * Transform and projection definitions
 *
 */

#include <lg.h>
#include <_xfrm.h>
#include <matrix.h>
#include <object.h>
#ifdef DARK_PLATFORM_PS2
#include <ps2zone.h>
#endif

// stack_base points to first first place to write to, result of malloc, basically
// stack_cur points to next place to write to, starts at stack_base
// stack_size is current depth == elements on stack, starts at zero
// stack_max is max depth == max elements that can fit on stack

static void push_stack(void)
{
   // need to realloc, if already full
   if (cx.stack_size == cx.stack_max) {
      r3s_trans *n;

      #ifdef DBG_ON
      Warning(("r3d: push_stack: needs to realloc, may want to increase xform stack\n"));
      #endif

      cx.stack_max *= 2;
      n = (r3s_trans *)Realloc(cx.stack_base,cx.stack_max);
 
      #ifdef DBG_ON
      if (cx.stack_base == NULL) {
         Warning(("r3d: start_object: depth %d out of memory\n",cx.stack_max));
         cx.stack_max /= 2;
         return;
      }
      #endif

      cx.stack_base = n;
      cx.stack_cur = cx.stack_base + cx.stack_size;
   }

   // copy it up
   *cx.stack_cur = cx.o2w;

   cx.stack_cur++;
   cx.stack_size++;
}


static void pop_stack(void) {
   // need to realloc, if already full
   #ifdef DBG_ON
   if (cx.stack_size == 0) {
      Warning(("r3d: end_object: too many end_objects\n"));
      return;
   }
   #endif

   // copy it down
   cx.stack_cur--;
   cx.o2w = *cx.stack_cur;
   cx.stack_size--;
}


// Starts an object coordinate system, with no orientation.  What happens
// is the object stack is incremented, and the new transform is
// calculated.  Sets o2c_invalid.  All of them do. 

void r3_start_object(mxs_vector *v)
{
   mxs_vector vtmp;

   TEST_STATE("r3_start_object");

   push_stack();

   // M1m2 + m1
   mx_mat_mul_vec(&vtmp,X2MAT(&cx.o2w),v);
   mx_addeq_vec(X2VEC(&cx.o2w),&vtmp);
   cx.o2c_invalid=TRUE;
}

void r3_start_object_angles(mxs_vector *v, mxs_angvec *a,r3e_order o)
{
   mxs_trans tmp;

   TEST_STATE("r3_start_object_angles");

   push_stack();

   // build the matrix from the angles
   _r3_concat_matrix(&tmp.mat,a,o);
   tmp.vec = *v;

   mx_mul_trans(X2TRANS(&cx.o2w),X2TRANS(cx.stack_cur-1),&tmp);
   cx.o2c_invalid=TRUE;
}

// push onto stack, transform
void r3_start_object_trans(mxs_trans *t)
{
   TEST_STATE("r3_start_object_trans");

   push_stack();

   mx_mul_trans(X2TRANS(&cx.o2w),X2TRANS(cx.stack_cur-1),t);
   cx.o2c_invalid=TRUE;
}

// These next three are useful for retardo-vision objects, and internally
// for bsp objects that are hinged.
// note that are really all the same and perhaps should be one function that
// has several macro calls, and just passes in an index

typedef void (*rot_fun)(mxs_matrix *,const mxs_matrix *,mxs_ang);
static rot_fun rot_table[3] = {
   mx_rot_x_mat,
   mx_rot_y_mat,
   mx_rot_z_mat
};


//n = 0,1,2 for x,y,z, uses a macro to expand it.
// but you can call it directly too
void r3_start_object_n(mxs_vector *v,mxs_ang ang,int n)
{
   mxs_vector vtmp;

   TEST_STATE("r3_start_object_n");

   #ifdef DBG_ON
   if (n<0 || n>2) {
      Warning(("r3_start_object_n: angle arg outside of 0-2\n"));
      return;
   }
   #endif

   push_stack();

   // first rotate vector through old transform
   // then rotate matrix
   mx_mat_mul_vec(&vtmp,X2MAT(&cx.o2w),v);
   mx_addeq_vec(X2VEC(&cx.o2w),&vtmp);
   rot_table[n](X2MAT(&cx.o2w),X2MAT(cx.stack_cur-1),ang);

   cx.o2c_invalid=TRUE;
}

// Ends the object transform scope

void r3_end_object()
{
   TEST_STATE("r3_end_object");
   
   pop_stack();
   cx.o2c_invalid = TRUE;
}

#ifdef DARK_PLATFORM_PS2
// PS2 mesh segments (mm render.c mm_ps2_render): what r3_start_object_trans(t)
// followed by r3_start_block() compute (o2w, o2c and the viewer in object
// space), with the same calls, without touching the stack.  w2c must be
// valid: call r3_start_block()/r3_end_block() once before.
// `!r3objfast` (default 1): when the parent is the world (identity o2w,
// as for meshes, which never push an object), o2w = t exactly (1 * a + 0 * b
// is a), so only w2c * t remains; that product and the viewer are written
// inline in mx_mul_trans' / mx_trans_tmul_vec's order (same results).
int g_ps2R3ObjFast = 1;
typedef unsigned int __attribute__((may_alias)) r3_u32a;

void r3_ps2_object_trans(const mxs_trans *t, mxs_trans *o2w, mxs_trans *o2c, mxs_vector *vino)
{
   const mxs_trans *p = X2TRANS(&cx.o2w), *w = X2TRANS(&cx.w2c);
   const mxs_vector *view = X2VEC(&cx.view_trans);
   // the inline path reads and writes whole floats: all must be aligned
   if (g_ps2R3ObjFast && !(((unsigned)p | (unsigned)w | (unsigned)view | (unsigned)t |
                            (unsigned)o2w | (unsigned)o2c | (unsigned)vino) & 3)) {
      const r3_u32a *pw = (const r3_u32a *)p;
      if (pw[0] == 0x3f800000 && pw[4] == 0x3f800000 && pw[8] == 0x3f800000 &&
          !(pw[1] | pw[2] | pw[3] | pw[5] | pw[6] | pw[7] | pw[9] | pw[10] | pw[11])) {
         const float *a = (const float *)w, *b = (const float *)t, *v = (const float *)view;
         float *c = (float *)o2c, d0, d1, d2;
         int j;
         mxs_trans so2w, so2c;
         mxs_vector svino;
         if (g_ps2R3ObjFast == 2) {   // TEMP: the exact calls, for the comparison below
            mx_mul_trans(&so2w, X2TRANS(&cx.o2w), (mxs_trans *)t);
            mx_mul_trans(&so2c, X2TRANS(&cx.w2c), &so2w);
            mx_trans_tmul_vec(&svino, &so2w, X2VEC(&cx.view_trans));
         }
         *o2w = *t;
         for (j = 0; j < 4; ++j, b += 3, c += 3) {   // columns, then the vector
            const float b0 = b[0], b1 = b[1], b2 = b[2];
            c[0] = a[0] * b0 + a[3] * b1 + a[6] * b2;
            c[1] = a[1] * b0 + a[4] * b1 + a[7] * b2;
            c[2] = a[2] * b0 + a[5] * b1 + a[8] * b2;
         }
         c -= 3;
         c[0] += a[9]; c[1] += a[10]; c[2] += a[11];   // M1 m2 + m1
         b = (const float *)t;
         d0 = v[0] - b[9]; d1 = v[1] - b[10]; d2 = v[2] - b[11];
         vino->x = b[0] * d0 + b[1] * d1 + b[2] * d2;
         vino->y = b[3] * d0 + b[4] * d1 + b[5] * d2;
         vino->z = b[6] * d0 + b[7] * d1 + b[8] * d2;
         if (g_ps2R3ObjFast == 2) {   // TEMP: count differing elements, worst relative error
            const float *f[3] = { (const float *)o2w, (const float *)o2c, (const float *)vino };
            const float *e[3] = { (const float *)&so2w, (const float *)&so2c, (const float *)&svino };
            static const int n[3] = { 12, 12, 3 };
            int k, i, dw = 0, dc = 0, dv = 0, big = 0;
            for (k = 0; k < 3; ++k)
               for (i = 0; i < n[k]; ++i) {
                  const float x = f[k][i], y = e[k][i], df = x > y ? x - y : y - x;
                  const float mag = (y < 0 ? -y : y) + 1e-6f;
                  if (x != y) { if (k == 0) ++dw; else if (k == 1) ++dc; else ++dv; }
                  if (df > 1e-5f * mag) ++big;
               }
            PS2_ZONE_COUNT("r3:ochk", 1);
            if (dw) PS2_ZONE_COUNT("r3:odiffw", dw);
            if (dc) PS2_ZONE_COUNT("r3:odiffc", dc);
            if (dv) PS2_ZONE_COUNT("r3:odiffv", dv);
            if (big) PS2_ZONE_COUNT("r3:obig", big);
            *o2w = so2w; *o2c = so2c; *vino = svino;   // run on the exact values
         }
         return;
      }
   }
   mx_mul_trans(o2w, X2TRANS(&cx.o2w), (mxs_trans *)t);
   mx_mul_trans(o2c, X2TRANS(&cx.w2c), o2w);
   mx_trans_tmul_vec(vino, o2w, X2VEC(&cx.view_trans));
}
#endif

// These are considered pathological, and so, aren't
// implemented as block calls or anything like that.


// Rotate a vector from object space to camera space,
// meaning this is non-orthogonal, beware
void r3_rotate_o2c(mxs_vector *dst,mxs_vector *src)
{
   TEST_IN_CONTEXT("r3_rotate_o2c");
   mx_mat_mul_vec(dst,X2MAT(&cx.o2c),src);
}

// transform from object to world space 
// could be matrix
void r3_transform_o2w(mxs_vector *dst, mxs_vector *src)
{
   TEST_IN_CONTEXT("r3_transform_o2w");
   mx_trans_mul_vec(dst,X2TRANS(&cx.o2w),src);
}

// Rotate a vector from object to world space
void r3_rotate_o2w(mxs_vector *dst, mxs_vector *src)
{
   TEST_IN_CONTEXT("r3_rotate_o2w");
   mx_mat_mul_vec(dst,X2MAT(&cx.o2w),src);
}


// transform from world to object space
// could be matrix
void r3_transform_w2o(mxs_vector *dst, mxs_vector *src)
{
   TEST_IN_CONTEXT("r3_transform_w2o");
   mx_trans_tmul_vec(dst,X2TRANS(&cx.o2w),src);
}

// rotate vector from world to object space
// could be matrix
void r3_rotate_w2o(mxs_vector *dst, mxs_vector *src)
{
   TEST_IN_CONTEXT("r3_rotate_w2o");
   mx_mat_tmul_vec(dst,X2MAT(&cx.o2w),src);
}
