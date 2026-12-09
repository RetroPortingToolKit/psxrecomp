#include "presentation_scene.h"
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

static PsxPresentationPose identity(void) {
    PsxPresentationPose p={{0,0,0},{1,0,0,0},{1,1,1}};return p;
}
static PsxPresentationCamera camera(void) {
    PsxPresentationCamera c={0};c.pose=identity();
    c.focal_x=c.focal_y=256;c.center_x=192;c.center_y=120;c.near_z=1;return c;
}
static PsxPresentationObject object(uint64_t id,PsxPresentationVertex *v) {
    PsxPresentationObject o={0};o.identity=id;o.lifetime=1;o.topology=1;
    o.pose=identity();o.vertices=v;o.vertex_count=3;return o;
}
static PsxPresentationScene *scene(uint64_t epoch,uint64_t tick,
    PsxPresentationCamera *c) {
    PsxPresentationScene *s=psx_presentation_scene_create(4,12,2,32);assert(s);
    assert(psx_presentation_scene_begin(s,epoch,tick,c));
    unsigned char tex[]={1,2,3,4};uint32_t index=99;
    assert(psx_presentation_scene_resource(s,tex,sizeof tex,&index));assert(index==0);
    memset(tex,0,sizeof tex);return s;
}
static void close_to(double a,double b){assert(fabs(a-b)<1e-9);}
static void view_linear_tests(void) {
    PsxPresentationCamera a=camera(),b=camera(),sampled;
    b.flags=PSX_PRESENTATION_CAMERA_VIEW_LINEAR;
    const double lens[9]={2,.25,0,0,1,0,0,0,1};memcpy(b.view_linear,lens,sizeof lens);
    PsxPresentationScene *sa=scene(91,1,&a),*sb=scene(91,2,&b);
    PsxPresentationVertex v[3]={{{1,2,10},{0,0},0},{{2,2,10},{0,0},0},{{1,3,10},{0,0},0}};
    PsxPresentationObject o=object(1,v);
    assert(psx_presentation_scene_append(sa,&o));assert(psx_presentation_scene_append(sb,&o));
    o.identity=2;o.flags=PSX_PRESENTATION_NATIVE;
    assert(psx_presentation_scene_append(sa,&o));assert(psx_presentation_scene_append(sb,&o));
    assert(psx_presentation_scene_seal(sa));assert(psx_presentation_scene_seal(sb));
    PsxPresentationSample result[6];
    assert(psx_presentation_scene_sample(sa,sb,0,&sampled,result,6));close_to(result[0].view[0],1);
    assert(psx_presentation_scene_sample(sa,sb,1,&sampled,result,6));close_to(result[0].view[0],2.5);
    assert(psx_presentation_scene_sample(sa,sb,.5,&sampled,result,6));close_to(result[0].view[0],1.75);
    for(unsigned k=0;k<3;++k){close_to(result[0].view[k],result[3].view[k]);close_to(sampled.pose.scale[k],1);}
    close_to(v[0].position[0],1); /* native calibration never deforms source vertices */
    PsxPresentationScene *bad=psx_presentation_scene_create(1,3,1,4);assert(bad);
    b.view_linear[0]=NAN;assert(!psx_presentation_scene_begin(bad,91,3,&b));
    memcpy(b.view_linear,lens,sizeof lens);b.view_linear[0]=0;
    assert(!psx_presentation_scene_begin(bad,91,3,&b));
    b.view_linear[0]=-1;assert(!psx_presentation_scene_begin(bad,91,3,&b));
    memcpy(b.view_linear,lens,sizeof lens);b.flags=2;
    assert(!psx_presentation_scene_begin(bad,91,3,&b));
    b.flags=PSX_PRESENTATION_CAMERA_VIEW_LINEAR;memset(b.view_linear,0,sizeof b.view_linear);
    b.view_linear[0]=b.view_linear[4]=-1;b.view_linear[8]=1;
    PsxPresentationScene *flip=scene(91,3,&b);assert(psx_presentation_scene_append(flip,&o));
    assert(psx_presentation_scene_seal(flip));
    assert(!psx_presentation_scene_sample(sa,flip,.5,&sampled,result,6)); /* singular intermediate lens refuses */
    psx_presentation_scene_destroy(sa);psx_presentation_scene_destroy(sb);
    psx_presentation_scene_destroy(bad);psx_presentation_scene_destroy(flip);
}
int main(void) {
    view_linear_tests();
    const double matrix[9]={0,0,2,0,3,0,-4,0,0},translation[3]={10,20,30},point[3]={1,2,3};
    PsxPresentationPose converted;double transformed[3],original[3];
    assert(psx_presentation_pose_from_matrix(&converted,matrix,translation,0));
    assert(psx_presentation_pose_point(&converted,point,0,transformed));
    close_to(transformed[0],16);close_to(transformed[1],26);close_to(transformed[2],26);
    assert(psx_presentation_pose_point(&converted,transformed,1,original));
    for(unsigned i=0;i<3;++i)close_to(original[i],point[i]);
    assert(!psx_presentation_pose_from_matrix(&converted,matrix,translation,1));
    const double reflection[9]={-2,0,0,0,3,0,0,0,4};
    assert(psx_presentation_pose_from_matrix(&converted,reflection,translation,0));
    assert(psx_presentation_pose_point(&converted,point,0,transformed));
    close_to(transformed[0],8);close_to(transformed[1],26);close_to(transformed[2],42);
    assert(psx_presentation_pose_point(&converted,transformed,1,original));
    for(unsigned i=0;i<3;++i)close_to(original[i],point[i]);
    const double rotation[9]={0,0,1,0,1,0,-1,0,0};
    assert(psx_presentation_pose_from_matrix(&converted,rotation,translation,1));
    assert(psx_presentation_pose_point(&converted,point,0,transformed));
    assert(psx_presentation_pose_point(&converted,transformed,1,original));
    for(unsigned i=0;i<3;++i)close_to(original[i],point[i]);
    const double shear[9]={1,.1,0,0,1,0,0,0,1},singular[9]={1,0,0,0,0,0,0,0,1};
    assert(!psx_presentation_pose_from_matrix(&converted,shear,translation,0));
    assert(!psx_presentation_pose_from_matrix(&converted,singular,translation,0));
    const double rounded[9]={1,1.0/4096,0,-1.0/4096,1,0,0,0,1};
    assert(psx_presentation_pose_from_matrix(&converted,rounded,translation,1));
    /* Original Ape camera after removing the separately authored Y lens.
     * Its integer normalization leaves up to ~14 Q12 units of length error,
     * while the rotation axes remain orthogonal. Keep unit camera scale. */
    const double ape_camera[9]={4107./4096,0,0,0,2893./3040,-941./3040,
        0,1263./4096,3909./4096};
    assert(psx_presentation_pose_from_matrix(&converted,ape_camera,translation,1));
    for(unsigned k=0;k<3;++k)close_to(converted.scale[k],1);
    for(unsigned i=0;i<3;++i)close_to(converted.scale[i],1);
    double phase=-1;
    /* Native 30 Hz endpoints with a 60 Hz midpoint: only generate when the
     * next scene is available early enough; never delay the native timeline. */
    assert(psx_presentation_phase(1000,34000,17000,17500,&phase));close_to(phase,.5);
    assert(!psx_presentation_phase(1000,34000,18000,17500,&phase));
    assert(psx_presentation_phase(1000,34000,40000,40000,&phase));close_to(phase,1);
    assert(!psx_presentation_phase(34000,1000,0,17500,&phase));
    assert(!psx_presentation_phase(1000,34000,0,500,&phase));
    assert(psx_presentation_phase(UINT64_MAX-100,UINT64_MAX,0,UINT64_MAX-50,&phase));
    PsxPresentationSlot slot;
    assert(!psx_presentation_extra_slot(1000000,17666667,16666667,1,&slot));
    assert(psx_presentation_extra_slot(1000000,17666666,8333333,1,&slot));
    close_to(slot.alpha, .75);
    assert(slot.target_ns == 9333333 && slot.expires_ns < 17666667);
    assert(psx_presentation_extra_slot(1000000,17666667,6944444,1,&slot));
    assert(!psx_presentation_extra_slot(1000000,17666667,6944444,2,&slot));
    assert(psx_presentation_extra_slot(1000000,17666667,4166667,2,&slot));
    assert(!psx_presentation_extra_slot(1000000,17666667,1,0,&slot));
    assert(!psx_presentation_extra_slot(17666667,1000000,8333333,1,&slot));
    assert(!psx_presentation_grid_slot(1000,1000,10,1,&slot));
    assert(!psx_presentation_grid_slot(0,1000,0,1,&slot));
    assert(!psx_presentation_grid_slot(0,1000,10,0,&slot));
    assert(!psx_presentation_grid_slot(0,1000,10,1,NULL));
    /* Non-divisor targets keep one grid across native windows. Restarting
     * the interval per window instead would turn 144 into 120 and 165 into
     * 180. Count the analytically scheduled optional images, not wall time. */
    const unsigned rates[] = {60,120,144,165,180,240,360};
    for (unsigned rate = 0; rate < sizeof(rates)/sizeof(rates[0]); ++rate) {
        const uint64_t interval = UINT64_C(1000000000) / rates[rate];
        unsigned optional = 0;
        uint64_t previous = 0;
        for (unsigned frame = 0; frame < 60; ++frame) {
            const uint64_t midpoint = (uint64_t)frame * UINT64_C(1000000000) / 60;
            const uint64_t native = (uint64_t)(frame + 1) * UINT64_C(1000000000) / 60;
            for (unsigned index = 1;
                 psx_presentation_grid_slot(midpoint,native,interval,index,&slot); ++index) {
                assert(slot.target_ns >= midpoint + interval/2);
                assert(slot.target_ns < native - interval/2);
                assert(slot.target_ns % interval == 0);
                assert(slot.target_ns > previous && slot.expires_ns < native);
                assert(slot.alpha > .5 && slot.alpha < 1.0);
                previous = slot.target_ns;
                ++optional;
            }
        }
        assert(optional == rates[rate] - 60);
    }
    assert(psx_presentation_grid_slot(UINT64_MAX-40,UINT64_MAX,10,1,&slot));
    assert(slot.target_ns == UINT64_MAX-35 && slot.expires_ns < UINT64_MAX);
    assert(!psx_presentation_grid_slot(UINT64_MAX-40,UINT64_MAX,10,4,&slot));
    close_to(phase,.5);
    PsxPresentationCamera c=camera(),sample_camera;
    PsxPresentationCamera empty_camera=c;empty_camera.pose.position[0]=20;
    PsxPresentationScene *empty_a=scene(5,1,&c),*empty_b=scene(5,2,&empty_camera);
    assert(psx_presentation_scene_seal(empty_a) && psx_presentation_scene_seal(empty_b));
    PsxPresentationSample empty_result[1];
    assert(psx_presentation_scene_sample(empty_a,empty_b,.5,&sample_camera,empty_result,1));
    close_to(sample_camera.pose.position[0],10);assert(psx_presentation_scene_vertices(empty_b)==0);
    psx_presentation_scene_destroy(empty_a);psx_presentation_scene_destroy(empty_b);
    PsxPresentationVertex vertices[3]={{{1,0,10},{0,0},0xffffffff},
        {{0,1,10},{1,0},0xffffffff},{{0,0,10},{0,1},0xffffffff}};
    PsxPresentationSample result[12];
    PsxPresentationScene *a=scene(1,10,&c),*b=scene(1,12,&c);
    PsxPresentationObject o=object(100,vertices),other=object(200,vertices);
    other.pose.position[0]=100;
    assert(psx_presentation_scene_append(a,&o));
    assert(psx_presentation_scene_append(a,&other));assert(psx_presentation_scene_seal(a));
    /* Reverse draw order. The animation, translation and camera each move. */
    other.pose.position[0]=120;assert(psx_presentation_scene_append(b,&other));
    o.pose.position[0]=10;vertices[0].position[1]=4;
    assert(psx_presentation_scene_append(b,&o));assert(psx_presentation_scene_seal(b));
    vertices[0].position[0]=999; /* must not mutate either sealed snapshot */
    size_t size=0;const unsigned char *tex=psx_presentation_scene_resource_data(b,0,&size);
    assert(tex && size==4 && tex[0]==1 && tex[3]==4);
    assert(psx_presentation_scene_vertices(b)==6);
    assert(psx_presentation_scene_sample(a,b,.5,&sample_camera,result,12));
    assert(result[0].identity==200 && result[3].identity==100);
    close_to(result[0].view[0],111);close_to(result[3].view[0],6);
    close_to(result[3].view[1],2);assert(result[3].interpolated);
    assert(psx_presentation_scene_sample(a,b,0,&sample_camera,result,12));
    close_to(result[3].view[0],1);close_to(result[3].view[1],0);
    assert(psx_presentation_scene_sample(a,b,1,&sample_camera,result,12));
    close_to(result[3].view[0],11);close_to(result[3].view[1],4);
    assert(!psx_presentation_scene_sample(a,b,NAN,&sample_camera,result,12));
    assert(!psx_presentation_scene_sample(a,b,-.1,&sample_camera,result,12));
    assert(!psx_presentation_scene_sample(a,b,1.1,&sample_camera,result,12));
    assert(!psx_presentation_scene_sample(a,b,.5,&sample_camera,result,5));
    /* Recycled object address with a new lifetime must not pair. */
    PsxPresentationScene *d=scene(1,14,&c);o.lifetime=2;
    assert(psx_presentation_scene_append(d,&o));assert(psx_presentation_scene_seal(d));
    assert(psx_presentation_scene_sample(b,d,.5,&sample_camera,result,12));
    assert(!result[0].interpolated);close_to(result[0].view[0],1009);
    /* Camera-to-world transforms are inverted for view coordinates. */
    PsxPresentationCamera moving=c;moving.pose.position[0]=20;
    PsxPresentationScene *e=scene(1,16,&moving);
    o.lifetime=1;o.pose.position[0]=0;vertices[0].position[0]=1;
    assert(psx_presentation_scene_append(e,&o));assert(psx_presentation_scene_seal(e));
    assert(psx_presentation_scene_sample(a,e,.5,&sample_camera,result,12));
    close_to(sample_camera.pose.position[0],10);close_to(result[0].view[0],-9);
    /* Epoch reset/camera cut must not mix either the camera or the object. */
    PsxPresentationScene *cut=scene(2,18,&moving);
    assert(psx_presentation_scene_append(cut,&o));assert(psx_presentation_scene_seal(cut));
    assert(psx_presentation_scene_sample(a,cut,.5,&sample_camera,result,12));
    close_to(result[0].view[0],-19);assert(!result[0].interpolated);
    /* Rotation halfway from 0 to 180 degrees must keep the radius. */
    PsxPresentationScene *r=scene(1,20,&c);
    o.pose.rotation[0]=0;o.pose.rotation[3]=1;
    assert(psx_presentation_scene_append(r,&o));assert(psx_presentation_scene_seal(r));
    assert(psx_presentation_scene_sample(a,r,.5,&sample_camera,result,12));
    /* Vertex animation also contributes two units along local Y. */
    close_to(result[0].view[0],-2);close_to(result[0].view[1],1);
    close_to(result[0].view[2],10);
    /* Antipodal quaternions represent the same rotation. */
    PsxPresentationScene *anti=scene(1,21,&c);
    o.pose.rotation[0]=-1;o.pose.rotation[3]=0;
    assert(psx_presentation_scene_append(anti,&o));assert(psx_presentation_scene_seal(anti));
    assert(psx_presentation_scene_sample(a,anti,.5,&sample_camera,result,12));
    close_to(result[0].view[0],1);
    /* Mirrored meshes are supported; changing handedness cuts instead of
     * collapsing the mesh through zero scale halfway through an interval. */
    PsxPresentationScene *mirror=scene(1,22,&c);
    o.pose=identity();o.pose.scale[0]=-1;
    assert(psx_presentation_scene_append(mirror,&o));assert(psx_presentation_scene_seal(mirror));
    assert(psx_presentation_scene_sample(a,mirror,.5,&sample_camera,result,12));
    assert(!result[0].interpolated);close_to(result[0].view[0],-1);
    assert(psx_presentation_scene_sample(mirror,mirror,1,&sample_camera,result,12));
    close_to(result[0].view[0],-1);
    /* Duplicate identity poisons the whole frame rather than mispairing. */
    PsxPresentationScene *bad=scene(1,22,&c);
    assert(psx_presentation_scene_append(bad,&o));
    assert(!psx_presentation_scene_append(bad,&o));assert(!psx_presentation_scene_seal(bad));
    assert(!psx_presentation_scene_sample(a,bad,.5,&sample_camera,result,12));
    /* Bounds, invalid transforms, invalid cameras and immutable sealing. */
    assert(!psx_presentation_scene_append(b,&o));
    assert(psx_presentation_scene_begin(bad,1,23,&c));
    o.pose.rotation[0]=0;
    assert(!psx_presentation_scene_append(bad,&o));assert(!psx_presentation_scene_seal(bad));
    assert(psx_presentation_scene_begin(bad,1,24,&c));
    unsigned char bytes[33]={0};uint32_t ix;
    assert(!psx_presentation_scene_resource(bad,bytes,sizeof bytes,&ix));
    assert(!psx_presentation_scene_seal(bad));
    moving.pose.position[0]=NAN;
    assert(!psx_presentation_scene_begin(bad,1,25,&moving));
    psx_presentation_scene_destroy(a);psx_presentation_scene_destroy(b);
    psx_presentation_scene_destroy(d);psx_presentation_scene_destroy(e);
    psx_presentation_scene_destroy(cut);psx_presentation_scene_destroy(r);
    psx_presentation_scene_destroy(anti);psx_presentation_scene_destroy(bad);
    psx_presentation_scene_destroy(mirror);
    puts("presentation_scene: geometry, identity, resources, cuts and bounds PASS");return 0;
}
