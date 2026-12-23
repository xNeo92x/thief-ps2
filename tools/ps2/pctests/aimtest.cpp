// PC test of src/dark/ps2aim.h: the solver against stepped physics, and a
// simple model of a person with a stick, with and without the assist.
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <random>
#include "ps2aim.h"
static std::mt19937 rng(1);
static float U(float a, float b) { return std::uniform_real_distribution<float>(a, b)(rng); }
static float N(float s) { return std::normal_distribution<float>(0, s)(rng); }
static float SegDist(const float *p, const float *a, const float *b)
{  float n[3], m[3]; for (int i=0;i<3;i++){n[i]=b[i]-a[i]; m[i]=p[i]-a[i];}
   float nn=AimDot(n,n), k= nn>1e-6f?AimClamp(AimDot(m,n)/nn,0,1):0; float d[3]; for(int i=0;i<3;i++) d[i]=m[i]-n[i]*k; return sqrtf(AimDot(d,d)); }
// arrow flies in steps; the smallest distance to the (moving) body's middle line
static float Fly(const float *s, const float *dir, float speed, float g, const float *w, sAimBody b, float dtlo, float dthi, float floorz)
{
   float p[3], v[3]; for (int i=0;i<3;i++){p[i]=s[i]; v[i]=dir[i]*speed+w[i];}
   float best=1e9f;
   for (float t=0;t<4.3f;) {
      float dt=U(dtlo,dthi); t+=dt; v[2]-=g*dt;
      float o[3]; memcpy(o,p,sizeof o);
      for (int i=0;i<3;i++) p[i]+=v[i]*dt;
      for (int k=1;k<=8;k++) { float f=k/8.0f, q[3], a[3], c[3];
         for (int i=0;i<3;i++){ q[i]=o[i]+(p[i]-o[i])*f; a[i]=b.a[i]+b.v[i]*dt*f; c[i]=b.b[i]+b.v[i]*dt*f; }
         float d=SegDist(q,a,c); if (d<best) best=d; }
      for (int i=0;i<3;i++){ b.a[i]+=b.v[i]*dt; b.b[i]+=b.v[i]*dt; }
      if (p[2]<floorz) break;
   }
   return best;
}
static void Basis(sAimView &w, float yaw, float pitch)
{  float cy=cosf(yaw), sy=sinf(yaw), cp=cosf(pitch), sp=sinf(pitch);
   w.f[0]=cp*cy; w.f[1]=cp*sy; w.f[2]=sp; w.l[0]=-sy; w.l[1]=cy; w.l[2]=0; w.u[0]=-sp*cy; w.u[1]=-sp*sy; w.u[2]=cp; }
int main(int c, char **v)
{
   // 1. the solver
   int hit=0, none=0, bad=0; float worst=0;
   for (int n=0;n<200000;n++) {
      sAimArrow q; for(int i=0;i<3;i++){q.s[i]=U(-1,1); q.w[i]=i<2?U(-8,8):U(-2,2);} q.s[2]+=6;
      q.speed=U(24,60); q.g=(n%3)?21.12f:0; q.step=0.022f;
      float r=U(5,130), a=U(-3.14f,3.14f); float p[3]={r*cosf(a),r*sinf(a),U(-20,30)}, m[3]={U(-9,9),U(-9,9),U(-1,1)}, dir[3];
      float t=AimSolve(&q,p,m,dir); if (t<0){none++; continue;}
      sAimBody b; b.id=1; b.r=0; for(int i=0;i<3;i++){b.a[i]=b.b[i]=p[i]; b.v[i]=m[i];}
      float d=Fly(q.s,dir,q.speed,q.g,q.w,b,0.022f,0.022f,-1e9f); hit++; if (d>worst) worst=d; if (d>0.5f) bad++;
   }
   printf("solver: %d solved, %d out of reach, worst miss %.3f ft, over 0.5 ft: %d\n",hit,none,worst,bad);
   // 2. a person with a stick. Column: normal stick/no help, by feel; finer stick only; assist aimed straight; assist by feel
   struct { const char *name; float strength; int fine; int feel; } modes[]={
      {"as before, by feel",0,0,1},{"finer stick only",0,1,1},{"assist, aimed straight",1,1,0},{"assist, by feel",1,1,1},{"assist 0.5, straight",0.5f,1,0}};
   struct { const char *name; float dlo,dhi,sp,r; } tg[]={{"guard standing 20-60 ft",20,60,0,1},{"guard walking 20-60 ft",20,60,5,1},{"guard running 20-60 ft",20,60,11,1},{"guard standing 60-100 ft",60,100,0,1},{"small target 55 ft",50,60,0,0.75f}};
   for (auto &T:tg) { printf("%-26s",T.name);
      for (auto &M:modes) { int ok=0, tot=4000; double osc=0;
         for (int n=0;n<tot;n++) {
            float r=U(T.dlo,T.dhi), a=U(-0.4f,0.4f); sAimBody b; b.id=7; b.r=T.r;
            float x=r*cosf(a), y=r*sinf(a), fl=0, dirm=U(0,6.283f);
            bool man=T.r==1; b.a[0]=b.b[0]=x; b.a[1]=b.b[1]=y; b.a[2]=man?fl+3.3f:6; b.b[2]=man?fl+5.0f:6;
            b.v[0]=T.sp*cosf(dirm); b.v[1]=T.sp*sinf(dirm); b.v[2]=0;
            sAimView w; memset(&w,0,sizeof w); w.eye[2]=6; w.zoom=1; float yaw=0,pitch=0; Basis(w,yaw,pitch);
            sAimTune k={M.strength,1}; sAimState st; memset(&st,0,sizeof st);
            float le=1+N(0.35f), de=1+N(0.30f);         // how well lead and drop are judged
            float t=0, ex[32]={0}, ey[32]={0}; int f=0; float stop=U(1.3f,2.0f); sAimArrow q; sAimFit fit; int have=0;
            float hx=0,hy=0;
            for (;;) {
               float dt=U(0.017f,0.025f); t+=dt; f++;
               for(int i=0;i<3;i++){ b.a[i]+=b.v[i]*dt; b.b[i]+=b.v[i]*dt; }
               Basis(w,yaw,pitch);
               for(int i=0;i<3;i++) q.s[i]=w.eye[i]+w.f[i]*1.5f-w.l[i]*0.35f-w.u[i]*0.3f; q.w[0]=q.w[1]=q.w[2]=0; q.speed=60*AimClamp(t,0.4f,1); q.g=21.12f; q.step=0.021f;
               // what the person aims at
               float mid[3]; for(int i=0;i<3;i++) mid[i]=0.5f*(b.a[i]+b.b[i]);
               float aimd[3];
               if (M.feel) { sAimArrow q1=q; q1.speed=60; float dd[3]; float tt=AimSolve(&q1,mid,b.v,dd); if(tt<0){tt=1;}
                  for(int i=0;i<3;i++) aimd[i]=mid[i]+b.v[i]*tt*le-w.eye[i]; aimd[2]+=0.5f*21.12f*tt*tt*de; }
               else for(int i=0;i<3;i++) aimd[i]=mid[i]-w.eye[i];
               float dep=AimDot(aimd,w.f); ex[f&31]=AimDot(aimd,w.l)/dep; ey[f&31]=AimDot(aimd,w.u)/dep;
               int lag=9; float px=f>lag?ex[(f-lag)&31]:0, py=f>lag?ey[(f-lag)&31]:0;
               px+=N(0.0025f); py+=N(0.0025f);
               if (t>stop && (sqrtf(px*px+py*py)<0.02f || t>4.5f)) break;
               // wished rate (turns/s) and the deflection for it
               float rx=-px*3.2f/6.2832f, ry=-py*3.2f/6.2832f, rm=sqrtf(rx*rx+ry*ry), full=1.0f;
               float gain=M.fine?0.30f:1.0f, ex2=M.fine?1.35f*1.35f:1.35f;
               float def=powf(AimClamp(rm/gain,0,1),1/ex2); float s0=def>0.02f?0.14f+0.86f*def:0;
               float sx=rm>1e-5f?rx/rm*s0:0, sy=rm>1e-5f?ry/rm*s0:0;
               hx+=(sx+N(0.05f)-hx)*0.5f; hy+=(sy+N(0.05f)-hy)*0.5f;      // the thumb is slow and shaky
               float qx=roundf(hx*127)/127, qy=roundf(hy*127)/127, qm=sqrtf(qx*qx+qy*qy);
               float turn=0,look=0; if (qm>0.14f){ float sc=powf(AimClamp((qm-0.14f)/0.86f,0,1),1.35f)/qm; turn=qx*sc; look=qy*sc; }
               float dy,dp; have=0;
               if (M.fine) { int i=AimPick(&st,&w,&b,1,&q,&k,AIM_NEAR_OUT,0,0,&fit); have=i>=0;
                  AimTurn(&st,&w,have?&b:0,have?&fit:0,1,dt,turn,look,full,&k,&dy,&dp); }
               else { dy=-turn*dt; dp=-look*dt; }
               yaw+=dy*6.2832f; pitch+=dp*6.2832f;
            }
            float d[3]; memcpy(d,w.f,sizeof d);
            if (M.strength>0) { int i=AimPick(&st,&w,&b,1,&q,&k,AIM_SHOT_OUT,0,0,&fit); if (i>=0) AimRelease(&w,&fit,&k,d); }
            float wz[3]={0,0,0}; float miss=Fly(q.s,d,q.speed,q.g,wz,b,0.017f,0.025f,0);
            if (miss<=b.r) ok++; osc+=t;
         }
         printf(" | %s %3.0f%% (%.1fs)",M.name,100.0*ok/tot,osc/tot);
      }
      printf("\n");
   }
   return bad != 0;
}
