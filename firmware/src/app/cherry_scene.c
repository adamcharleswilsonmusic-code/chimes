/* SPDX-License-Identifier: GPL-3.0-only
 * Wind chimes. Quarter-pixel world coordinates and one depth buffer serve the
 * instrument, its suspension, and all material sets on the FM-1. */
#include "cherry_scene.h"

#define WIDTH 240
#define HEIGHT 240
#define ORBIT_MS 120000u
#define START_BEARING 2000u
#define CAMERA_COS 242
#define CAMERA_SIN 82
#if defined(__APPLE__) || defined(OM_HOST)
#define SCENE_POOL
#else
#define SCENE_POOL __attribute__((section(".pool")))
#endif

typedef struct { int x, y, z; } World;
typedef struct { uint8_t r, g, b; } Color;
typedef struct { int16_t x, y; uint8_t depth; } Screen;
static uint8_t depth_buffer[WIDTH * HEIGHT] SCENE_POOL;
static uint16_t *canvas;
static uint16_t sky[4][HEIGHT][4], soil[HEIGHT][4];
static int yaw_sin, yaw_cos;
static uint16_t camera_phase;
static int16_t horizon_bearing[WIDTH];
static uint8_t ridges[4][1024];
static const int16_t sine_table[257] = {
0,402,804,1205,1606,2006,2404,2801,3196,3590,3981,4370,4756,5139,5520,5897,6270,6639,7005,7366,7723,8076,8423,8765,9102,9434,9760,10080,10394,10702,11003,11297,11585,11866,12140,12406,12665,12916,13160,13395,13623,13842,14053,14256,14449,14635,14811,14978,15137,15286,15426,15557,15679,15791,15893,15986,16069,16143,16207,16261,16305,16340,16364,16379,16384,16379,16364,16340,16305,16261,16207,16143,16069,15986,15893,15791,15679,15557,15426,15286,15137,14978,14811,14635,14449,14256,14053,13842,13623,13395,13160,12916,12665,12406,12140,11866,11585,11297,11003,10702,10394,10080,9760,9434,9102,8765,8423,8076,7723,7366,7005,6639,6270,5897,5520,5139,4756,4370,3981,3590,3196,2801,2404,2006,1606,1205,804,402,0,-402,-804,-1205,-1606,-2006,-2404,-2801,-3196,-3590,-3981,-4370,-4756,-5139,-5520,-5897,-6270,-6639,-7005,-7366,-7723,-8076,-8423,-8765,-9102,-9434,-9760,-10080,-10394,-10702,-11003,-11297,-11585,-11866,-12140,-12406,-12665,-12916,-13160,-13395,-13623,-13842,-14053,-14256,-14449,-14635,-14811,-14978,-15137,-15286,-15426,-15557,-15679,-15791,-15893,-15986,-16069,-16143,-16207,-16261,-16305,-16340,-16364,-16379,-16384,-16379,-16364,-16340,-16305,-16261,-16207,-16143,-16069,-15986,-15893,-15791,-15679,-15557,-15426,-15286,-15137,-14978,-14811,-14635,-14449,-14256,-14053,-13842,-13623,-13395,-13160,-12916,-12665,-12406,-12140,-11866,-11585,-11297,-11003,-10702,-10394,-10080,-9760,-9434,-9102,-8765,-8423,-8076,-7723,-7366,-7005,-6639,-6270,-5897,-5520,-5139,-4756,-4370,-3981,-3590,-3196,-2801,-2404,-2006,-1606,-1205,-804,-402,0
};
static int bounded(int n,int lo,int hi) { return n<lo?lo:n>hi?hi:n; }
static int minval(int a,int b) {return a<b?a:b;}
static int maxval(int a,int b) {return a>b?a:b;}
static int wave(uint32_t phase)
{
    unsigned entry=(phase>>8)&255u, frac=phase&255u;
    return sine_table[entry]+((sine_table[entry+1]-sine_table[entry])*(int)frac>>8);
}
static uint16_t wire(int r,int g,int b)
{
    uint16_t value=(uint16_t)((bounded(r,0,255)>>3)<<11 |
                              (bounded(g,0,255)>>2)<<5 | (bounded(b,0,255)>>3));
    return (uint16_t)(value>>8 | value<<8);
}
static uint16_t mix(Color a,Color b,int k,int d)
{
    return wire(a.r+((b.r-a.r)*k>>8)+d,a.g+((b.g-a.g)*k>>8)+d/2,
                a.b+((b.b-a.b)*k>>8)+d);
}
static Screen project(int x,int y,int z)
{
    /* A perspective camera elevated nineteen degrees and aimed at the center of the chimes. */
    int vx=(x*yaw_cos-z*yaw_sin)>>14, vz=(x*yaw_sin+z*yaw_cos)>>14;
    int h=y-316;
    int vy=(CAMERA_COS*h-CAMERA_SIN*vz)>>8, forward=(CAMERA_COS*vz+CAMERA_SIN*h)>>8;
    int focal=2176, denominator=focal-forward;
    Screen out={(int16_t)(476+vx*focal/denominator),(int16_t)(496-vy*focal/denominator),
                (uint8_t)bounded(129+(forward>>2),1,254)};
    return out;
}
static void pixel(int x,int y,int depth,uint16_t color)
{
    if ((unsigned)x>=WIDTH || (unsigned)y>=HEIGHT) return;
    int index=y*WIDTH+x;
    if(depth>=depth_buffer[index]) {
        depth_buffer[index]=(uint8_t)depth;
        canvas[index]=color;
    }
}
static int dither_phase(int x,int y)
{
    static const uint8_t threshold[16]={0,1,3,2,2,3,1,0,3,2,0,1,1,0,2,3};
    return threshold[(y&3)*4+(x&3)];
}
static void init_horizon_bearings(void)
{
    /* At the camera's elevation, a horizontal ray has forward depth
     * CAMERA_COS/256 of its horizontal range. Invert the perspective projection
     * once per screen column so sky and scene use the same field of view. */
    for (int x=0; x<WIDTH; ++x) {
        int offset=x-119;
        int distance=offset<0?-offset:offset;
        unsigned lo=0, hi=8192;
        while (lo<hi) {
            unsigned mid=(lo+hi)/2u;
            if (wave(mid)*544 < distance*CAMERA_COS*wave(mid+16384u)/256) lo=mid+1u;
            else hi=mid;
        }
        horizon_bearing[x]=(int16_t)(offset<0?-(int)lo:(int)lo);
    }
}

static int ridge_height(unsigned layer, uint16_t bearing)
{
    unsigned col=bearing>>6, frac=bearing&63u;
    return (int)((ridges[layer][col]*(64u-frac)+ridges[layer][(col+1u)&1023u]*frac+32u)>>6);
}

static void background(void)
{
    int y;
    /* Sky and distant ridges turn in world space with the instrument. */
    unsigned moon_phase=(uint16_t)(1460u+camera_phase);
    int moon_cos=wave(moon_phase+16384u);
    int moon_x=moon_cos>8192 ? 119+wave(moon_phase)*544/((CAMERA_COS*moon_cos+128)>>8) : -100;
    for(y=0;y<HEIGHT;++y) {
        const uint16_t *row=sky[0][y];
        for(int x=0;x<WIDTH;++x) {
            int phase=dither_phase(x,y);
            canvas[y*WIDTH+x]=row[phase];
        }
    }
    for(int x=0;x<WIDTH;++x) {
        uint16_t bearing=(uint16_t)(horizon_bearing[x]-camera_phase);
        int h0=ridge_height(0,bearing),h1=ridge_height(1,bearing);
        int h2=ridge_height(2,bearing),ground=ridge_height(3,bearing);
        for(y=h0;y<ground;++y) {
            int layer=y<h1?1:y<h2?2:3;
            canvas[y*WIDTH+x]=sky[layer][y][dither_phase(x,y)];
        }
        for(y=ground;y<HEIGHT;++y) {
            canvas[y*WIDTH+x]=soil[y][dither_phase(x,y)];
        }
    }
    for(int dy=-12;dy<=12;++dy) for(int dx=-12;dx<=12;++dx) {
        int x=moon_x+dx,y=42+dy,d2=dx*dx+dy*dy;
        if((unsigned)x>=WIDTH || d2>144) continue;
        int edge=d2>125?130:205;
        /* A faint veil crosses the lower crescent of the disk. */
        if(dy>4 && dy<8) edge-=19;
        canvas[y*WIDTH+x]=mix((Color){78,97,102},(Color){180,175,149},edge,0);
    }
}
static void line(Screen a,Screen b,uint16_t color,int fat)
{
    int dx=b.x-a.x,dy=b.y-a.y;
    int n=(maxval(dx<0?-dx:dx,dy<0?-dy:dy)+3)>>2;
    if(!n)n=1;
    int sx=(int)a.x*256,sy=(int)a.y*256, sd=(int)a.depth*256;
    int ix=dx*256/n,iy=dy*256/n,id=((int)b.depth-a.depth)*256/n;
    for(int k=0;k<=n;++k) {
        int x=(sx+512)>>10,y=(sy+512)>>10,d=sd>>8;
        pixel(x,y,d,color);
        if(fat) pixel(x,y+1,d,color);
        sx+=ix;sy+=iy;sd+=id;
    }
}

enum { MAX_SIDES = 28 };
typedef struct { Color shadow, body, highlight; } Surface;
typedef struct { Surface body, trim; uint8_t sides, style, polish; } ChimeMaterial;
enum { METAL, REED, LACQUER, CEDAR, HOLLOW_REED, SILK, ALUMINUM, BAMBOO, BRASS };

static const Surface bronze = {{95,53,36},{209,128,75},{255,205,148}};
static const Surface walnut = {{71,39,28},{159,102,57},{218,163,99}};
static const Surface inlay  = {{69,51,43},{170,116,77},{236,198,143}};
static const ChimeMaterial materials[] = {
    {{{39,60,70},{133,166,176},{244,251,238}}, {{65,44,35},{149,98,60},{249,211,152}}, 16, METAL, 88},
    {{{89,53,34},{203,153,82},{255,231,162}}, {{69,46,35},{154,103,57},{220,181,108}}, 12, REED, 38},
    {{{66,44,43},{149,88,74},{213,157,130}}, {{69,50,43},{136,102,80},{211,173,143}}, 16, LACQUER, 27},
    {{{67,35,28},{155,87,46},{236,168,98}}, {{50,35,31},{111,66,48},{190,133,90}}, 12, CEDAR, 9},
    {{{67,52,41},{164,135,100},{219,193,152}}, {{60,45,33},{129,99,69},{198,166,122}}, 16, HOLLOW_REED, 12},
    {{{79,53,79},{184,134,165},{253,226,221}}, {{76,47,60},{159,98,116},{248,182,154}}, 12, SILK, 38},
    {{{58,64,69},{164,171,174},{255,255,251}}, {{55,61,64},{115,128,133},{226,234,233}}, 16, ALUMINUM, 80},
    {{{49,55,32},{148,160,77},{223,214,138}}, {{56,54,31},{118,111,56},{205,188,111}}, 12, BAMBOO, 12},
    {{{76,50,22},{202,157,60},{255,245,165}}, {{81,51,24},{165,110,38},{246,214,108}}, 16, BRASS, 98},
    /* Pearled aluminum uses the same drawn tube with a softer, ivory highlight. */
    {{{104,108,117},{205,210,207},{255,245,217}}, {{103,100,97},{167,169,161},{242,229,197}}, 16, ALUMINUM, 48}
};
_Static_assert(sizeof materials / sizeof materials[0] == CHERRY_VOICES,
               "each voice needs a corresponding chime material");

/* The upper cord swings about one fixed anchor beyond the top of the LCD.
 * Its junction, the crown and the clapper share that rotation. */
enum { RIG_Q = 16384 };
static const World top_anchor={0,CHIME_TOP_ANCHOR_Y,0}, swivel={0,CHIME_SWIVEL_Y,0};
typedef struct { int xx,xz,zz,nx,nz,cosine; } RigTilt;
static RigTilt ring_tilt={RIG_Q,0,RIG_Q,0,0,RIG_Q};

static int rig_coefficient(float value)
{
    return (int)(value*RIG_Q+(value<0.f?-.5f:.5f));
}

static void set_ring_tilt(float x,float z)
{
    /* Angle-vector rotation about a horizontal axis. These low-angle
     * sine/cosine series are evaluated only once per LCD frame. */
    float square=x*x+z*z;
    float sinc=1.f-square*(1.f/6.f-square/120.f);
    float versine=.5f-square*(1.f/24.f-square/720.f);
    ring_tilt=(RigTilt){rig_coefficient(1.f-versine*x*x),rig_coefficient(-versine*x*z),
        rig_coefficient(1.f-versine*z*z),rig_coefficient(sinc*x),rig_coefficient(sinc*z),
        rig_coefficient(1.f-versine*square)};
}

static World swing_about_anchor(World p)
{
    int down=CHIME_TOP_ANCHOR_Y-p.y;
    return (World){(ring_tilt.xx*p.x+ring_tilt.xz*p.z+ring_tilt.nx*down+RIG_Q/2)>>14,
        CHIME_TOP_ANCHOR_Y+((ring_tilt.nx*p.x+ring_tilt.nz*p.z-ring_tilt.cosine*down+RIG_Q/2)>>14),
        (ring_tilt.xz*p.x+ring_tilt.zz*p.z+ring_tilt.nz*down+RIG_Q/2)>>14};
}

static Screen screen_point(World p)
{
    p=swing_about_anchor(p);
    return project(p.x,p.y,p.z);
}

static void cord(World a, World b, uint16_t color)
{
    line(screen_point(a), screen_point(b), color, 0);
}

static int cross(Screen a, Screen b, int x, int y)
{
    return (b.x-a.x)*(y-a.y)-(b.y-a.y)*(x-a.x);
}

static void triangle(Screen a, Screen b, Screen c, uint16_t ink)
{
    int area=cross(a,b,c.x,c.y);
    if (!area) return;
    if (area<0) { Screen t=b; b=c; c=t; area=-area; }
    int xmin=maxval(0,(minval(a.x,minval(b.x,c.x))+1)>>2);
    int xmax=minval(WIDTH-1,(maxval(a.x,maxval(b.x,c.x))-2)>>2);
    int ymin=maxval(0,(minval(a.y,minval(b.y,c.y))+1)>>2);
    int ymax=minval(HEIGHT-1,(maxval(a.y,maxval(b.y,c.y))-2)>>2);
    int x0=xmin*4+2,y0=ymin*4+2;
    int row_a=cross(b,c,x0,y0),row_b=cross(c,a,x0,y0);
    int step_ax=(b.y-c.y)*4,step_bx=(c.y-a.y)*4;
    int step_ay=(c.x-b.x)*4,step_by=(a.x-c.x)*4;
    for (int y=ymin; y<=ymax; ++y) {
        int wa=row_a,wb=row_b;
        for (int x=xmin; x<=xmax; ++x) {
            if (wa>=0 && wb>=0 && wa+wb<=area) {
                int depth=c.depth+(wa*((int)a.depth-c.depth)+wb*((int)b.depth-c.depth))/area;
                pixel(x,y,depth,ink);
            }
            wa+=step_ax; wb+=step_bx;
        }
        row_a+=step_ay; row_b+=step_by;
    }
}

static void quad(Screen a, Screen b, Screen c, Screen d, uint16_t ink)
{
    triangle(a,b,c,ink);
    triangle(a,c,d,ink);
}

static uint16_t shade(const Surface *surface,int light)
{
    light=bounded(light,0,255);
    if (light<128) return mix(surface->shadow,surface->body,light*2,0);
    return mix(surface->body,surface->highlight,(light-128)*2,0);
}

static World on_ring(World c, int radius, unsigned angle)
{
    return (World){c.x+(wave(angle+16384u)*radius>>14), c.y,
                   c.z+(wave(angle)*radius>>14)};
}

typedef struct {
    Screen p[MAX_SIDES];
} Ring;

static void make_ring(Ring *r, World c, int radius, int sides, unsigned angle)
{
    for (int i=0;i<sides;++i)
        r->p[i]=screen_point(on_ring(c,radius,angle+(unsigned)i*65536u/(unsigned)sides));
}

/* One world-space key light gives stationary highlights while the camera
 * moves. A narrow view-dependent reflection makes glazed and metal faces read
 * differently from the soft facets of wood. */
static int face_light(unsigned normal, int polish)
{
    int diffuse=(wave(normal+24700u)+16384)>>8;
    int glint=wave(normal+camera_phase+6900u)-13800;
    return 38+diffuse+(glint>0 ? glint*polish/2584 : 0);
}

static void wall(const Ring *top, const Ring *bottom, int n, unsigned angle,
                 const Surface *surface, int polish, int boost)
{
    for (int i=0;i<n;++i) {
        int j=(i+1==n)?0:i+1;
        unsigned normal=angle+(unsigned)(2*i+1)*32768u/(unsigned)n;
        quad(top->p[i],top->p[j],bottom->p[j],bottom->p[i],
             shade(surface,face_light(normal,polish)+boost));
    }
}

static void annulus(const Ring *a,const Ring *b,int n,uint16_t color)
{
    for (int i=0;i<n;++i) {
        int j=(i+1==n)?0:i+1;
        quad(a->p[i],a->p[j],b->p[j],b->p[i],color);
    }
}

static void cap(const Ring *ring, World center, int n, uint16_t color)
{
    Screen c=screen_point(center);
    for (int i=0;i<n;++i)
        triangle(c,ring->p[i],ring->p[(i+1==n)?0:i+1],color);
}

static void cylinder(World a, int ra, World b, int rb, int n,
                     unsigned angle,const Surface *s,int polish)
{
    Ring hi,lo;
    make_ring(&hi,a,ra,n,angle);
    make_ring(&lo,b,rb,n,angle);
    wall(&hi,&lo,n,angle,s,polish,0);
    cap(&hi,a,n,shade(s,205)); cap(&lo,b,n,shade(s,40));
}

static const int crown_radius=(int)(CHIME_RING_RADIUS*CHIME_TIE_RADIUS+.5f);

static World upper_support(unsigned index)
{
    World center={0,CHIME_SUSPENSION_Y+21,0};
    return on_ring(center,crown_radius,2500u+index*65536u/3u);
}

static void frame_ring(void)
{
    const int n=MAX_SIDES;
    World high={0,CHIME_SUSPENSION_Y+21,0},low={0,CHIME_SUSPENSION_Y,0};
    Ring upper,lower,upper_hole,lower_hole;
    make_ring(&upper,high,crown_radius+21,n,0);
    make_ring(&lower,low,crown_radius+18,n,0);
    make_ring(&upper_hole,high,crown_radius-14,n,0);
    make_ring(&lower_hole,low,crown_radius-12,n,0);
    annulus(&upper,&upper_hole,n,shade(&walnut,193));
    annulus(&lower,&lower_hole,n,shade(&walnut,55));
    wall(&upper,&lower,n,0,&walnut,14,0);
    wall(&upper_hole,&lower_hole,n,0,&walnut,0,-22);

    /* Three suspension lines meet at one swivel above the crown. */
    for (unsigned i=0;i<3;++i) {
        World anchor=upper_support(i);
        cord(swivel,anchor,wire(219,178,128));
        World knot=anchor; knot.y+=6;
        cylinder(knot,7,anchor,8,8,0,&bronze,28);
    }
    /* One cord carries the moving junction, and runs offscreen to its hook. */
    cord(top_anchor,swivel,wire(213,179,134));
    cylinder((World){0,CHIME_SWIVEL_Y+7,0},6,(World){0,CHIME_SWIVEL_Y-6,0},7,8,0,&bronze,35);
}

static World chime_axis(const ChimePose *pose,unsigned tube,int y)
{
    /* Each body swings about its fixed tie. The contact solver supplies
     * displacement at clapper height, in both horizontal directions. */
    float lever=chime_lever_at_y(y);
    float x=chime_rest_x(tube)+lever*pose->tube_x[tube];
    float z=chime_rest_z(tube)+lever*pose->tube_z[tube];
    return (World){(int)(CHIME_RING_RADIUS*x),y,(int)(CHIME_RING_RADIUS*z)};
}

/* A tube, its rims and the eyelets rotate together about the crown. The
 * solver gives the horizontal offset where its shaft crosses the clapper
 * plane. Recover the unit direction once per tube, then rotate local points
 * with integer arithmetic. This preserves its length on a big swing. */
typedef struct {
    World tie;
    int cosine, nx, nz, xx, xz, zz;
} TubeSwing;

static TubeSwing tube_swing(const ChimePose *pose,unsigned i)
{
    const float slope_scale=(float)CHIME_RING_RADIUS/(CHIME_SUSPENSION_Y-CHIME_CLAPPER_Y);
    float x=pose->tube_x[i]*slope_scale, z=pose->tube_z[i]*slope_scale;
    float c=chime_swing_cosine(pose->tube_x[i],pose->tube_z[i]);
    float nx=x*c,nz=z*c, half=1.f/(1.f+c);
    return (TubeSwing){chime_axis(pose,i,CHIME_SUSPENSION_Y),
        (int)(1024.f*c+.5f),(int)(1024.f*nx),(int)(1024.f*nz),
        (int)(1024.f*(1.f-nx*nx*half)+.5f),(int)(-1024.f*nx*nz*half),
        (int)(1024.f*(1.f-nz*nz*half)+.5f)};
}

static World tube_point(const TubeSwing *s,int y,int x,int z)
{
    int d=CHIME_SUSPENSION_Y-y;
    return (World){s->tie.x+((s->xx*x+s->xz*z+s->nx*d+512)>>10),
        CHIME_SUSPENSION_Y+((s->nx*x+s->nz*z-s->cosine*d+512)>>10),
        s->tie.z+((s->xz*x+s->zz*z+s->nz*d+512)>>10)};
}

static World tube_rim(const TubeSwing *s,int y,int radius,unsigned angle)
{
    int x=(wave(angle+16384u)*radius)>>14, z=(wave(angle)*radius)>>14;
    return tube_point(s,y,x,z);
}

static void tube_ring(Ring *ring,const TubeSwing *s,int y,int radius,unsigned n,unsigned angle)
{
    for (unsigned i=0;i<n;++i)
        ring->p[i]=screen_point(tube_rim(s,y,radius,angle+i*65536u/n));
}

static World tube_support(World tie,int tube_radius,unsigned tangent)
{
    return on_ring(tie,tube_radius+12,tangent);
}

static void collar(const TubeSwing *swing,int y0,int y1,int radius,int n,
                   unsigned angle,const Surface *s,int boost)
{
    Ring upper,lower;
    tube_ring(&upper,swing,y0,radius,n,angle);
    tube_ring(&lower,swing,y1,radius,n,angle);
    wall(&upper,&lower,n,angle,s,34,boost);
}

/* A brief surface reflection at the actual height of a tube-to-tube strike.
 * Only facets facing the neighbor catch it, and the ordinary depth test keeps
 * it behind anything that obscures that side of the resonator. */
static void brush_glint(const CherrySnapshot *snap,unsigned tube,int n,unsigned angle,
                        int radius,int polish,int accent,const Surface *surface)
{
    const ChimePose *pose=&snap->motion;
    uint32_t age=snap->now_ms-pose->pair_ms;
    if (!pose->pair_ms || age>=170u || (tube!=pose->pair_a && tube!=pose->pair_b)) return;
    unsigned other=tube==pose->pair_a?pose->pair_b:pose->pair_a;
    if (other>=CHIME_COUNT) return;
    int y=CHIME_SUSPENSION_Y-(int)(pose->pair_lever*(CHIME_SUSPENSION_Y-CHIME_CLAPPER_Y)+.5f);
    World here=chime_axis(pose,tube,y),there=chime_axis(pose,other,y);
    int dx=there.x-here.x,dz=there.z-here.z, strength=(int)(170u-age);
    Ring upper,lower;
    make_ring(&upper,chime_axis(pose,tube,y+5),radius+1,n,angle);
    make_ring(&lower,chime_axis(pose,tube,y-5),radius+1,n,angle);
    for (int i=0;i<n;++i) {
        unsigned normal=angle+(unsigned)(2*i+1)*32768u/(unsigned)n;
        int facing=(wave(normal+16384u)*dx+wave(normal)*dz)>>14;
        if (facing<=0) continue;
        int glow=bounded(facing,0,2*radius)*strength/(radius*6);
        int j=(i+1==n)?0:i+1;
        quad(upper.p[i],upper.p[j],lower.p[j],lower.p[i],
             shade(surface,face_light(normal,polish)+accent+glow));
    }
}

static void hanging_chime(const CherrySnapshot *snap,unsigned i,const ChimeMaterial *m)
{
    const ChimePose *pose=&snap->motion;
    unsigned angle=(unsigned)(i*3401+1960),n=m->sides;
    unsigned note=snap->chime_notes[i];
    int head=chime_head_y(note),foot=chime_foot_y(note);
    int length=head-foot;
    int radius=(int)(CHIME_RING_RADIUS*CHIME_TUBE_RADIUS+0.5f);
    int heel=radius, neck=radius;
    int bevel=6, nose=6;
    switch (m->style) {
    case HOLLOW_REED: heel=radius-2; nose=8; break;
    case SILK:   neck=radius-7; heel=radius+4;  bevel=16; nose=29; break;
    case LACQUER: neck=radius-2; heel=radius-2; break;
    case CEDAR:  neck=radius-5; heel=radius-6;  bevel=12; nose=12; break;
    case REED:   heel=radius-4; break;
    case ALUMINUM: neck=radius-2; heel=radius-2; bevel=4; nose=4; break;
    case BAMBOO: neck=radius-3; heel=radius-4; bevel=8; nose=9; break;
    case BRASS:  neck=radius-3; heel=radius+3; bevel=16; nose=7; break;
    }
    bevel=minval(bevel,CHIME_CLAPPER_Y-foot);
    int polish=m->polish;
    uint32_t age=snap->now_ms-snap->hit_ms[i];
    int accent=(snap->hit_strength[i] && age<360u)?
               (int)((360u-age)*snap->hit_strength[i]/1200u):0;
    TubeSwing swing=tube_swing(pose,i);
    World c0=tube_point(&swing,head,0,0),c3=tube_point(&swing,foot,0,0);
    Ring a,b,c,d;
    tube_ring(&a,&swing,head,neck,n,angle);
    tube_ring(&b,&swing,head-nose,radius,n,angle);
    tube_ring(&c,&swing,foot+bevel,radius,n,angle);
    tube_ring(&d,&swing,foot,heel,n,angle);
    wall(&a,&b,n,angle,&m->body,polish,accent+12);
    wall(&b,&c,n,angle,&m->body,polish,accent);
    wall(&c,&d,n,angle,&m->body,polish,accent+7);
    if (m->style==CEDAR) {
        cap(&a,c0,n,shade(&m->body,202)); cap(&d,c3,n,shade(&m->body,77));
    } else {
        Ring mouth;
        tube_ring(&mouth,&swing,head,neck-7,n,angle);
        cap(&mouth,c0,n,shade(&m->body,8)); annulus(&a,&mouth,n,shade(&m->body,207));
        tube_ring(&mouth,&swing,foot,heel-5,n,angle);
        cap(&mouth,c3,n,shade(&m->body,12)); annulus(&d,&mouth,n,shade(&m->body,141));
    }
    if (m->style==METAL) {
        collar(&swing,head-17,head-21,radius+1,n,angle,&m->trim,0);
    } else if (m->style==BRASS) {
        collar(&swing,head-18,head-25,radius+2,n,angle,&m->trim,10);
        collar(&swing,foot+12,foot+4,radius+3,n,angle,&m->trim,11);
    } else if (m->style==BAMBOO) {
        /* Uneven natural nodes stay attached as the culm leans. */
        int upper=head-(int)(24u+i%3u*5u)*length/100;
        int lower=foot+(int)(18u+(i+1u)%3u*6u)*length/100;
        collar(&swing,upper+5,upper-6,radius+3,n,angle,&m->trim,5);
        collar(&swing,lower+5,lower-5,radius+2,n,angle,&m->trim,4);
    } else if (m->style==REED) {
        for(int k=1;k<=2;++k) {
            int y=head-k*length/3;
            collar(&swing,y+4,y-3,radius+3,n,angle,&m->trim,0);
        }
    } else if (m->style==CEDAR) {
        for(int k=0;k<6;++k) {
            unsigned a0=angle+(unsigned)k*65536u/6u;
            World start=tube_rim(&swing,head-29,radius+1,a0);
            World end=tube_rim(&swing,foot+38+(k&1)*25,radius+1,a0);
            cord(start,end,shade(&m->body,112));
        }
    } else if (m->style==SILK) {
        collar(&swing,foot+30,foot+25,radius+2,n,angle,&m->trim,16);
    }
    /* A cord passes through opposite holes at the upper vibrational node.
     * Its two ends run up to the underside of the crown. The slightly wider
     * crown attachments leave both lines clear of the tube's mouth. */
    int node=chime_node_y(note);
    for (unsigned side=0;side<2;++side) {
        unsigned tangent=i*65536u/CHIME_COUNT+16384u+side*32768u;
        World eye=tube_rim(&swing,node,radius+1,tangent);
        World anchor=tube_support(swing.tie,radius,tangent);
        cord(anchor,eye,wire(189,169,143));
        Screen hole=screen_point(eye);
        pixel((hole.x+2)>>2,(hole.y+2)>>2,hole.depth,shade(&m->trim,32));
    }
    brush_glint(snap,i,(int)n,angle,radius,polish,accent,&m->body);
}

/* A creased, two-sided sail has thickness even when it turns edge-on. */
static void clapper_and_sail(const CherrySnapshot *s)
{
    const ChimePose *p=&s->motion;
    World disk={(int)(p->clapper_x*CHIME_RING_RADIUS),CHIME_CLAPPER_Y,(int)(p->clapper_z*CHIME_RING_RADIUS)};
    World sail={(int)(p->sail_x*CHIME_RING_RADIUS),CHIME_CLAPPER_Y-197,(int)(p->sail_z*CHIME_RING_RADIUS)};
    World top=disk,bottom=disk;
    top.y+=11; bottom.y-=10;
    int r=(int)(CHIME_CLAPPER_RADIUS*CHIME_RING_RADIUS+0.5f);
    cord(swivel,top,wire(239,204,152));
    cylinder(top,r-5,disk,r,20,0,&bronze,22);
    cylinder(disk,r,bottom,r-4,20,0,&walnut,15);
    World tip=sail,heel=sail;
    tip.y+=61; heel.y-=66;
    cord(bottom,tip,wire(224,179,114));
    unsigned phase=(unsigned)(3450+(int)(p->sail_x*4700.0f)+(int)(p->sail_z*2800.0f));
    World mid=sail; mid.y+=9;
    World side[4]={on_ring(mid,40,phase),on_ring(mid,9,phase+16384u),
                   on_ring(mid,40,phase+32768u),on_ring(mid,9,phase+49152u)};
    for (int i=0;i<4;++i) {
        Screen a=screen_point(side[i]), b=screen_point(side[(i+1)&3]);
        unsigned normal=phase+8192u+i*16384u;
        int light=face_light(normal,41);
        triangle(screen_point(tip),a,b,shade(&inlay,light+16));
        triangle(screen_point(heel),b,a,shade(&inlay,light));
    }
}

void cherry_scene_init(void)
{
    const int dith[4]={0,4,6,2};
    for (int y=0;y<HEIGHT;++y) for (int j=0;j<4;++j) {
        int level=bounded(y*256/167,0,256);
        sky[0][y][j]=mix((Color){17,35,46},(Color){64,93,99},level,dith[j]);
        const Color slopes[3]={{50,75,86},{37,60,70},{27,50,59}};
        for(int k=1;k<4;++k)
            sky[k][y][j]=mix(slopes[k-1],(Color){72,91,98},bounded((y-116)*2,0,70),dith[j]);
        soil[y][j]=mix((Color){25,43,50},(Color){16,29,35},bounded((y-179)*4,0,256),dith[j]);
    }
    init_horizon_bearings();
    for(int u=0;u<1024;++u) for(int k=0;k<4;++k) {
        int h=k==3?186:127+k*15;
        int a=wave((unsigned)(u*(k==3?576:960)+k*6200))>>11;
        int b=wave((unsigned)(u*(k==3?1088:2496)+k*5800))>>(k==3?13:12);
        int c=wave((unsigned)(u*6080+k*12000))>>(k==3?15:14);
        ridges[k][u]=(uint8_t)(h+a+b+c);
    }
}

void cherry_scene_draw(uint16_t *pixels,const CherrySnapshot *scene,unsigned preset)
{
    canvas=pixels;
    camera_phase=(uint16_t)((scene->now_ms%ORBIT_MS)*8192u/15000u+START_BEARING);
    yaw_sin=wave(camera_phase);
    yaw_cos=wave(camera_phase+16384u);
    for (unsigned i=0;i<sizeof depth_buffer;++i) depth_buffer[i]=0;
    background();
    set_ring_tilt(scene->motion.ring_tilt_x,scene->motion.ring_tilt_z);
    frame_ring();
    clapper_and_sail(scene);
    const ChimeMaterial *m=&materials[preset<sizeof materials/sizeof materials[0]?preset:0];
    for (unsigned i=0;i<CHIME_COUNT;++i) hanging_chime(scene,i,m);
}
