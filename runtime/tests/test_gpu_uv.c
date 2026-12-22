#include "gpu_uv.h"
#include <math.h>
#include <stdio.h>
#include <string.h>

static int failures;
#define CHECK(c,m) do { if (!(c)) { fprintf(stderr,"FAIL: %s\n",m); ++failures; } } while(0)

/* Museum doorway packets captured from MediEvil II. Integer-rounded screen
 * derivatives classify only one half as a mirrored sprite. Shared world UVs
 * must stay identical on both halves, throughout camera settling. */
static void doorway(void) {
    const int x[4]={216,315,215,315}, y[4]={98,97,159,160};
    const int u[4]={95,49,95,49}, v[4]={151,151,197,197};
    const int triangles[2][3]={{0,1,2},{2,1,3}};
    for (int perturb=-1;perturb<=1;++perturb) {
        int saved_u[2][3],saved_v[2][3];
        for (int t=0;t<2;++t) {
            int xs[3],ys[3],us[3],vs[3],lim[4];
            float off[2];
            for (int i=0;i<3;++i) {
                int j=triangles[t][i];
                xs[i]=x[j];ys[i]=y[j]+(j==0?perturb:0);
                us[i]=u[j];vs[i]=v[j];
            }
            psx_uv_tri_center_sample(xs,ys,us,vs,1,off,lim);
            CHECK(off[0]==0 && off[1]==0,"world UVs get no compensation");
            for (int i=0;i<3;++i) {
                CHECK(us[i]==u[triangles[t][i]],"world U unchanged as camera rounds");
                CHECK(vs[i]==v[triangles[t][i]],"world V unchanged as camera rounds");
            }
            CHECK(lim[0]==49 && lim[2]==95,"world U atlas bounds include both ends");
            CHECK(lim[1]==151 && lim[3]==197,"world V atlas bounds include both ends");
            memcpy(saved_u[t],us,sizeof us);memcpy(saved_v[t],vs,sizeof vs);
        }
        CHECK(saved_u[0][1]==saved_u[1][1] && saved_u[0][2]==saved_u[1][0],
              "shared diagonal has identical U on both sides");
        CHECK(saved_v[0][1]==saved_v[1][1] && saved_v[0][2]==saved_v[1][0],
              "shared diagonal has identical V on both sides");
    }
}

/* The same doorway without perspective (a build with no PGXP): one half is
 * level on whole pixels, the other is not. The halves must stay together. */
static void doorway_affine(void) {
    const int x[4]={216,315,215,315}, y[4]={98,97,159,160};
    const int u[4]={95,49,95,49}, v[4]={151,151,197,197};
    const int triangles[2][3]={{0,1,2},{2,1,3}};
    for (int perturb=-1;perturb<=1;++perturb) {
        float off[2][2];
        for (int t=0;t<2;++t) {
            int xs[3],ys[3],us[3],vs[3],lim[4];
            for (int i=0;i<3;++i) {
                int j=triangles[t][i];
                xs[i]=x[j];ys[i]=y[j]+(j==0?perturb:0);
                us[i]=u[j];vs[i]=v[j];
            }
            psx_uv_tri_center_sample(xs,ys,us,vs,0,off[t],lim);
        }
        CHECK(fabsf(off[0][0]-off[1][0])<0.05f && fabsf(off[0][1]-off[1][1])<0.05f,
              "halves of a flat piece get the same compensation");
    }
}

static void sprites(void) {
    const int x[3]={0,8,0},y[3]={0,0,8};
    const int u[3]={8,0,8},v[3]={8,8,0};
    int lim[4]; float off[2];
    psx_uv_tri_center_sample(x,y,u,v,0,off,lim);
    CHECK(off[0]==1.0f && off[1]==1.0f,"unscaled mirrored sprite keeps the exact one-texel correction");
    CHECK(lim[0]==1 && lim[2]==8 && lim[1]==1 && lim[3]==8,
          "mirrored sprites exclude never-sampled texels");
    const int forward_u[3]={0,8,0},forward_v[3]={0,0,8};
    psx_uv_tri_center_sample(x,y,forward_u,forward_v,0,off,lim);
    CHECK(off[0]==0.0f && off[1]==0.0f,"unscaled forward sprite retains authored UVs");
    CHECK(lim[0]==0 && lim[2]==7 && lim[1]==0 && lim[3]==7,"forward sprites keep exclusive endpoints");
    const int sliver_x[3]={0,1,0},far_u[3]={0,255,0};
    psx_uv_tri_center_sample(sliver_x,y,far_u,forward_v,0,off,lim);
    CHECK(off[0]==0.0f,"a sliver's steep step is held to the authored range");
    const int line_x[3]={0,4,8},line_y[3]={0,0,0};
    psx_uv_tri_center_sample(line_x,line_y,forward_u,forward_v,0,off,lim);
    CHECK(off[0]==0.0f && off[1]==0.0f,"a triangle with no area gets none");
    int rect_u0=8,rect_u1=0,rect_v0=8,rect_v1=0;
    psx_uv_rect_mirror_offset(&rect_u0,&rect_v0,&rect_u1,&rect_v1);
    CHECK(rect_u0==9 && rect_u1==1 && rect_v0==9 && rect_v1==1,"rect sprite correction unchanged");
}

/* Against the PS1's own stepping: u is seeded half a texel in and read at the
 * pixel's top-left corner. A renderer above 1x covers the pixel with samples
 * around its middle. For textures no finer than the screen their mean must be
 * the PS1's value, whichever way the texture runs and however it is tilted. */
static void hardware_stepping(void) {
    double worst=0; int n=0;
    for (int flip=0;flip<2;++flip) for (int w=32;w<=128;w+=7) for (int tilt=-6;tilt<=6;++tilt) {
        const int xs[3]={20,20+w,20+tilt}, ys[3]={30,30+tilt,30+w};
        const int us[3]={flip?40:8,flip?8:40,flip?40:8}, vs[3]={10,10,42};
        const double x1=w,y1=tilt,x2=tilt,y2=w,area=x1*y2-x2*y1;
        const double d1=us[1]-us[0],d2=us[2]-us[0];
        const double ux=(d1*y2-d2*y1)/area,uy=(d2*x1-d1*x2)/area;
        if (fabs(ux+uy)>1.0) continue;
        float off[2]; int lim[4];
        psx_uv_tri_center_sample(xs,ys,us,vs,0,off,lim);
        const double px=5,py=5;
        const double psx=us[0]+ux*px+uy*py+0.5;
        const double ours=us[0]+ux*(px+0.5)+uy*(py+0.5)+off[0];
        if (fabs(psx-ours)>worst) worst=fabs(psx-ours);
        ++n;
    }
    CHECK(n>300,"stepping cases ran");
    CHECK(worst<1e-5,"pixel mean matches the PS1's seeded stepping");
}

static void wrapping(void) {
    const int u[3]={250,260,250},v[3]={10,10,20};int lim[4];
    psx_uv_tri_world_limits(u,v,lim);
    CHECK(lim[0]==0 && lim[2]==255,"world page wrapping remains unclamped");
    CHECK(lim[1]==10 && lim[3]==20,"other axis retains authored bounds");
}

int main(void) {
    doorway();doorway_affine();sprites();hardware_stepping();wrapping();
    if(failures)return 1;
    puts("ALL PASS");return 0;
}
