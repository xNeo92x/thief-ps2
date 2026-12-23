// Aim assist for the bow with a controller: the arithmetic (PS2).
//
// No engine types here, so that a test program on the PC can run it.
// ps2aim.cpp feeds it with the camera, the arrow and the objects in view.
//
// While the bow is drawn:
//  - the stick turns the view more slowly and with a finer curve,
//  - the view slows down further when it passes near a target,
//  - it follows a target that moves (or that the player walks past) in part,
//  - an arrow released close to a target leaves in the direction that hits it:
//    the target's movement and the arrow's drop are worked out.
//
// "Near" counts everything between the target itself and the point one would
// have to aim at to hit it (ahead of it and above it), so aiming straight at a
// guard and aiming by feel both work.
//
// Units: feet, seconds; angles are tangents in the plane before the camera
// (x left, y up) or turns (1 = 360 degrees).

#ifndef PS2AIM_H
#define PS2AIM_H

#include <math.h>

#define AIM_DEG 0.0174533f

struct sAimView                  // the camera
{
   float eye[3];
   float f[3], l[3], u[3];       // forward, left, up
   float zoom;                   // 1 to 3 (the bow zooms after 3 s)
};

struct sAimBody                  // something to shoot at
{
   int   id;
   float a[3], b[3];             // the ends of its middle line
   float r;                      // its radius around that line
   float v[3];                   // how it moves
};

struct sAimArrow
{
   float s[3];                   // where it starts
   float w[3];                   // velocity it gets from the player
   float speed;
   float g;                      // its gravity
   float step;                   // length of a physics step
};

struct sAimFit                   // how the view stands to a body
{
   float e;                      // angle left to it, 0 = on it
   float p[3];                   // the point aimed at
   float dir[3];                 // direction in which the arrow hits it
   float t;                      // flight time
   float dist;
};

struct sAimTune
{
   float strength;               // 0 = only the finer stick, 1 = default, 2 = most
   float speed;                  // factor for the turn speed while aiming
};

struct sAimState
{
   int   id;                     // the body followed, 0 = none
   float d[3];                   // direction to its middle in the last frame
   float blend;                  // 0 = normal stick, 1 = aiming
};

static inline float AimDot(const float *a, const float *b)
{
   return a[0] * b[0] + a[1] * b[1] + a[2] * b[2];
}

static inline float AimClamp(float v, float lo, float hi)
{
   return v < lo ? lo : v > hi ? hi : v;
}

// 1 up to "in", 0 from "out" on, smooth between
static inline float AimFade(float e, float in, float out)
{
   if (e <= in)
      return 1.0f;
   if (e >= out)
      return 0.0f;
   const float x = (out - e) / (out - in);
   return x * x * (3.0f - 2.0f * x);
}

// The direction in which the arrow has to leave to meet the point p moving
// with v. Returns the flight time, or -1 if it cannot get there on the flat
// arc. The physics moves in steps (velocity first, then the place), so after n
// steps the drop is g/2 * t * (t + step).
static float AimSolve(const sAimArrow *q, const float *p, const float *v, float *dir)
{
   float d[3], m[3], r[3];
   for (int i = 0; i < 3; i++)
   {
      d[i] = p[i] - q->s[i];
      m[i] = v[i] - q->w[i];
   }
   const float dist = sqrtf(AimDot(d, d));
   if (q->speed < 1.0f || dist < 0.5f)
      return -1.0f;

   // h(t) = |way at t| / speed - t starts above zero and falls; its first zero
   // is the flat arc, found with Newton steps.
   float t = 0.0f;
   for (int n = 0; n < 32; n++)
   {
      float slope[3];
      for (int i = 0; i < 3; i++)
      {
         r[i] = d[i] + m[i] * t;
         slope[i] = m[i];
      }
      r[2] += 0.5f * q->g * t * (t + q->step);
      slope[2] += q->g * (t + 0.5f * q->step);
      const float len = sqrtf(AimDot(r, r));
      if (len < 0.01f)
         return -1.0f;
      const float h = len / q->speed - t;
      const float dh = AimDot(r, slope) / (len * q->speed) - 1.0f;
      if (dh > -0.05f)
         return -1.0f;           // turns up again before it reaches zero
      const float more = -h / dh;
      t += more;
      if (t < 0.0f || t > 4.0f)
         return -1.0f;
      if (fabsf(more) > 0.0003f)
         continue;
      for (int i = 0; i < 3; i++)
         dir[i] = r[i] / len;
      // Steeper than 35 degrees above the target is no aimed shot any more.
      return AimDot(dir, d) >= 0.82f * dist ? t : -1.0f;
   }
   return -1.0f;
}

// How far the view is from the body. FALSE if it is behind the camera or out
// of the arrow's reach.
static int AimMeasure(const sAimView *w, const sAimBody *b, const sAimArrow *q, sAimFit *o)
{
   // the point of the middle line nearest to the line of view
   float m[3], n[3];
   for (int i = 0; i < 3; i++)
   {
      m[i] = b->a[i] - w->eye[i];
      n[i] = b->b[i] - b->a[i];
   }
   const float mf = AimDot(m, w->f), nf = AimDot(n, w->f);
   const float nn = AimDot(n, n) - nf * nf;
   float k = 0.5f;
   if (nn > 0.0001f)
      k = AimClamp(-(AimDot(m, n) - mf * nf) / nn, 0.0f, 1.0f);

   float d[3];
   for (int i = 0; i < 3; i++)
   {
      d[i] = m[i] + n[i] * k;
      o->p[i] = w->eye[i] + d[i];
   }
   const float depth = AimDot(d, w->f);
   if (depth < 2.0f)
      return 0;
   o->dist = sqrtf(AimDot(d, d));
   const float x0 = AimDot(d, w->l) / depth, y0 = AimDot(d, w->u) / depth;

   o->t = AimSolve(q, o->p, b->v, o->dir);
   if (o->t < 0.0f)
      return 0;
   const float ahead = AimDot(o->dir, w->f);
   if (ahead < 0.3f)
      return 0;
   const float x1 = AimDot(o->dir, w->l) / ahead - x0;
   const float y1 = AimDot(o->dir, w->u) / ahead - y0;

   // distance from the middle of the view to the line between the two
   const float ll = x1 * x1 + y1 * y1;
   const float s = ll > 1e-8f ? AimClamp(-(x0 * x1 + y0 * y1) / ll, 0.0f, 1.0f) : 0.0f;
   const float x = x0 + s * x1, y = y0 + s * y1;
   const float e = sqrtf(x * x + y * y) - b->r / depth;
   o->e = e > 0.0f ? e : 0.0f;
   return 1;
}

// Widths of the zones in degrees around a target, at zoom 1 and strength 1.
#define AIM_NEAR_IN    0.5f      // full slowing and following
#define AIM_NEAR_OUT   4.5f      // none
#define AIM_SHOT_IN    1.5f      // the arrow is turned all the way
#define AIM_SHOT_OUT   4.0f      // not at all
#define AIM_KEEP       0.7f      // the body already followed wins by this much
#define AIM_SLOW       0.55f     // how much slower near a target
#define AIM_FOLLOW     0.70f     // part of the target's movement the view takes over
#define AIM_RATE       0.30f     // turn speed while aiming, part of the normal one
#define AIM_CURVE      1.35f     // extra curve of the stick while aiming
#define AIM_RATE_UP    0.80f     // up and down a little slower still

static inline float AimZone(const sAimView *w, const sAimTune *k, float deg)
{
   return deg * AIM_DEG * k->strength / (w->zoom > 1.0f ? w->zoom : 1.0f);
}

// The body nearest to the view, or -1. "see" tells whether nothing stands
// between; it is asked only for bodies that would be chosen.
static int AimPick(const sAimState *st, const sAimView *w, const sAimBody *b, int n,
                   const sAimArrow *q, const sAimTune *k, float out,
                   int (*see)(int index, const sAimFit *fit, void *data), void *data,
                   sAimFit *fit)
{
   unsigned done = 0;
   const float limit = AimZone(w, k, out);
   sAimFit f[16];
   if (n > 16)
      n = 16;
   for (int i = 0; i < n; i++)
      if (!AimMeasure(w, &b[i], q, &f[i]) || f[i].e >= limit)
         done |= 1u << i;
   for (int tries = 0; tries < 3; tries++)
   {
      int best = -1;
      float least = 0.0f;
      for (int i = 0; i < n; i++)
      {
         if (done & (1u << i))
            continue;
         const float e = f[i].e - (st && st->id == b[i].id ? AimZone(w, k, AIM_KEEP) : 0.0f)
                         + 0.00002f * f[i].dist;      // equal: the nearer one
         if (best < 0 || e < least)
         {
            best = i;
            least = e;
         }
      }
      if (best < 0)
         return -1;
      if (!see || see(best, &f[best], data))
      {
         *fit = f[best];
         return best;
      }
      done |= 1u << best;
   }
   return -1;
}

// One frame of aiming. "turn" and "look" are the stick's normal rates (turns
// per second, right and down positive), "full" the rate at full deflection.
// The result is how far the view turns in this frame: yaw to the left, pitch
// upwards, in turns. "b" is the body chosen by AimPick (NULL: none).
static void AimTurn(sAimState *st, const sAimView *w, const sAimBody *b, const sAimFit *fit,
                    int aiming, float dt, float turn, float look, float full,
                    const sAimTune *k, float *yaw, float *pitch)
{
   st->blend = AimClamp(st->blend + (aiming ? dt / 0.25f : -dt / 0.15f), 0.0f, 1.0f);

   float near_ = 0.0f, fy = 0.0f, fp = 0.0f;
   if (b && fit && aiming)
   {
      float d[3];
      for (int i = 0; i < 3; i++)
         d[i] = 0.5f * (b->a[i] + b->b[i]) - w->eye[i];
      const float len = sqrtf(AimDot(d, d));
      for (int i = 0; i < 3; i++)
         d[i] /= len;
      near_ = AimFade(fit->e, AimZone(w, k, AIM_NEAR_IN), AimZone(w, k, AIM_NEAR_OUT));
      const float flat = d[0] * d[0] + d[1] * d[1];
      if (st->id == b->id && flat > 0.05f && len > 5.0f)
      {
         // how far the body's direction turned since the last frame
         const float most = 1.2f * dt;      // no faster than ~70 degrees/s
         fy = AimClamp((st->d[0] * d[1] - st->d[1] * d[0]) / flat, -most, most);
         fp = AimClamp((d[2] - st->d[2]) / sqrtf(flat), -most, most);
      }
      st->id = b->id;
      for (int i = 0; i < 3; i++)
         st->d[i] = d[i];
   }
   else
      st->id = 0;

   const float follow = AimClamp(AIM_FOLLOW * k->strength, 0.0f, 0.95f) * near_ * 0.1591549f;
   const float slow = 1.0f - AimClamp(AIM_SLOW * k->strength, 0.0f, 0.8f) * near_;

   // the stick: a finer curve on the deflection, then the slower rate
   float rate = 1.0f, up = 1.0f;
   const float m = sqrtf(turn * turn + look * look) / (full > 0.01f ? full : 0.01f);
   if (m > 0.001f)
   {
      const float fine = AIM_RATE * k->speed * powf(m < 1.0f ? m : 1.0f, AIM_CURVE - 1.0f) * slow
                         / (w->zoom > 1.0f ? w->zoom : 1.0f);
      rate = 1.0f + st->blend * (fine - 1.0f);
      up = 1.0f + st->blend * (AIM_RATE_UP - 1.0f);
   }
   *yaw = -turn * rate * dt + fy * follow;
   *pitch = -look * rate * up * dt + fp * follow;
}

// The arrow leaves: "dir" is the direction it has, and gets the one it should
// take. Returns how much it was turned towards the hit (0 to 1).
static float AimRelease(const sAimView *w, const sAimFit *fit, const sAimTune *k, float *dir)
{
   const float part = AimFade(fit->e, AimZone(w, k, AIM_SHOT_IN), AimZone(w, k, AIM_SHOT_OUT));
   if (part <= 0.0f)
      return 0.0f;
   float r[3];
   for (int i = 0; i < 3; i++)
      r[i] = dir[i] + (fit->dir[i] - dir[i]) * part;
   const float len = sqrtf(AimDot(r, r));
   if (len < 0.1f)
      return 0.0f;
   for (int i = 0; i < 3; i++)
      dir[i] = r[i] / len;
   return part;
}

#endif
