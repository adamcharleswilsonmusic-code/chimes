/* SPDX-License-Identifier: GPL-3.0-only */
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <string.h>
#include "../firmware/src/dsp/cherry_audio.c"

enum { MAX_STEPS = 6000 };
typedef struct {
    float clapper[4], ring[2], tubes[2*CHIME_COUNT], contact_height;
    uint8_t strikes[CHIME_COUNT], pair;
} Frame;

static void setup(unsigned seed, unsigned amount)
{
    cherry_audio_init(seed);
    cherry_audio_set_chimes(chime_default_degrees);
    cherry_audio_set_wind(85, 15, 55);
    cherry_audio_set_wind_memory(amount);
    consume_controls();
}

static void tick(void)
{
    consume_controls();
    for (unsigned i=0; i<CHIME_STEP_MS; ++i) advance_ms();
}

static Frame frame(void)
{
    ChimePose *p = &timeline.motion;
    Frame f = {0};
    f.ring[0]=p->ring_tilt_x; f.ring[1]=p->ring_tilt_z;
    f.clapper[0] = p->clapper_x; f.clapper[1] = p->clapper_z;
    f.clapper[2] = p->sail_x; f.clapper[3] = p->sail_z;
    for (unsigned i=0; i<CHIME_COUNT; ++i) {
        f.tubes[2*i] = p->tube_x[i];
        f.tubes[2*i+1] = p->tube_z[i];
        if (timeline.hit_ms[i] == timeline.now_ms) f.strikes[i] = timeline.hit_strength[i];
    }
    if (p->pair_ms && p->pair_ms == timeline.now_ms) {
        f.pair = 1u+p->pair_a;
        f.contact_height = p->pair_lever;
        assert(p->pair_b == (p->pair_a+1u)%CHIME_COUNT);
    }
    return f;
}

static void zero_is_free(void)
{
    struct { ChimePose p; unsigned tube, partner, strike; } expected[2000] = {0};
    for (unsigned pass=0; pass<2; ++pass) {
        setup(23495, 0);
        for (unsigned i=0; i<2000; ++i) {
            unsigned tube=0, partner=CHIME_COUNT, strike;
            uint32_t ms = (i+1u)*CHIME_STEP_MS;
            ChimePose *p = &timeline.motion;
            if (!pass) {
                strike=wind_step(p, 78, 45, 83, &tube, &partner, ms);
                expected[i].p=*p; expected[i].tube=tube;
                expected[i].partner=partner; expected[i].strike=strike;
            } else {
                strike=memory_step(p, timeline.chime_notes, 78,45,83, &tube,&partner,ms);
                assert(!memcmp(&expected[i].p,p,sizeof *p));
                assert(expected[i].tube==tube && expected[i].partner==partner && expected[i].strike==strike);
            }
        }
    }
}

/* Find an actual brush in a three-gust phrase so every pass exercises both
 * its time and the geometry, even if the rig dimensions get adjusted. */
static unsigned with_brush(void)
{
    for (unsigned seed=1; seed<100; ++seed) {
        setup(547u*seed,100);
        for (unsigned t=0; t<MAX_STEPS; ++t) {
            tick();
            if (timeline.motion.pair_ms == timeline.now_ms) return 547u*seed;
            if (wind_phrase.state == MEMORY_SETTLE) break;
        }
    }
    assert(0); return 0;
}

static void lock(unsigned seed)
{
    static Frame first[MAX_STEPS];
    unsigned cycle=0, length=0, offset=0, strikes=0, pairs=0;
    setup(seed,130);
    assert(wind_memory == 100);
    while (cycle<4) {
        unsigned before = wind_phrase.state;
        /* A live hand strike must never become one of the recorded events. */
        if (cycle==1 && offset==24) {
            cherry_audio_pluck(1,101);
            consume_controls();
            assert(timeline.hit_ms[1]==timeline.now_ms && timeline.hit_strength[1]==101);
        }
        Frame old = frame();
        tick();
        if (wind_phrase.state == MEMORY_PLAY && before == MEMORY_SETTLE) {
            for (unsigned i=0; i<2*CHIME_COUNT; ++i) assert(fabsf(old.tubes[i])<.003f);
            assert(hypotf(old.ring[0],old.ring[1]) < .0004f);
            if (!cycle) length=offset;
            else assert(length==offset);
            ++cycle; offset=0;
        }
        Frame f = frame();
        assert(offset<MAX_STEPS);
        if (!cycle) {
            first[offset]=f;
            pairs += f.pair != 0;
            for (unsigned i=0; i<CHIME_COUNT; ++i) strikes += f.strikes[i]!=0;
        } else {
            assert(!memcmp(first[offset].ring,f.ring,sizeof f.ring));
            assert(!memcmp(first[offset].clapper,f.clapper,sizeof f.clapper));
            assert(!memcmp(first[offset].tubes,f.tubes,sizeof f.tubes));
            assert(!memcmp(first[offset].strikes,f.strikes,sizeof f.strikes));
            assert(first[offset].pair==f.pair && first[offset].contact_height==f.contact_height);
        }
        ++offset;
    }
    assert(strikes>=2 && pairs);
    printf("Locked %u strokes (%u paired contact) in %.3f seconds across four passes.\n",
           strikes,pairs,length*.008);
}

static void partial(void)
{
    unsigned phrases=0, repeats=0; uint32_t previous_seed=0;
    setup(9452,50);
    for (unsigned i=0; phrases<120; ++i) {
        unsigned before=wind_phrase.state;
        tick();
        if (wind_phrase.state==MEMORY_PLAY && before!=MEMORY_PLAY) {
            if (phrases && wind_phrase.seed==previous_seed) ++repeats;
            previous_seed=wind_phrase.seed; ++phrases;
        }
        assert(i<500000);
    }
    assert(repeats>41 && repeats<79);
    printf("At 50 percent memory, %u of 119 boundaries repeated.\n",repeats);
}

static void controls(unsigned seed)
{
    setup(seed,0);
    for (unsigned i=0; i<35; ++i) tick();
    cherry_audio_set_wind_memory(100);
    tick(); assert(wind_phrase.state==MEMORY_ARM);
    for (unsigned i=0; wind_phrase.state!=MEMORY_PLAY; ++i) { tick(); assert(i<700); }
    uint32_t saved_seed=wind_phrase.seed;
    cherry_audio_set_max_velocity(9);
    int heard=0;
    for (unsigned i=0; i<1800; ++i) {
        tick(); Frame f=frame();
        for (unsigned j=0; j<CHIME_COUNT; ++j) {
            assert(f.strikes[j]<=9u); heard |= f.strikes[j]!=0;
        }
    }
    assert(heard);
    cherry_audio_set_wind(0,35,70);
    for (unsigned i=0; i<90u; ++i) {
        tick(); assert(wind_phrase.state==MEMORY_PAUSE);
        Frame f=frame();
        for (unsigned j=0; j<CHIME_COUNT; ++j) assert(!f.strikes[j]);
    }
    cherry_audio_set_wind(50,80,25);
    CherryParams p=current; p.running=0; p.key=4;
    cherry_audio_set(&p); tick();
    assert(wind_phrase.state==MEMORY_PAUSE && timeline.chime_notes[0]==cherry_chime_note(4,p.scale,chime_default_degrees[0]));
    cherry_audio_pluck(2,113); consume_controls();
    assert(timeline.hit_strength[2]==113u);
    p.running=1; cherry_audio_set(&p);
    for (unsigned i=0; wind_phrase.state!=MEMORY_PLAY; ++i) { tick(); assert(i<700); }
    assert(wind_phrase.seed==saved_seed && wind.lull_spacing==80u);
    /* A quieter or re-tuned gesture may make no contact at all. Once learned,
       the seed at 100 percent must survive those silent cycles. */
    cherry_audio_set_wind(1, 0, 0);
    unsigned cycles=0;
    for (unsigned i=0; cycles<3; ++i) {
        unsigned before=wind_phrase.state;
        tick();
        if (before==MEMORY_SETTLE && wind_phrase.state==MEMORY_PLAY) ++cycles;
        assert(wind_phrase.seed==saved_seed && i<6500);
    }
    cherry_audio_set_wind_memory(0); tick();
    assert(wind_phrase.state==MEMORY_FREE);
    for (unsigned i=0; i<3000; ++i) tick();
    assert(wind_phrase.state==MEMORY_FREE && !wind_phrase.seed);
}

/* Release a tilted but otherwise stationary assembly in still air. The
 * opposing, pitch-dependent displacement below is mechanical feedback from
 * the support; there is no aerodynamic excitation or synthesized note. */
static void ring_release(void)
{
    const uint8_t notes[CHIME_COUNT]={86,90,93,98,100,102};
    for (int direction=-1; direction<=1; ++direction) {
        wind_init(73);
        wind_tune(notes);
        ChimePose pose={0};
        pose.ring_tilt_x=.12f*direction;
        for (unsigned i=0; i<1500; ++i) {
            unsigned a=0,b=0;
            assert(!wind_step(&pose,0,40,50,&a,&b,(i+1)*CHIME_STEP_MS));
            assert(!wind.pressure_x && !wind.pressure_z);
            if (!direction) {
                assert(!pose.ring_tilt_x && !pose.ring_tilt_z && !pose.clapper_x && !pose.sail_x);
                for (unsigned j=0; j<CHIME_COUNT; ++j) assert(!pose.tube_x[j] && !pose.tube_z[j]);
            } else if (i==74) {
                assert(pose.ring_tilt_x*direction>.02f && pose.ring_tilt_x*direction<.045f);
                assert(pose.clapper_x*direction<-.085f && pose.sail_x*direction<-.085f);
                for (unsigned j=0; j<CHIME_COUNT; ++j) assert(pose.tube_x[j]*direction<-.09f);
                assert(fabsf(pose.tube_x[5]-pose.tube_x[0])>.004f);
            }
        }
        assert(hypotf(pose.ring_tilt_x,pose.ring_tilt_z)<.0002f);
    }
}

/* Two straight gusts curve in opposite directions across the ring. Measure
 * relative motion at the outside edges, before a clapper strike can move a
 * shaft, and again as those shafts swing back after the gust ends. */
static void gust_cross_flow(void)
{
    const uint8_t notes[CHIME_COUNT]={86,90,93,98,100,102};
    const unsigned seeds[]={9452+9*7919,9452+5*7919};
    float first[2];
    for (unsigned run=0; run<2; ++run) {
        ChimePose pose={0};
        wind_init(seeds[run]); wind_tune(notes);
        unsigned side=0;
        float previous=0.f;
        for (unsigned tick=1; tick<=140; ++tick) {
            unsigned a,b;
            unsigned hit=wind_step(&pose,43,40,50,&a,&b,tick*CHIME_STEP_MS);
            assert(!wind.veer);
            if (tick==1) {
                float best=-2.f;
                for (unsigned i=0;i<CHIME_COUNT;++i) {
                    float cross=chime_unit_z[i]*wind.drive_x-chime_unit_x[i]*wind.drive_z;
                    if (cross>best) {best=cross; side=i;}
                }
            }
            unsigned opposite=(side+3u)%CHIME_COUNT;
            float cross=(pose.tube_z[side]-pose.tube_z[opposite])*wind.drive_x
                        -(pose.tube_x[side]-pose.tube_x[opposite])*wind.drive_z;
            if (tick<=40) assert(!hit && fabsf(cross-previous)<.005f);
            if (tick==40) { first[run]=cross; assert(fabsf(cross)>.025f); }
            if (tick==140) assert(cross*first[run]<-.0005f);
            previous=cross;
        }
    }
    assert(first[0]*first[1]<0.f);
}

static void gust_spacing(void)
{
    const unsigned settings[]={0,24,40,100};
    const uint8_t tune[CHIME_COUNT]={86,90,93,98,100,102};
    unsigned earlier[240]={0};
    for (unsigned k=0; k<sizeof settings/sizeof settings[0]; ++k) {
        unsigned spacing=settings[k], base=lull_length(spacing);
        unsigned starts=0,last=0,total=0,close=0,longest=0,wide=0,groups=0,close_run=0;
        ChimePose pose={0};
        wind_init(65291u); wind_tune(tune);
        for (unsigned t=1; starts<=240; ++t) {
            unsigned a,b;
            wind_step(&pose,43,spacing,50,&a,&b,t*CHIME_STEP_MS);
            if (wind.gust_step!=1u) continue;
            if (last) {
                unsigned gap=t-last;
                assert(!k || gap>earlier[starts-1u]);
                earlier[starts-1u]=gap;
                if (gap>longest) longest=gap;
                total+=gap;
            } else assert(t==1u);
            if (wind.lull_scale<60u) {
                ++close; ++close_run; assert(close_run<=2u);
                if (close_run==2u) ++groups;
            } else close_run=0;
            if (wind.lull_scale>160u) ++wide;
            last=t; ++starts;
        }
        double average=total/240.;
        double expected=68.5 + 1.10*base;
        assert(average>.94*expected && average<1.06*expected);
        assert(close>35u && wide>30u && groups>10u);
        assert(longest*CHIME_STEP_MS<17000u);
        if (spacing==0) assert(longest*CHIME_STEP_MS<1900u);
    }
}

int main(void)
{
    gust_spacing();
    gust_cross_flow();
    ring_release();
    zero_is_free();
    unsigned seed=with_brush();
    lock(seed); partial(); controls(seed);
    puts("Rest seams, free wind, probability, live tuning, cap, pause and hand strikes verified.");
}
