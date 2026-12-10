/* SPDX-License-Identifier: GPL-3.0-only
 * Native LCD regression coverage for the chime materials, pitch-dependent tube
 * lengths and the exact motion and impact samples shared with audio. */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../firmware/src/app/cherry_scene.c"

#define CHECK(x) do { if (!(x)) { fprintf(stderr,"%s:%d: %s\n",__FILE__,__LINE__,#x); exit(1); } } while (0)
enum { PIXELS = WIDTH * HEIGHT };
static uint16_t frame[PIXELS], comparison[PIXELS];
static uint32_t hashes[CHERRY_VOICES];

static unsigned different_pixels(void)
{
    unsigned count=0;
    for (unsigned i=0;i<PIXELS;++i) count+=frame[i]!=comparison[i];
    return count;
}

static void surfaces(CherrySnapshot *s)
{
    for (unsigned voice=0;voice<CHERRY_VOICES;++voice) {
        cherry_scene_draw(frame,s,voice);
        uint32_t hash=2166136261u;
        for (unsigned i=0;i<PIXELS;++i) hash=(hash^frame[i])*16777619u;
        for (unsigned j=0;j<voice;++j) CHECK(hashes[j]!=hash);
        hashes[voice]=hash;
        if (voice==0) memcpy(comparison,frame,sizeof frame);
        else CHECK(different_pixels()>4500);
    }
    cherry_scene_draw(frame,s,0);
    CHECK(!memcmp(frame,comparison,sizeof frame));
    cherry_scene_draw(frame,s,999);
    CHECK(!memcmp(frame,comparison,sizeof frame));
}

/* Both ends of each sling and all three overhead knots must sit in wood.
 * The three-unit clearance also accounts for the polygon's straight facets. */
static void crown_attachments(void)
{
    ChimePose rest={0};
    int tube_radius=(int)(CHIME_RING_RADIUS*CHIME_TUBE_RADIUS+.5f);
    for (unsigned i=0;i<CHIME_COUNT;++i) {
        World tie=chime_axis(&rest,i,CHIME_SUSPENSION_Y);
        for (unsigned side=0;side<2;++side) {
            unsigned tangent=i*65536u/CHIME_COUNT+16384u+side*32768u;
            World a=tube_support(tie,tube_radius,tangent);
            int distance_sq=a.x*a.x+a.z*a.z;
            CHECK(a.y==CHIME_SUSPENSION_Y);
            CHECK(distance_sq>(crown_radius-12)*(crown_radius-12));
            CHECK(distance_sq<(crown_radius+15)*(crown_radius+15));
        }
    }
    for (unsigned i=0;i<3;++i) {
        World a=upper_support(i);
        int distance_sq=a.x*a.x+a.z*a.z;
        CHECK(a.y==CHIME_SUSPENSION_Y+21);
        CHECK(distance_sq>(crown_radius-14)*(crown_radius-14));
        CHECK(distance_sq<(crown_radius+18)*(crown_radius+18));
    }
}

static void note_events(CherrySnapshot s, unsigned voice)
{
    for (unsigned i=0;i<CHIME_COUNT;++i) {
        /* Face this tube so the nearer tubes cannot hide the changed foot. */
        uint16_t turn=(uint16_t)(16384u-i*65536u/CHIME_COUNT-START_BEARING);
        s.now_ms=(uint32_t)((uint64_t)turn*ORBIT_MS/65536u);
        cherry_scene_draw(comparison,&s,voice);
        s.hit_ms[i]=s.now_ms;
        s.hit_strength[i]=110;
        cherry_scene_draw(frame,&s,voice);
        CHECK(different_pixels()>15);
        s.hit_strength[i]=0;
        s.motion.tube_x[i]=-.21f*chime_unit_z[i];
        s.motion.tube_z[i]= .21f*chime_unit_x[i];
        cherry_scene_draw(frame,&s,voice);
        CHECK(different_pixels()>90);
        ChimePose still={0};
        World fixed=chime_axis(&still,i,CHIME_SUSPENSION_Y);
        World swung=chime_axis(&s.motion,i,CHIME_SUSPENSION_Y);
        CHECK(fixed.x==swung.x && fixed.z==swung.z);
        World resting_tip=chime_axis(&still,i,chime_foot_y(s.chime_notes[i]));
        World tip=chime_axis(&s.motion,i,resting_tip.y);
        World center=chime_axis(&s.motion,i,CHIME_CLAPPER_Y);
        World resting_center=chime_axis(&still,i,CHIME_CLAPPER_Y);
        int tip_x=tip.x-resting_tip.x,tip_z=tip.z-resting_tip.z;
        int center_x=center.x-resting_center.x,center_z=center.z-resting_center.z;
        CHECK(tip_x*tip_x+tip_z*tip_z>center_x*center_x+center_z*center_z);
        s.motion.tube_x[i]=s.motion.tube_z[i]=0;
        unsigned old=s.chime_notes[i];
        s.chime_notes[i]=(old>60)?42:85;
        cherry_scene_draw(frame,&s,voice);
        CHECK(different_pixels()>60);
        s.chime_notes[i]=(uint8_t)old;
    }
    cherry_scene_draw(comparison,&s,voice);
    s.motion.clapper_x=.48f; s.motion.sail_x=.60f;
    cherry_scene_draw(frame,&s,voice);
    CHECK(different_pixels()>150);
}

static int projected_shaft(const ChimePose *pose,unsigned i,unsigned note)
{
    Screen head=screen_point(chime_axis(pose,i,chime_head_y(note)));
    Screen foot=screen_point(chime_axis(pose,i,chime_foot_y(note)));
    return ((foot.y+2)>>2)-((head.y+2)>>2);
}

static void tuned_geometry(void)
{
    const uint8_t d_major_69[CHIME_COUNT]={50,57,62,66,71,76};
    CherrySnapshot s={0};
    for (unsigned note=36;note<=108;++note) {
        int len=chime_tube_length(note),head=chime_head_y(note),foot=chime_foot_y(note);
        CHECK(note==36 || chime_tube_length(note-1)>len);
        CHECK(head-foot==len && CHIME_SUSPENSION_Y>head);
        CHECK(head-30>=CHIME_CLAPPER_Y && foot+35<=CHIME_CLAPPER_Y);
        CHECK(abs(1000*(head-chime_node_y(note))-224*len)<=500);
        if (note<=96) CHECK(len-chime_tube_length(note+12)>=20);
        for (unsigned i=0;i<CHIME_COUNT;++i) {
            World h=chime_axis(&s.motion,i,head),f=chime_axis(&s.motion,i,foot);
            CHECK(h.x==f.x && h.z==f.z && h.y-f.y==len);
        }
    }
    CHECK(chime_tube_length(0)==chime_tube_length(36));
    CHECK(chime_tube_length(127)==chime_tube_length(108));
    CHECK(chime_tube_length(255)==chime_tube_length(60));
    unsigned least_octave=200,least_step=200;
    for (unsigned angle=0;angle<16;++angle) {
        memcpy(s.chime_notes,d_major_69,sizeof s.chime_notes);
        s.now_ms=angle*ORBIT_MS/16u;
        cherry_scene_draw(comparison,&s,5);
        int base[CHIME_COUNT];
        for(unsigned i=0;i<CHIME_COUNT;++i) {
            base[i]=projected_shaft(&s.motion,i,s.chime_notes[i]);
            unsigned step=(unsigned)(projected_shaft(&s.motion,i,50)-projected_shaft(&s.motion,i,55));
            CHECK(step>=1 && step<=7);
            if (step<least_step) least_step=step;
            s.chime_notes[i]+=12;
        }
        cherry_scene_draw(frame,&s,5);
        CHECK(different_pixels()>1000);
        for(unsigned i=0;i<CHIME_COUNT;++i) {
            int octave=base[i]-projected_shaft(&s.motion,i,s.chime_notes[i]);
            CHECK(octave>=4 && octave<=35);
            if ((unsigned)octave<least_octave) least_octave=(unsigned)octave;
        }
    }
    printf("D3 to G3 shortens every tube by at least %u LCD px; D 6/9 up an octave by at least %u px across sixteen orbit views.\n",least_step,least_octave);
}

static float spatial_distance(World a,World b)
{
    int x=a.x-b.x,y=a.y-b.y,z=a.z-b.z;
    return sqrtf((float)(x*x+y*y+z*z));
}

/* The offscreen anchor stays fixed, while all four suspension cords keep
 * their lengths and the three-way junction moves with the lower rig. */
static void rocking_assembly(void)
{
    CherrySnapshot s={.chime_notes={86,90,93,98,100,102}};
    ChimePose rest={0};
    unsigned least_rim_motion=999;
    for (unsigned bearing=0;bearing<16;++bearing) {
        s.now_ms=bearing*ORBIT_MS/16u;
        s.motion.ring_tilt_x=s.motion.ring_tilt_z=0.f;
        cherry_scene_draw(comparison,&s,CHERRY_PEARLED_ALUMINUM);
        Screen hub=screen_point(swivel);
        World rim={crown_radius,CHIME_SUSPENSION_Y,0};
        Screen rim_before=screen_point(rim);
        s.motion.ring_tilt_x=.1f;
        cherry_scene_draw(frame,&s,CHERRY_PEARLED_ALUMINUM);
        Screen hub_after=screen_point(swivel);
        CHECK(abs(hub.x-hub_after.x)+abs(hub.y-hub_after.y)>=2);
        World a=swing_about_anchor(top_anchor), j=swing_about_anchor(swivel);
        CHECK(a.x==top_anchor.x && a.y==top_anchor.y && a.z==top_anchor.z);
        Screen anchor_on_screen=screen_point(a);
        CHECK(anchor_on_screen.y<0 && hub_after.y>0);
        if (!bearing) {
            /* Only the bottom of this cord is on the LCD. Check that even
             * this visible portion leans in the normal side-on view. */
            int lean=(hub_after.x-anchor_on_screen.x)*hub_after.y/(hub_after.y-anchor_on_screen.y);
            CHECK(abs(lean)>=3);
        }
        CHECK(fabsf(spatial_distance(a,j)-spatial_distance(top_anchor,swivel))<1.f);
        Screen rim_after=screen_point(rim);
        unsigned vertical=(unsigned)abs(rim_before.y-rim_after.y);
        if (vertical<least_rim_motion) least_rim_motion=vertical;
        CHECK(different_pixels()>1000);
        for (unsigned dir=0;dir<8;++dir) {
            unsigned angle=dir*8192u;
            set_ring_tilt(.15f*wave(angle+16384u)/16384.f,.15f*wave(angle)/16384.f);
            for (unsigned i=0;i<3;++i) {
                World anchor=upper_support(i);
                CHECK(fabsf(spatial_distance(swivel,anchor)-
                    spatial_distance(swing_about_anchor(swivel),swing_about_anchor(anchor)))<1.f);
            }
            for (unsigned i=0;i<CHIME_COUNT;++i) {
                World foot=chime_axis(&rest,i,chime_foot_y(s.chime_notes[i]));
                World top=chime_axis(&rest,i,chime_head_y(s.chime_notes[i]));
                CHECK(fabsf(spatial_distance(foot,top)-
                    spatial_distance(swing_about_anchor(foot),swing_about_anchor(top)))<1.5f);
                World a=chime_axis(&rest,i,CHIME_CLAPPER_Y);
                World b=on_ring(a,36,i*65536u/CHIME_COUNT);
                CHECK(fabsf(spatial_distance(a,b)-
                    spatial_distance(swing_about_anchor(a),swing_about_anchor(b)))<1.5f);
            }
        }
    }
    CHECK(least_rim_motion>=8); /* Visible edge travel even looking along the tilt. */
    set_ring_tilt(0.f,0.f);
}

static void hanging_geometry(void)
{
    const uint8_t factory[]={86,90,93,98,100,102};
    unsigned shortest=999,longest=0;
    int largest_sling_delta=0;
    ChimePose rest={0};
    for (unsigned bearing=0;bearing<16;++bearing) {
        CherrySnapshot s={0};
        s.now_ms=bearing*ORBIT_MS/16u;
        memcpy(s.chime_notes,factory,sizeof factory);
        cherry_scene_draw(comparison,&s,CHERRY_PEARLED_ALUMINUM);
        for (unsigned i=0;i<CHIME_COUNT;++i) {
            unsigned pitch=factory[i];
            unsigned length=(unsigned)projected_shaft(&rest,i,pitch);
            if (length<shortest) shortest=length;
            if (length>longest) longest=length;
            CHECK(length>=60 && length<=102);
            CHECK(projected_shaft(&rest,i,factory[0])-projected_shaft(&rest,i,factory[5])>=14);
            for (unsigned loud=0;loud<3;++loud) {
                int radius=(int)(CHIME_RING_RADIUS*CHIME_TUBE_RADIUS+.5f);
                unsigned direction=bearing*4096u+i*2177u;
                float amplitude=.375f*loud;
                ChimePose moving={0};
                moving.tube_x[i]=amplitude*(float)wave(direction+16384u)/16384.f;
                moving.tube_z[i]=amplitude*(float)wave(direction)/16384.f;
                TubeSwing swing=tube_swing(&moving,i);
                int head_y=chime_head_y(pitch),foot_y=chime_foot_y(pitch);
                World h=tube_point(&swing,head_y,0,0),f=tube_point(&swing,foot_y,0,0);
                CHECK(abs((int)(spatial_distance(h,f)+.5f)-chime_tube_length(pitch))<=2);
                CHECK(f.y<CHIME_CLAPPER_Y-25 && h.y>CHIME_CLAPPER_Y+25);
                float u=(float)(h.y-CHIME_CLAPPER_Y)/(h.y-f.y);
                World cross_point={h.x+(int)(u*(f.x-h.x)),CHIME_CLAPPER_Y,h.z+(int)(u*(f.z-h.z))};
                CHECK(spatial_distance(cross_point,chime_axis(&moving,i,CHIME_CLAPPER_Y))<3.f);
                const TubeSwing upright=tube_swing(&rest,i);
                float sling=0.f,old=0.f;
                for (unsigned side=0;side<2;++side) {
                    unsigned tangent=i*65536u/CHIME_COUNT+16384u+side*32768u;
                    World anchor=tube_support(swing.tie,radius,tangent);
                    int node=chime_node_y(pitch);
                    old+=spatial_distance(anchor,tube_rim(&upright,node,radius+1,tangent));
                    sling+=spatial_distance(anchor,tube_rim(&swing,node,radius+1,tangent));
                }
                int delta=abs((int)(sling-old));
                if (delta>largest_sling_delta) largest_sling_delta=delta;
            }
        }
    }
    CHECK(largest_sling_delta<=4);
    printf("Bright factory shafts span %u–%u native px across sixteen camera bearings; maximum total sling-length change %d/4 LCD pixels at maximum tilt.\n",shortest,longest,largest_sling_delta);
}

static void contact_reflection(void)
{
    CherrySnapshot s={.chime_notes={50,55,57,62,66,69}};
    unsigned a=4,b=5;
    int y=maxval(chime_foot_y(s.chime_notes[a]),chime_foot_y(s.chime_notes[b]))+35;
    float lever=chime_lever_at_y(y);
    float shift=(CHIME_TIE_RADIUS-2.f*CHIME_TUBE_RADIUS)/(2.f*lever);
    s.motion.tube_x[a]=(chime_unit_x[b]-chime_unit_x[a])*shift;
    s.motion.tube_z[a]=(chime_unit_z[b]-chime_unit_z[a])*shift;
    s.motion.tube_x[b]=-s.motion.tube_x[a];
    s.motion.tube_z[b]=-s.motion.tube_z[a];
    s.motion.pair_a=a; s.motion.pair_b=b; s.motion.pair_lever=lever;
    unsigned total=0;
    for (unsigned i=0;i<8;++i) {
        s.now_ms=2000u+i*(ORBIT_MS/8u); s.motion.pair_ms=0;
        cherry_scene_draw(comparison,&s,5);
        s.motion.pair_ms=s.now_ms;
        cherry_scene_draw(frame,&s,5);
        Screen ca=screen_point(chime_axis(&s.motion,a,y));
        Screen cb=screen_point(chime_axis(&s.motion,b,y));
        for(int k=0;k<PIXELS;++k) if(frame[k]!=comparison[k]) {
            int row=k/WIDTH;
            CHECK(row>=(minval(ca.y,cb.y)>>2)-9);
            CHECK(row<=(maxval(ca.y,cb.y)>>2)+9);
            ++total;
        }
    }
    CHECK(total>6);
}

static void check_contact_and_occlusion(void)
{
    for (unsigned i=0;i<CHIME_COUNT;++i) {
        ChimePose p={0};
        p.tube_x[i]=.09f*chime_unit_x[i]; p.tube_z[i]=.09f*chime_unit_z[i];
        World tube=chime_axis(&p,i,CHIME_CLAPPER_Y);
        float center=(CHIME_TIE_RADIUS+.09f-CHIME_TUBE_RADIUS-CHIME_CLAPPER_RADIUS)*CHIME_RING_RADIUS;
        int x=(int)(center*chime_unit_x[i]), z=(int)(center*chime_unit_z[i]);
        int dx=tube.x-x, dz=tube.z-z;
        int reach=(int)((CHIME_TUBE_RADIUS+CHIME_CLAPPER_RADIUS)*CHIME_RING_RADIUS);
        CHECK(dx*dx+dz*dz >= (reach-2)*(reach-2));
        CHECK(dx*dx+dz*dz <= (reach+2)*(reach+2));
    }
    for (unsigned a=0;a<CHIME_COUNT;++a) {
        unsigned b=(a+1u)%CHIME_COUNT;
        int y=maxval(chime_foot_y(47),chime_foot_y(72))+35;
        float lever=chime_lever_at_y(y);
        float shift=(CHIME_TIE_RADIUS-2.f*CHIME_TUBE_RADIUS)/(2.f*lever);
        float nx=chime_unit_x[b]-chime_unit_x[a],nz=chime_unit_z[b]-chime_unit_z[a];
        ChimePose pose={0};
        pose.tube_x[a]=nx*shift; pose.tube_z[a]=nz*shift;
        pose.tube_x[b]=-nx*shift; pose.tube_z[b]=-nz*shift;
        World ca=chime_axis(&pose,a,y),cb=chime_axis(&pose,b,y);
        int dx=cb.x-ca.x,dz=cb.z-ca.z;
        int reach=(int)(2.f*CHIME_TUBE_RADIUS*CHIME_RING_RADIUS+.5f);
        CHECK(dx*dx+dz*dz>=(reach-2)*(reach-2));
        CHECK(dx*dx+dz*dz<=(reach+2)*(reach+2));
        /* These neighbors meet below the disk but are separated at its height. */
        ca=chime_axis(&pose,a,CHIME_CLAPPER_Y); cb=chime_axis(&pose,b,CHIME_CLAPPER_Y);
        dx=cb.x-ca.x; dz=cb.z-ca.z;
        CHECK(dx*dx+dz*dz>(reach+3)*(reach+3));
    }
    memset(depth_buffer,0,sizeof depth_buffer);
    canvas=frame;
    Screen a={344,344,90},b={430,344,90},c={430,430,90};
    triangle(a,b,c,111);
    a.depth=110; b.depth=115; c.depth=120;
    triangle(a,b,c,222);
    CHECK(frame[92*WIDTH+99]==222);
    a.depth=90; b.depth=90; c.depth=90;
    triangle(a,b,c,111);
    CHECK(frame[92*WIDTH+99]==222);
}

int main(void)
{
    crown_attachments();
    CherrySnapshot s={.now_ms=8900,.chime_notes={50,55,57,62,66,69}};
    cherry_scene_init();
    surfaces(&s);
    tuned_geometry();
    hanging_geometry();
    rocking_assembly();
    for (unsigned voice=0; voice<CHERRY_VOICES; ++voice) note_events(s,voice);
    check_contact_and_occlusion();
    contact_reflection();
    printf("%u chime materials, tuning, hit response, two-axis suspension, contact height, reflected light and depth tested.\n", CHERRY_VOICES);
    return 0;
}
