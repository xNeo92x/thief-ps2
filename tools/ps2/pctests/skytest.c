// PC test of src/portal/ps2sky.h: exactly one face has to cover every point of
// the screen, and u/v have to follow the ray from the eye through the point.
#include <stdio.h>
#include <stdlib.h>
#include <math.h>
#include <string.h>
#include "ps2sky.h"

// portbg.c: anchor, texture vectors and base of each face (independent of the table)
#define D 1200.0
#define BG_UV (D*2.0+0.02)
static const double vp[8][3]={{D,D,D},{-D,D,D},{-D,-D,D},{D,-D,D},{D,D,-D},{-D,D,-D},{-D,-D,-D},{D,-D,-D}};
static const int vl[24]={0,1,2,3, 7,6,5,4, 1,0,4,5, 2,1,5,6, 3,2,6,7, 0,3,7,4};
static const double tu[6][3]={{BG_UV,0,0},{BG_UV,0,0},{BG_UV,0,0},{0,BG_UV,0},{-BG_UV,0,0},{0,-BG_UV,0}};
static const double tv[6][3]={{0,BG_UV,0},{0,-BG_UV,0},{0,0,-BG_UV},{0,0,-BG_UV},{0,0,-BG_UV},{0,0,-BG_UV}};
static const double base[6]={1,0,0,0,0,0};
static double rnd(void){return rand()/(double)RAND_MAX;}

int main(int argc,char**argv)
{
   int views=argc>1?atoi(argv[1]):20000, v, bad=0, uncovered=0, dbl=0, maxn=0;
   long points=0; double maxerr=0, maxedge=0;
   int hist[12]={0};
   srand(argc>2?atoi(argv[2]):1);
   for(v=0;v<views;++v){
      // random rotation, sometimes exactly along the axes
      double h=rnd()*2*M_PI,p=(rnd()-0.5)*M_PI,b=(rnd()-0.5)*0.4;
      if(v%5==0) h=(rand()%8)*M_PI/4;
      if(v%7==0) p=(rand()%5-2)*M_PI/4;
      if(v%3==0) b=0;
      double ch=cos(h),sh=sin(h),cp=cos(p),sp=sin(p),cb=cos(b),sb=sin(b);
      // camera: forward f, right r, down d
      double f[3]={cp*ch,cp*sh,sp}, r0[3]={sh,-ch,0}, d0[3]={f[1]*r0[2]-f[2]*r0[1],f[2]*r0[0]-f[0]*r0[2],f[0]*r0[1]-f[1]*r0[0]};
      double r[3],dn[3]; int i,k;
      for(i=0;i<3;++i){ r[i]=cb*r0[i]+sb*d0[i]; dn[i]=-sb*r0[i]+cb*d0[i]; }
      double sx=65536.0*320, sy=65536.0*240*4/3;  // projection: x*65536*half width
      double zoom=0.8+rnd()*0.8;
      sx*=zoom; sy*=zoom;
      float cam[12];
      for(i=0;i<3;++i){ cam[3*i]=(float)(sx*r[i]); cam[3*i+1]=(float)(sy*dn[i]); cam[3*i+2]=(float)f[i]; }
      cam[9]=cam[10]=cam[11]=0;
      double xclip=65536.0*320, yclip=65536.0*240;
      sPs2SkyVert o[6][PS2_SKY_MAXV]; int n[6];
      for(k=0;k<6;++k){ n[k]=ps2_sky_face(k,cam,(float)(xclip*1.01),(float)(yclip*1.01),o[k]); if(n[k]>maxn)maxn=n[k]; hist[n[k]]++; }
      for(i=0;i<40;++i){
         double px=(rnd()*2-1)*320*65536, py=(rnd()*2-1)*240*65536;   // screen point relative to the centre
         if(i<4){ px=(i&1?1:-1)*320*65536.0; py=(i&2?1:-1)*240*65536.0; }  // corners
         double dir[3]; int j; double best=0; int face=-1;
         for(j=0;j<3;++j) dir[j]=f[j]+r[j]*px/sx+dn[j]*py/sy;
         // the face expected here
         double ax=fabs(dir[0]),ay=fabs(dir[1]),az=fabs(dir[2]);
         double m=ax>ay?(ax>az?ax:az):(ay>az?ay:az), second=ax+ay+az-m-(ax<ay?(ax<az?ax:az):(ay<az?ay:az));
         if(az==m) face=dir[2]>0?0:1; else if(ay==m) face=dir[1]>0?2:4; else face=dir[0]>0?5:3;
         int nearEdge=(m-second)/m<1e-4;
         double hit[3]; for(j=0;j<3;++j) hit[j]=dir[j]/m*D;
         const double*an=vp[vl[face*4]]; double eu=base[face],ev=base[face];
         for(j=0;j<3;++j){ eu+=(hit[j]-an[j])*tu[face][j]/(BG_UV*BG_UV); ev+=(hit[j]-an[j])*tv[face][j]/(BG_UV*BG_UV); }
         if(face==1){eu+=1;ev+=1;}
         // coverage
         int cover=0;
         for(k=0;k<6;++k){
            int q,pos=0,neg=0;
            if(n[k]<3) continue;
            for(q=0;q<n[k];++q){
               sPs2SkyVert*A=&o[k][q],*B=&o[k][(q+1)%n[k]];
               double x0=A->x/(double)A->z,y0=A->y/(double)A->z,x1=B->x/(double)B->z,y1=B->y/(double)B->z;
               double c=(x1-x0)*(py-y0)-(y1-y0)*(px-x0);
               if(c>0)pos++; else if(c<0)neg++;
            }
            if(pos&&neg) continue;
            ++cover;
            if(k!=face){ if(!nearEdge){++bad; if(bad<10)printf("wrong face %d instead of %d\n",k,face);} continue; }
            // u, v from the polygon: triangle fan, perspective correct
            double got_u=-9,got_v=-9;
            for(q=1;q+1<n[k];++q){
               sPs2SkyVert*T[3]={&o[k][0],&o[k][q],&o[k][q+1]}; double X[3],Y[3],W[3],l[3],den;
               int t; for(t=0;t<3;++t){W[t]=1.0/T[t]->z;X[t]=T[t]->x*W[t];Y[t]=T[t]->y*W[t];}
               den=(Y[1]-Y[2])*(X[0]-X[2])+(X[2]-X[1])*(Y[0]-Y[2]);
               if(fabs(den)<1) continue;
               l[0]=((Y[1]-Y[2])*(px-X[2])+(X[2]-X[1])*(py-Y[2]))/den;
               l[1]=((Y[2]-Y[0])*(px-X[2])+(X[0]-X[2])*(py-Y[2]))/den;
               l[2]=1-l[0]-l[1];
               if(l[0]<-1e-6||l[1]<-1e-6||l[2]<-1e-6) continue;
               double wq=l[0]*W[0]+l[1]*W[1]+l[2]*W[2];
               got_u=(l[0]*W[0]*T[0]->u+l[1]*W[1]*T[1]->u+l[2]*W[2]*T[2]->u)/wq;
               got_v=(l[0]*W[0]*T[0]->v+l[1]*W[1]*T[1]->v+l[2]*W[2]*T[2]->v)/wq;
               break;
            }
            if(got_u<-5) continue;
            double e=fabs(got_u-eu),e2=fabs(got_v-ev); if(e2>e)e=e2;
            if(e>maxerr) maxerr=e;
            if(e>1e-3){++bad; if(bad<10)printf("u/v wrong: face %d %f %f instead of %f %f\n",k,got_u,got_v,eu,ev);}
         }
         ++points;
         if(cover==0){++uncovered; if(uncovered<10)printf("Loch bei %f %f, Ansicht %d, am Rand %d\n",px/65536,py/65536,v,nearEdge);}
         if(cover>1&&!nearEdge) ++dbl;
      }
   }
   printf("%d views, %ld points: %d wrong, %d uncovered, %d covered twice, largest u/v error %.6f, at most %d corners\n",views,points,bad,uncovered,dbl,maxerr,maxn);
   printf("corners per face:"); for(v=0;v<12;++v)printf(" %d:%d",v,hist[v]); printf("\n");
   return bad||uncovered||dbl;
}
