// Aim assist for the bow with a controller, engine side (PS2): finds what the
// arrow on the bow is meant for, turns the view (headmove.c asks once per
// frame) and the arrow at the shot (drkwbow.cpp). The arithmetic is in
// ps2aim.h.
//
// "ps2_aim_assist" in the config sets how much it helps (0 = none, 1 =
// default, 2 = most), "ps2_aim_speed" how fast the stick turns the view while
// the bow is up (1 = default).

#include <math.h>
#include <stdio.h>

#include <lg.h>
#include <comtools.h>
#include <appagg.h>
#include <config.h>
#include <matrix.h>
#include <dynarray.h>

#include <objtype.h>
#include <iobjsys.h>
#include <traitman.h>
#include <traitbas.h>
#include <objquery.h>
#include <objpos.h>
#include <osysbase.h>

#include <camera.h>
#include <playrobj.h>
#include <simtime.h>
#include <gen_bind.h>

#include <wrtype.h>
#include <port.h>

#include <phcore.h>
#include <phmods.h>
#include <phmod.h>
#include <phmodsph.h>
#include <phmodobb.h>
#include <physapi.h>
#include <phprop.h>
#include <phoprop.h>
#include <phconst.h>

#include <ai.h>
#include <aiapiiai.h>
#include <aisgtcst.h>

#include <litprop.h>
#include <litprops.h>
#include <rendprop.h>

#include <drkinvui.h>
#include <drkwbow.h>

#include "ps2aim.h"

// Must be last header
#include <dbmem.h>

///////////////////////////////////////////////////////////////////////////////

enum                       // what an arrow is meant for
{
   kAimAlive  = 1,         // creatures
   kAimBoard  = 2,         // practice targets
   kAimFlame  = 4,         // torches and the like
   kAimFire   = 8,         // creatures of fire
   kAimUndead = 16,
};

#define AIM_BODIES    8    // looked at every frame
#define AIM_LOOK_MS   100  // how often they are chosen anew
#define AIM_SEE_MS    150  // how long a sight test holds
#define AIM_CONE      0.90f   // cosine of the angle in which they are chosen
#define AIM_FAR       130.0f  // feet

struct sAimInfo            // to g_body of the same index
{
   float    last[3];       // its place in the last frame
   BOOL     known;
   BOOL     seen;
   tSimTime when;          // of the sight test, 0 = none yet
};

static sAimBody  g_body[AIM_BODIES];
static sAimInfo  g_info[AIM_BODIES];
static int       g_bodies = 0;
static tSimTime  g_chosen = 0;         // when

static cDynArray<ObjID> g_still;       // boards or flames of the level
static ObjID     g_kindOf = OBJ_NULL;  // arrow archetype g_kind and g_still are for
static tSimTime  g_kindAt = 0;         // when they were looked up
static int       g_kind = 0;
static float     g_speed = 60.0f;      // of that arrow at full power
static float     g_gravity = 21.0f;

static sAimState g_state;
static sAimTune  g_tune = { 1.0f, 1.0f };
static BOOL      g_tuneRead = FALSE;
static BOOL      g_aiming = FALSE;
static float     g_step = 1.0f / 60.0f;   // length of the last frame

///////////////////////////////////////////////////////////////////////////////

EXTERN void Ps2AimSet(float strength, float speed)
{
   g_tune.strength = AimClamp(strength, 0.0f, 2.0f);
   g_tune.speed = AimClamp(speed, 0.3f, 3.0f);
   g_tuneRead = TRUE;
}

static void ReadTune(void)
{
   float strength = 1.0f, speed = 1.0f;

   config_get_float("ps2_aim_assist", &strength);
   config_get_float("ps2_aim_speed", &speed);
   Ps2AimSet(strength, speed);
}

static ObjID Named(const char *name)
{
   AutoAppIPtr_(ObjectSystem, pObjSys);
   return pObjSys->GetObjectNamed(name);
}

static BOOL IsA(ObjID obj, const char *name)
{
   const ObjID arch = Named(name);
   if (arch == OBJ_NULL)
      return FALSE;
   AutoAppIPtr_(TraitManager, pTraitMan);
   return obj == arch || pTraitMan->ObjHasDonor(obj, arch);
}

// all objects of the level that descend from the archetype
static void AddStill(const char *name)
{
   const ObjID arch = Named(name);
   if (arch == OBJ_NULL)
      return;
   AutoAppIPtr_(TraitManager, pTraitMan);
   IObjectQuery *query = pTraitMan->Query(arch, kTraitQueryAllDescendents);
   if (!query)
      return;
   for (; !query->Done(); query->Next())
   {
      const ObjID obj = query->Object();
      if (OBJ_IS_CONCRETE(obj) && g_still.Size() < 256)
         g_still.Append(obj);
   }
   SafeRelease(query);
}

// The gravity on the arrow once it flies. On the bow it has no physics yet, and
// this property is not inherited: the launch copies it from the archetype that
// holds it (some way up, "Projectile" for most arrows).
static float ArrowGravity(ObjID arrow)
{
   AutoAppIPtr_(TraitManager, pTraitMan);
   cPhysAttrProp *attr;
   ObjID obj = arrow;

   for (int n = 0; obj != OBJ_NULL && n < 16; n++)
   {
      if (g_pPhysAttrProp->Get(obj, &attr))
         return kGravityAmt * attr->gravity * 0.01f;
      obj = pTraitMan->GetArchetype(obj);
   }
   return kGravityAmt;
}

// Looks up what the arrow on the bow is for and how it flies.
static void ReadArrow(ObjID arrow)
{
   mxs_vector *vel;

   g_speed = 0.0f;
   if (g_pPhysInitVelProp->Get(arrow, &vel))
      g_speed = mx_mag_vec(vel);
   g_gravity = ArrowGravity(arrow);

   g_still.SetSize(0);
   g_kind = kAimAlive;
   if (IsA(arrow, "water"))
      g_kind = kAimFlame | kAimFire | (IsA(arrow, "HolyH2OArrow") ? kAimUndead : 0);
   else if (IsA(arrow, "noise") || IsA(arrow, "EarthArrow") || IsA(arrow, "RopeArrow"))
      g_kind = 0;
   else if (!IsA(arrow, "GasArrow"))
      g_kind = kAimAlive | kAimBoard;

   if (g_kind & kAimBoard)
      AddStill("Target");
   if (g_kind & kAimFlame)
   {
      AddStill("torch");
      AddStill("Brazier");
      AddStill("Censer");
      AddStill("bunsun");
      AddStill("Flame");
   }
}

///////////////////////////////////////////////////////////////////////////////

static inline void Copy(float *dst, const mxs_vector *src)
{
   dst[0] = src->x;
   dst[1] = src->y;
   dst[2] = src->z;
}

static void ReadView(sAimView *w)
{
   Camera *cam = PlayerCamera();
   mxs_vector pos;
   mxs_angvec ang;
   mxs_matrix mat;

   CameraGetLocation(cam, &pos, &ang);
   mx_ang2mat(&mat, &ang);
   Copy(w->eye, &pos);
   Copy(w->f, &mat.vec[0]);
   Copy(w->l, &mat.vec[1]);
   Copy(w->u, &mat.vec[2]);
   w->zoom = cam->zoom;
}

// The arrow as it would leave now.
static void ReadShot(const sAimView *w, float power, sAimArrow *q)
{
   const ObjID arrow = BowArrow();
   const ObjPos *pos = arrow != OBJ_NULL ? ObjPosGet(arrow) : NULL;

   for (int i = 0; i < 3; i++)
      q->s[i] = w->eye[i];
   if (pos)
   {
      float s[3], d[3];
      Copy(s, &pos->loc.vec);
      for (int i = 0; i < 3; i++)
         d[i] = s[i] - w->eye[i];
      if (AimDot(d, d) < 25.0f)
         for (int i = 0; i < 3; i++)
            q->s[i] = s[i];
   }
   mxs_vector vel;
   mx_zero_vec(&vel);
   if (PhysObjHasPhysics(PlayerObject()))
      PhysGetVelocity(PlayerObject(), &vel);
   Copy(q->w, &vel);
   q->speed = g_speed * power;
   q->g = g_gravity;
   q->step = g_step;
}

// Puts the middle line and the radius of an object into b.
static BOOL ReadBody(ObjID obj, sAimBody *b)
{
   cPhysModel *model = g_PhysModels.Get(obj);

   b->id = obj;
   if (model && (model->GetType(0) == kPMT_Sphere || model->GetType(0) == kPMT_SphereHat))
   {
      const cPhysSphereModel *ball = (const cPhysSphereModel *)model;
      Copy(b->a, &model->GetLocationVec(0));
      Copy(b->b, &model->GetLocationVec(0));
      b->r = ball->GetRadius(0);
      if (model->NumSubModels() > 1 && model->GetType(1) == kPMT_Sphere && ball->GetRadius(1) > 0.1f)
      {
         Copy(b->b, &model->GetLocationVec(1));
         b->r = 0.5f * (b->r + ball->GetRadius(1));
      }
      b->r = AimClamp(b->r, 0.4f, 2.5f);
      return TRUE;
   }

   const ObjPos *pos = ObjPosGet(obj);
   if (!pos)
      return FALSE;
   Copy(b->a, &pos->loc.vec);
   b->r = 0.6f;
   float up = 0.0f;
   if (model && model->GetType(0) == kPMT_OBB)
   {
      const cPhysOBBModel *box = (const cPhysOBBModel *)model;
      const mxs_vector size = box->GetEdgeLengths();
      const float x = size.x, y = size.y, z = size.z;
      // half of the middle one of the three lengths
      float mid = x > y ? (y > z ? y : (x > z ? z : x)) : (x > z ? x : (y > z ? z : y));
      // The sub-models of a box are its six faces; its middle is the place of
      // the model itself.
      mxs_matrix mat;
      mxs_vector off;
      mx_ang2mat(&mat, &model->GetRotation());
      mx_mat_mul_vec(&off, &mat, &box->GetOffset());
      mx_addeq_vec(&off, &model->GetLocationVec());
      Copy(b->a, &off);
      b->r = AimClamp(0.5f * mid, 0.4f, 2.0f);
      if (z > x && z > y)
         up = 0.5f * z - b->r;
      if (up < 0.0f)
         up = 0.0f;
   }
   for (int i = 0; i < 3; i++)
      b->b[i] = b->a[i];
   b->a[2] -= up;
   b->b[2] += up;
   return TRUE;
}

static BOOL Burns(ObjID obj)
{
   sAnimLightProp *light;
   if (!ObjAnimLightGet(obj, &light))
      return TRUE;
   const sAnimLight *a = &light->animation;
   return !a->inactive && a->mode != ANIM_LIGHT_MODE_MINIMUM &&
          a->mode != ANIM_LIGHT_MODE_EXTINGUISH && a->mode != ANIM_LIGHT_MODE_SMOOTH_DIM;
}

struct sPicked
{
   ObjID obj;
   float worth;            // smaller = nearer to the middle of the view
};

// Is it before the camera, in reach and something for this arrow? Keeps the
// best AIM_BODIES, the best first.
static void Offer(const sAimView *w, ObjID obj, sPicked *list, int *n, BOOL creature)
{
   if (!ObjHasRefs(obj))
      return;
   const ObjPos *pos = ObjPosGet(obj);
   if (!pos)
      return;
   float d[3];
   Copy(d, &pos->loc.vec);
   for (int i = 0; i < 3; i++)
      d[i] -= w->eye[i];
   const float dist2 = AimDot(d, d);
   if (dist2 > AIM_FAR * AIM_FAR || dist2 < 1.0f)
      return;
   const float ahead = AimDot(d, w->f);
   const float dist = sqrtf(dist2);
   // close ones may stand far off the middle of the view
   if (ahead < (dist < 12.0f ? 0.6f : AIM_CONE) * dist)
      return;
   const float worth = dist - ahead + 0.002f * dist;
   if (*n == AIM_BODIES && list[AIM_BODIES - 1].worth <= worth)
      return;

   // these cost more, so they come last
   if (creature)
   {
      if (!(g_kind & kAimAlive) &&
          !((g_kind & kAimFire) && (IsA(obj, "FireElement") || IsA(obj, "FireShadow"))) &&
          !((g_kind & kAimUndead) && (IsA(obj, "Undead") || IsA(obj, "ZombieTypes"))))
         return;
   }
   else if ((g_kind & kAimFlame) && !Burns(obj))
      return;

   if (*n < AIM_BODIES)
      (*n)++;
   int at = *n - 1;
   for (; at > 0 && list[at - 1].worth > worth; at--)
      list[at] = list[at - 1];
   list[at].obj = obj;
   list[at].worth = worth;
}

static void Choose(const sAimView *w)
{
   sPicked list[AIM_BODIES];
   int n = 0;

   if (g_kind & (kAimAlive | kAimFire | kAimUndead))
   {
      AutoAppIPtr_(AIManager, pAIMan);
      tAIIter iter;
      for (IAI *ai = pAIMan->GetFirst(&iter); ai; ai = pAIMan->GetNext(&iter))
      {
         const cAIState *state = ((cAI *)ai)->GetState();
         if (state && !state->IsDead())
            Offer(w, state->GetID(), list, &n, TRUE);
         ai->Release();
      }
      pAIMan->GetDone(&iter);
   }
   for (int i = 0; i < g_still.Size(); i++)
      Offer(w, g_still[i], list, &n, FALSE);

   // keep what is known about those that stay
   sAimBody body[AIM_BODIES];
   sAimInfo info[AIM_BODIES];
   int m = 0;
   for (int i = 0; i < n; i++)
   {
      if (!ReadBody(list[i].obj, &body[m]))
         continue;
      body[m].v[0] = body[m].v[1] = body[m].v[2] = 0.0f;
      info[m].known = FALSE;
      info[m].seen = FALSE;
      info[m].when = 0;
      for (int k = 0; k < g_bodies; k++)
         if (g_body[k].id == body[m].id)
         {
            info[m] = g_info[k];
            for (int j = 0; j < 3; j++)
               body[m].v[j] = g_body[k].v[j];
         }
      m++;
   }
   for (int i = 0; i < m; i++)
   {
      g_body[i] = body[i];
      g_info[i] = info[i];
   }
   g_bodies = m;
}

// Their places in this frame, and their speed from the way since the last.
static void Track(void)
{
   AutoAppIPtr_(ObjectSystem, pObjSys);
   const float part = AimClamp(g_step / 0.3f, 0.0f, 1.0f);
   int m = 0;

   for (int i = 0; i < g_bodies; i++)
   {
      sAimBody b = g_body[i];
      sAimInfo o = g_info[i];
      if (!pObjSys->Exists(b.id) || !ReadBody(b.id, &b))
         continue;
      for (int j = 0; j < 3; j++)
      {
         const float at = 0.5f * (b.a[j] + b.b[j]);
         if (o.known)
         {
            float v = (at - o.last[j]) / g_step;
            if (v > 30.0f || v < -30.0f)
               v = b.v[j];             // moved elsewhere at once
            b.v[j] += (v - b.v[j]) * part;
         }
         o.last[j] = at;
      }
      o.known = TRUE;
      g_body[m] = b;
      g_info[m] = o;
      m++;
   }
   g_bodies = m;
}

static int See(int index, const sAimFit *fit, void *data)
{
   sAimInfo *o = &g_info[index];
   const tSimTime now = GetSimTime();

   if (o->when && now - o->when < AIM_SEE_MS)
      return o->seen;

   const sAimView *w = (const sAimView *)data;
   mxs_vector eye, end;
   Location from, to;
   // Up to its surface: a torch sits on a wall, its middle can be behind it.
   const float part = AimClamp(1.0f - (g_body[index].r + 0.3f) / fit->dist, 0.1f, 1.0f);
   mx_mk_vec(&eye, w->eye[0], w->eye[1], w->eye[2]);
   mx_mk_vec(&end, w->eye[0] + (fit->p[0] - w->eye[0]) * part,
             w->eye[1] + (fit->p[1] - w->eye[1]) * part,
             w->eye[2] + (fit->p[2] - w->eye[2]) * part);
   MakeLocationFromVector(&from, &eye);
   MakeLocationFromVector(&to, &end);
   o->seen = CellFromLoc(&from) != CELL_INVALID && AISightCast(&from, &to);
   o->when = now ? now : 1;
   return o->seen;
}

// Does the arc reach the body without touching a wall?
static BOOL ArcIsFree(const sAimArrow *q, const sAimFit *fit, float r)
{
   const float end = fit->t - (r + 0.5f) / q->speed;
   mxs_vector p;
   Location from, to, hit;

   if (end <= 0.0f)
      return TRUE;
   mx_mk_vec(&p, q->s[0], q->s[1], q->s[2]);
   MakeLocationFromVector(&from, &p);
   if (CellFromLoc(&from) == CELL_INVALID)
      return TRUE;
   for (int k = 1; k <= 8; k++)
   {
      const float t = end * k / 8.0f;
      mx_mk_vec(&p, q->s[0] + (fit->dir[0] * q->speed + q->w[0]) * t,
                q->s[1] + (fit->dir[1] * q->speed + q->w[1]) * t,
                q->s[2] + (fit->dir[2] * q->speed + q->w[2]) * t
                   - 0.5f * q->g * t * (t + q->step));
      MakeLocationFromVector(&to, &p);
      if (!PortalRaycast(&from, &to, &hit, FALSE))
         return FALSE;
      from = to;
      if (CellFromLoc(&from) == CELL_INVALID)
         return FALSE;
   }
   return TRUE;
}

///////////////////////////////////////////////////////////////////////////////
//
// Flight check (TEMP): follows a released arrow and logs how near it came to
// the point it was meant for, and how far it was from the calculated arc.
//

static struct
{
   ObjID     arrow;        // OBJ_NULL = nothing to follow
   ObjID     body;
   sAimArrow q;
   float     dir[3];
   float     p[3];
   float     t;            // when it should be there
   tSimTime  from;
   float     near2;        // least distance to p so far, squared
   float     nearAt;
   float     off;          // greatest distance from the arc before it arrives
   float     last[3];
   float     miss[3];      // last place seen, seen from p
} g_flight;

static void WatchStart(ObjID arrow, ObjID body, const sAimArrow *q, const sAimFit *fit,
                       const float *dir)
{
   g_flight.arrow = arrow;
   g_flight.body = body;
   g_flight.q = *q;
   for (int i = 0; i < 3; i++)
   {
      g_flight.dir[i] = dir[i];
      g_flight.p[i] = fit->p[i];
      g_flight.last[i] = q->s[i];
      g_flight.miss[i] = 0.0f;
   }
   g_flight.t = fit->t;
   g_flight.from = GetSimTime();
   g_flight.near2 = 1e9f;
   g_flight.nearAt = 0.0f;
   g_flight.off = 0.0f;
}

static void WatchFlight(void)
{
   if (g_flight.arrow == OBJ_NULL)
      return;

   AutoAppIPtr_(ObjectSystem, pObjSys);
   const float t = (GetSimTime() - g_flight.from) * 0.001f;
   const ObjPos *pos = pObjSys->Exists(g_flight.arrow) ? ObjPosGet(g_flight.arrow) : NULL;
   BOOL done = !pos || t > g_flight.t + 0.5f;

   if (pos && !done)
   {
      const sAimArrow *q = &g_flight.q;
      float x[3], way = 0.0f, near2 = 0.0f, off2 = 0.0f;
      Copy(x, &pos->loc.vec);
      // the nearest point of the way since the last frame
      float s[3], m[3];
      for (int i = 0; i < 3; i++)
      {
         s[i] = x[i] - g_flight.last[i];
         m[i] = g_flight.p[i] - g_flight.last[i];
         way += s[i] * s[i];
      }
      const float k = way > 0.0001f ? AimClamp(AimDot(m, s) / way, 0.0f, 1.0f) : 0.0f;
      for (int i = 0; i < 3; i++)
      {
         const float d = m[i] - s[i] * k;
         near2 += d * d;
         const float want = q->s[i] + (g_flight.dir[i] * q->speed + q->w[i]) * t
                            - (i == 2 ? 0.5f * q->g * t * (t + q->step) : 0.0f);
         off2 += (x[i] - want) * (x[i] - want);
         g_flight.last[i] = x[i];
         g_flight.miss[i] = x[i] - g_flight.p[i];
      }
      if (near2 < g_flight.near2)
      {
         g_flight.near2 = near2;
         g_flight.nearAt = t;
      }
      if (t < g_flight.t - 0.05f && off2 > g_flight.off * g_flight.off)
         g_flight.off = sqrtf(off2);
   }
   if (done)
   {
      printf("[aim] flight to %d: passed the point aimed at by %.2f ft at %.2f s (%.2f s "
             "expected), up to %.2f ft off the arc, last seen %.1f %.1f %.1f from it\n",
             g_flight.body, sqrtf(g_flight.near2), g_flight.nearAt, g_flight.t, g_flight.off,
             g_flight.miss[0], g_flight.miss[1], g_flight.miss[2]);
      g_flight.arrow = OBJ_NULL;
   }
}

///////////////////////////////////////////////////////////////////////////////

// Called every frame with the stick's rates (turns per second; right and down
// are positive). TRUE: the view is to turn by yaw (left) and pitch (up), in
// turns, and by nothing else.
EXTERN BOOL Ps2AimLook(int ms, float turn, float look, float *yaw, float *pitch)
{
   float power;
   sAimView w;
   sAimFit fit;
   int best = -1;

   if (!g_tuneRead)
      ReadTune();
   WatchFlight();
   const float dt = AimClamp(ms * 0.001f, 0.001f, 0.1f);
   const BOOL aiming = BowIsAiming(&power) && !InvUIRadialActive();

   if (aiming)
   {
      const ObjID arrow = BowArrow();
      if (arrow != OBJ_NULL)
      {
         AutoAppIPtr_(TraitManager, pTraitMan);
         const ObjID arch = pTraitMan->GetArchetype(arrow);
         const tSimTime now = GetSimTime();
         if (!g_aiming)
         {
            // Looked up again now and then: another level may be loaded.
            if (now < g_kindAt || now - g_kindAt > 10000)
               g_kindOf = OBJ_NULL;
            g_chosen = 0;
         }
         if (arch != g_kindOf)
         {
            ReadArrow(arrow);
            g_kindOf = arch;
            g_kindAt = now;
            g_chosen = 0;
         }
         g_aiming = TRUE;
      }
      ReadView(&w);
      if (g_aiming && g_kind && g_tune.strength > 0.0f)
      {
         const tSimTime now = GetSimTime();
         if (!g_chosen || now - g_chosen >= AIM_LOOK_MS)
         {
            Choose(&w);
            g_chosen = now ? now : 1;
         }
         Track();
         if (g_bodies)
         {
            sAimArrow q;
            ReadShot(&w, 1.0f, &q);
            best = AimPick(&g_state, &w, g_body, g_bodies, &q, &g_tune, AIM_NEAR_OUT,
                           See, &w, &fit);
         }
      }
      else
         g_bodies = 0;
   }
   else
   {
      g_aiming = FALSE;
      g_bodies = 0;
      if (g_state.blend <= 0.0f)
      {
         g_step = dt;
         return FALSE;
      }
      w.zoom = PlayerCamera()->zoom;
   }

   AimTurn(&g_state, &w, best >= 0 ? &g_body[best] : NULL, best >= 0 ? &fit : NULL,
           aiming, dt, turn, look, GamepadLookFullRate(), &g_tune, yaw, pitch);
   g_step = dt;
   return TRUE;
}

// The arrow is about to leave with the direction it has on the bow.
EXTERN void Ps2AimRelease(ObjID arrow, float power)
{
   sAimView w;
   sAimArrow q;
   sAimFit fit;
   mxs_matrix mat;
   mxs_vector place;
   mxs_angvec ang;
   float dir[3];

   const ObjPos *pos = ObjPosGet(arrow);
   if (!pos || !g_aiming || !g_bodies || g_tune.strength <= 0.0f)
      return;
   place = pos->loc.vec;
   ang = pos->fac;
   mx_ang2mat(&mat, &ang);
   Copy(dir, &mat.vec[0]);

   ReadView(&w);
   ReadShot(&w, power, &q);
   const int i = AimPick(&g_state, &w, g_body, g_bodies, &q, &g_tune, AIM_SHOT_OUT,
                         See, &w, &fit);
   if (i < 0)
   {
      printf("[aim] free shot, power %.2f, %d in view\n", power, g_bodies);
      return;
   }
   const BOOL open = ArcIsFree(&q, &fit, g_body[i].r);
   float part = 0.0f, shake[3];
   for (int k = 0; k < 3; k++)
      shake[k] = IsBowWobbling() ? dir[k] - w.f[k] : 0.0f;
   if (open)
      part = AimRelease(&w, &fit, &g_tune, dir);
   if (part > 0.0f)
   {
      // Tired arms still spoil the shot.
      float len = 0.0f;
      for (int k = 0; k < 3; k++)
      {
         dir[k] += shake[k] * part;
         len += dir[k] * dir[k];
      }
      len = sqrtf(len);
      const float unit = 65536.0f / 6.2831853f;
      ang.ty = (mxs_ang)(int)(-asinf(AimClamp(dir[2] / len, -1.0f, 1.0f)) * unit);
      ang.tz = (mxs_ang)(int)(atan2f(dir[1], dir[0]) * unit);
      ObjPosUpdate(arrow, &place, &ang);
      for (int k = 0; k < 3; k++)
         dir[k] /= len;
   }
   WatchStart(arrow, g_body[i].id, &q, &fit, dir);
   printf("[aim] shot at %d: %.0f ft, power %.2f, off by %.1f deg, %s, turned %.0f%%, "
          "%.2f s, speed %.1f %.1f %.1f, arrow %.0f ft/s gravity %.1f\n",
          g_body[i].id, fit.dist, power, fit.e / AIM_DEG, open ? "free" : "blocked",
          part * 100.0f, fit.t, g_body[i].v[0], g_body[i].v[1], g_body[i].v[2],
          q.speed, q.g);
}
