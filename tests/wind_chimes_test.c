/* SPDX-License-Identifier: GPL-3.0-only */
#include <assert.h>
#include <math.h>
#include <stdint.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include "../firmware/src/dsp/cherry_audio.h"

static int32_t audio[2*441];

typedef struct {
    unsigned count, pairs, answers, seen, swung, longest_gap, hardest;
    unsigned quick_answers, late_answers, three_pitches, three_attacks, long_lull_ms, pair_replies, four_attacks;
    double sum, squares;
} Contacts;

static void start(unsigned seed, unsigned strength, unsigned spacing, unsigned variation)
{
    cherry_audio_init(seed);
    cherry_audio_set_chimes(chime_default_degrees);
    cherry_audio_set_wind(strength, spacing, variation);
}

static Contacts measure_voicing(unsigned seed, unsigned strength, unsigned spacing, unsigned variation,
                                unsigned seconds, const uint8_t degrees[CHIME_COUNT])
{
    start(seed, strength, spacing, variation);
    cherry_audio_set_chimes(degrees);
    Contacts hits = {0};
    unsigned last = 0, last_pair[CHIME_COUNT]={0}, any_pair=0, run_mask=0, run_attacks=0, run_start=0;
    unsigned last_three[3] = {0};
    CherrySnapshot previous = {0};
    for (unsigned tick = 0; tick < seconds*125; ++tick) {
        /* Reach each 8 ms sample boundary with exactly one motion step. */
        cherry_audio_render(audio, tick % 5u == 4u ? 352u : 353u, 4096);
        CherrySnapshot current;
        cherry_audio_snapshot(&current);
        assert(current.now_ms == (tick+1u)*8u);
        float x = current.motion.clapper_x, z = current.motion.clapper_z;
        assert(isfinite(x) && isfinite(z) && x*x+z*z < .89f*.89f);
        ChimePose *p = &current.motion;
        int pair = p->pair_ms == current.now_ms;
        unsigned impacted = 0;
        for (unsigned i = 0; i < CHIME_COUNT; ++i) {
            float k = p->tube_x[i]*p->tube_x[i] + p->tube_z[i]*p->tube_z[i];
            assert(isfinite(k) && k < .80f*.80f);
            /* A gentle isolated gust moves all the tubes before a strike. */
            if (!hits.count && k > .00001f) hits.swung |= 1u << i;
            if (current.hit_ms[i] == previous.hit_ms[i]) continue;
            assert(current.hit_ms[i] == current.now_ms);
            if (!pair) {
                float dx = x-chime_rest_x(i)-p->tube_x[i], dz = z-chime_rest_z(i)-p->tube_z[i];
                assert(fabsf(sqrtf(dx*dx+dz*dz) - CHIME_CLAPPER_RADIUS - CHIME_TUBE_RADIUS) < .001f);
            }
            unsigned v = current.hit_strength[i];
            assert(v > 0 && v <= (pair ? 62u : 127u));
            impacted |= 1u << i;
            ++hits.count;
            hits.seen |= 1u << i;
            if (v > hits.hardest) hits.hardest = v;
            hits.sum += v;
            hits.squares += v*v;
        }
        if (pair) {
            unsigned a=p->pair_a, b=p->pair_b;
            float t=p->pair_lever;
            assert(b == (a+1u)%CHIME_COUNT && impacted == ((1u<<a)|(1u<<b)));
            float dx=chime_rest_x(b)-chime_rest_x(a)+t*(p->tube_x[b]-p->tube_x[a]);
            float dz=chime_rest_z(b)-chime_rest_z(a)+t*(p->tube_z[b]-p->tube_z[a]);
            assert(fabsf(sqrtf(dx*dx+dz*dz)-2.f*CHIME_TUBE_RADIUS)<.002f);
            float y=CHIME_SUSPENSION_Y-t*(CHIME_SUSPENSION_Y-CHIME_CLAPPER_Y);
            assert(y >= chime_foot_y(current.chime_notes[a])+34.99f && y <= chime_head_y(current.chime_notes[a])-29.99f);
            assert(y >= chime_foot_y(current.chime_notes[b])+34.99f && y <= chime_head_y(current.chime_notes[b])-29.99f);
            for (unsigned j=0; j<2; ++j) {
                unsigned tube=j ? b : a;
                float cosine=chime_swing_cosine(p->tube_x[tube],p->tube_z[tube]);
                float foot=CHIME_SUSPENSION_Y-(CHIME_SUSPENSION_Y-chime_foot_y(current.chime_notes[tube]))*cosine;
                assert(y>=foot+21.f);
            }
            if (last_pair[a]) assert(current.now_ms-last_pair[a]>=320u);
            if (any_pair && current.now_ms-any_pair<=500u && current.now_ms-last_pair[a]>500u) ++hits.pair_replies;
            last_pair[a]=any_pair=current.now_ms;
            ++hits.pairs;
            if (last && current.now_ms-last < 448u) {
                unsigned gap=current.now_ms-last;
                ++hits.answers;
                if (gap<=152u) ++hits.quick_answers;
                if (gap>=208u) ++hits.late_answers;
            }
        }
        if (impacted) {
            unsigned gap = current.now_ms-last;
            if (last) assert(gap >= 80u);
            if (last_three[2]) assert(current.now_ms-last_three[2] >= 240u);
            last_three[2]=last_three[1]; last_three[1]=last_three[0]; last_three[0]=current.now_ms;
            if (!last || gap>256u || current.now_ms-run_start>500u) {
                run_mask=0; run_attacks=0; run_start=current.now_ms;
            }
            unsigned before=(unsigned)__builtin_popcount(run_mask);
            run_mask |= impacted;
            if (before<3u && __builtin_popcount(run_mask)>=3) ++hits.three_pitches;
            if (++run_attacks==3u) ++hits.three_attacks;
            if (run_attacks==4u) ++hits.four_attacks;
            if (last && gap>3000u) hits.long_lull_ms+=gap;
            if (last && gap > hits.longest_gap) hits.longest_gap = gap;
            last = current.now_ms;
        }
        previous = current;
    }
    return hits;
}

static Contacts measure_seed(unsigned seed, unsigned strength, unsigned spacing, unsigned variation, unsigned seconds)
{
    return measure_voicing(seed,strength,spacing,variation,seconds,chime_default_degrees);
}

static Contacts measure(unsigned strength, unsigned spacing, unsigned variation, unsigned seconds)
{
    return measure_seed(9452, strength, spacing, variation, seconds);
}

static double spread(Contacts c)
{
    double mean = c.sum / c.count;
    return sqrt(c.squares / c.count - mean*mean);
}

static void pitch_limits(void)
{
    const unsigned masks[] = {0x295,0x4a9,0xab5,0x5ad,0x295,0x48d,0x085,0x8d5};
    for (unsigned root=0; root<12; ++root) {
        for (unsigned scale=0; scale<CHIME_MODE_COUNT; ++scale) {
            unsigned limit = cherry_chime_max_degree(root, scale), previous = 0;
            assert(limit <= CHIME_DEGREE_MAX);
            for (unsigned i=0; i<=limit; ++i) {
                unsigned note = cherry_chime_note(root, scale, i);
                assert(note >= 36 && note <= 108 && note > previous);
                assert(masks[scale] & (1u << ((note-root)%12u)));
                previous = note;
            }
            assert(cherry_chime_note(root, scale, limit+8) == previous);
        }
    }
}

static void chord_voicings(void)
{
    const uint8_t intervals[][CHIME_COUNT] = {
        {0,7,12,16,21,26}, {0,7,10,15,19,26}, {0,7,12,14,19,24}, {0,7,11,16,18,26}
    };
    const char *names[] = {"Major 6/9", "Minor 9", "Sus2", "Major 9 #11"};
    start(7461, 0, 40, 50);
    CherryParams p = CHERRY_DEFAULT_PARAMS;
    for (unsigned key=0; key<12; ++key) {
        p.key = key;
        for (unsigned mode=CHIME_FIRST_CHORD; mode<CHIME_MODE_COUNT; ++mode) {
            p.scale = mode;
            cherry_audio_set(&p); /* selecting alone supplies the full voicing */
            cherry_audio_render(audio, 1, 4096);
            CherrySnapshot now;
            cherry_audio_snapshot(&now);
            const uint8_t *degrees = cherry_chime_default_degrees(mode);
            assert(!strcmp(names[mode-CHIME_FIRST_CHORD], cherry_chime_mode_name(mode)));
            for (unsigned i=0; i<CHIME_COUNT; ++i) {
                unsigned expected = 48u+key+intervals[mode-CHIME_FIRST_CHORD][i];
                assert(now.chime_notes[i] == expected);
                assert(cherry_chime_note(key, mode, degrees[i]) == expected);
            }
            uint8_t edited[CHIME_COUNT];
            memcpy(edited, degrees, CHIME_COUNT);
            --edited[2];
            cherry_audio_set_chimes(edited);
            cherry_audio_render(audio, 1, 4096);
            cherry_audio_snapshot(&now);
            for (unsigned i=0; i<CHIME_COUNT; ++i)
                assert(now.chime_notes[i] == cherry_chime_note(key, mode, edited[i]));
            /* Recall may change tonic, mode and six custom degrees at once. */
            p.key = (key+1)%12;
            p.scale = CHIME_MINOR_PENTATONIC;
            cherry_audio_set_tuning(&p, edited);
            p.key = key; p.scale = mode;
            cherry_audio_set_tuning(&p, edited);
            cherry_audio_render(audio, 1, 4096);
            cherry_audio_snapshot(&now);
            assert(now.chime_notes[2] == cherry_chime_note(key, mode, edited[2]));
            assert(now.chime_notes[2] < 48u+key+intervals[mode-CHIME_FIRST_CHORD][2]);
        }
    }
}

static void chord_root_octaves(void)
{
    const int stock[][CHIME_COUNT] = {
        {0,7,12,16,21,26}, {0,7,10,15,19,26}, {0,7,12,14,19,24}, {0,7,11,16,18,26}
    };
    start(51, 0, 0, 0);
    CherryParams p = CHERRY_DEFAULT_PARAMS;
    CherrySnapshot now;
    for (unsigned m=CHIME_FIRST_CHORD; m<CHIME_MODE_COUNT; ++m) {
        p.scale = m;
        const uint8_t *factory = cherry_chime_default_degrees(m);
        for (unsigned edit=0; edit<2; ++edit) {
            uint8_t degrees[CHIME_COUNT];
            int intervals[CHIME_COUNT];
            memcpy(degrees, factory, sizeof degrees);
            memcpy(intervals, stock[m-CHIME_FIRST_CHORD], sizeof intervals);
            if (edit) {
                /* Crossed tubes and a below-root pitch. Bounds must consider
                 * every tube, including ones in the middle of the array. */
                degrees[2] = factory[5]+1;
                degrees[3] = 0;
                intervals[2] = cherry_chime_note(48, m, degrees[2])-48;
                intervals[3] = -12;
            }
            int low=36, high=108;
            for (unsigned i=0; i<CHIME_COUNT; ++i) {
                if (36-intervals[i]>low) low=36-intervals[i];
                if (108-intervals[i]<high) high=108-intervals[i];
            }
            assert(cherry_chord_fit_root(m, degrees, -100) == low);
            assert(cherry_chord_fit_root(m, degrees, 150) == high);
            for (int key=36; key<=108; ++key) {
                int expected_root=key<low?low:key>high?high:key;
                assert(cherry_chord_fit_root(m, degrees, key) == expected_root);
                p.key=(uint8_t)key;
                cherry_audio_set_tuning(&p, degrees);
                cherry_audio_render(audio, 1, 4096);
                cherry_audio_snapshot(&now);
                for (unsigned i=0; i<CHIME_COUNT; ++i)
                    assert(now.chime_notes[i] == expected_root+intervals[i]);
            }
        }
        for (unsigned key=36; key<=108; ++key) {
            unsigned low=cherry_chime_min_degree(key,m), high=cherry_chime_max_degree(key,m), previous=0;
            assert(low<=high);
            for (unsigned degree=low; degree<=high; ++degree) {
                unsigned n=cherry_chime_note(key,m,degree);
                assert(n>=36 && n<=108 && n>previous);
                previous=n;
            }
        }
    }
    /* C2 root and C8 tube exercise the highest six-tone degree index. */
    p.key=36; p.scale=CHIME_MAJOR_9_SHARP_11;
    uint8_t wide[CHIME_COUNT]={6,10,11,14,15,42};
    cherry_audio_set_tuning(&p,wide);
    cherry_audio_render(audio,1,4096);
    cherry_audio_snapshot(&now);
    assert(now.chime_notes[0]==36 && now.chime_notes[5]==108);
    uint8_t previous[CHIME_COUNT]; memcpy(previous,now.chime_notes,sizeof previous);
    wide[0]=0; /* One octave below root through six above exceeds C2–C8. */
    assert(cherry_chord_fit_root(p.scale,wide,36)==CHERRY_RANGE_AUTO);
    cherry_audio_set_tuning(&p,wide);
    cherry_audio_render(audio,1,4096);
    cherry_audio_snapshot(&now);
    assert(!memcmp(previous,now.chime_notes,sizeof previous));
}

static void manual_and_tuning(void)
{
    start(10243, 100, 0, 100);
    CherryParams p = CHERRY_DEFAULT_PARAMS;
    for (unsigned i=0; i<100; ++i) cherry_audio_render(audio, 441, 4096);
    p.running = 0;
    cherry_audio_set_max_velocity(0); /* Manual tuning previews and MIDI share this path. */
    cherry_audio_set(&p);
    cherry_audio_render(audio, 44, 4096);
    CherrySnapshot base, after;
    cherry_audio_snapshot(&base);
    for (unsigned i=0; i<300; ++i) cherry_audio_render(audio, 441, 4096);
    cherry_audio_snapshot(&after);
    assert(!memcmp(after.hit_ms, base.hit_ms, sizeof base.hit_ms));
    uint8_t degrees[CHIME_COUNT];
    memcpy(degrees, chime_default_degrees, sizeof degrees);
    degrees[0] = 14;
    cherry_audio_set_chimes(degrees);
    cherry_audio_render(audio, 1, 4096);
    cherry_audio_snapshot(&after);
    for (unsigned i=1; i<CHIME_COUNT; ++i) assert(base.chime_notes[i] == after.chime_notes[i]);
    assert(base.chime_notes[0] != after.chime_notes[0]);
    p.key = 8;
    p.scale = 3;
    cherry_audio_set(&p);
    for (unsigned voice=0; voice<CHERRY_VOICES; ++voice) {
        cherry_audio_set_voice(voice);
        unsigned tube = voice % CHIME_COUNT;
        cherry_audio_pluck(tube, 37+voice*9);
        cherry_audio_render(audio, 441, 4096);
        cherry_audio_snapshot(&after);
        assert(after.hit_strength[tube] == 37+voice*9);
        for (unsigned i=0; i<CHIME_COUNT; ++i)
            assert(after.chime_notes[i] == cherry_chime_note(p.key, p.scale, degrees[i]));
        unsigned left=0, right=0;
        for (unsigned i=0; i<441; ++i) {
            left |= audio[2*i] != 0;
            right |= audio[2*i+1] != 0;
        }
        assert(left && right);
    }
}

/* One 600 ms gust, then no driven wind. Look for significant swings on
 * opposite sides of rest before damping eventually brings the tubes still. */
static void coast_after_gust(void)
{
    unsigned still_moving=0, crossed_rest=0;
    for (unsigned k=0;k<12;++k) {
        start(9452u+0x9e3779b9u*k,43,40,50);
        CherrySnapshot s;
        float axis_x[CHIME_COUNT],axis_z[CHIME_COUNT];
        int sign[CHIME_COUNT]={0}, swings[CHIME_COUNT]={0};
        unsigned moving_mask=0, hit_count=0;
        for (unsigned t=0;t<1500;++t) {
            if (t==75) cherry_audio_set_wind(0,40,50);
            cherry_audio_render(audio,t%5u==4u?352u:353u,4096);
            cherry_audio_snapshot(&s);
            if (t==74) {
                for (unsigned i=0;i<CHIME_COUNT;++i) {
                    float x=s.motion.tube_x[i],z=s.motion.tube_z[i],norm=hypotf(x,z);
                    assert(norm>.001f);
                    axis_x[i]=x/norm; axis_z[i]=z/norm;
                }
            }
            if (t<75) continue;
            for (unsigned i=0;i<CHIME_COUNT;++i) {
                if (s.hit_ms[i]==s.now_ms) ++hit_count;
                float x=s.motion.tube_x[i],z=s.motion.tube_z[i];
                float travel=x*axis_x[i]+z*axis_z[i];
                int side=(travel>.022f)-(travel<-.022f);
                if (side && sign[i] && side!=sign[i]) ++swings[i];
                if (side) sign[i]=side;
                if (t>=75+250 && t<75+375 && x*x+z*z>.022f*.022f) moving_mask|=1u<<i;
                if (t==1499) assert(x*x+z*z<.006f*.006f);
            }
        }
        assert(!hit_count);
        for (unsigned i=0;i<CHIME_COUNT;++i) {
            still_moving+=(moving_mask>>i)&1u;
            if (swings[i]>=3) ++crossed_rest;
        }
    }
    assert(still_moving>=48 && crossed_rest>=40);
}

static void velocity_ceiling(void)
{
    enum { STEPS = 5000 };
    static struct { ChimePose pose; uint8_t hit[CHIME_COUNT]; } reference[STEPS];
    const unsigned limits[] = {127u, 255u, 71u, 32u, 0u};
    for (unsigned pass=0; pass<sizeof limits/sizeof limits[0]; ++pass) {
        unsigned limit = limits[pass];
        start(9452, 85, 0, 50);
        if (pass) cherry_audio_set_max_velocity(limit);
        if (limit > 127u) limit = 127u;

        unsigned pairs = 0, hard = 0;
        for (unsigned t=0; t<STEPS; ++t) {
            cherry_audio_render(audio, t%5u == 4u ? 352u : 353u, 4096);
            CherrySnapshot now;
            cherry_audio_snapshot(&now);
            if (!pass) {
                reference[t].pose = now.motion;
                /* Snapshot both partners before checking the 5-to-0 edge. */
                for (unsigned i=0; i<CHIME_COUNT; ++i)
                    reference[t].hit[i] = now.hit_ms[i] == now.now_ms ? now.hit_strength[i] : 0u;
            } else assert(!memcmp(&now.motion, &reference[t].pose, sizeof now.motion));
            int pair = now.motion.pair_ms == now.now_ms;
            if (pair) ++pairs;
            for (unsigned i=0; i<CHIME_COUNT; ++i) {
                unsigned hit = now.hit_ms[i] == now.now_ms ? now.hit_strength[i] : 0u;
                unsigned expected = reference[t].hit[i];
                if (expected > limit) { expected = limit; ++hard; }
                if (pair && i == now.motion.pair_b) {
                    unsigned first = reference[t].hit[now.motion.pair_a];
                    if (first > limit) first = limit;
                    expected = (3u*first+2u)/4u;
                }
                assert(hit == expected);
            }
        }
        assert(pairs > 0);
        if (limit < 127) assert(hard > 0);
    }
}

/* A same-gust brush produces two simultaneous vibrating tubes a little
 * after the first strike. The delay is set by their travel, not a timer. */
static void gentle_clusters(void)
{
    const unsigned strengths[] = {15,43};
    for (unsigned k=0; k<2; ++k) {
        unsigned pairs=0, answers=0, early=0, late=0, singles=0, longest=0;
        unsigned three_pitches=0, three_attacks=0, four_attacks=0, pair_replies=0, lulls=0;
        for (unsigned i=0; i<8; ++i) {
            Contacts c=measure_voicing(9452u+i*7919u,strengths[k],40,50,90,chime_pearled_degrees);
            pairs+=c.pairs; answers+=c.answers; singles+=c.count-2u*c.pairs;
            early+=c.quick_answers; late+=c.late_answers;
            three_pitches+=c.three_pitches; three_attacks+=c.three_attacks; lulls+=c.long_lull_ms;
            pair_replies+=c.pair_replies; four_attacks+=c.four_attacks;
            if (c.longest_gap>longest) longest=c.longest_gap;
        }
        double per_min=pairs/12.;
        assert(per_min>(k?16.:6.) && per_min<(k?25.:15.));
        assert(answers>.85*pairs && early && late);
        double share=(double)pairs/(pairs+singles);
        assert(share>(k?.30:.24) && share<.5 && longest>3000u && lulls>8*90000*.42);
        if (k) assert(three_pitches>12u*12u && three_attacks>5u*12u && four_attacks>=6u && pair_replies>=24u);
        printf("Wind %u: %.1f brushes/min; %u three-pitch bursts, %u three-onset bursts in 12 minutes.\n",
               strengths[k],per_min,three_pitches,three_attacks);
    }
}

static void shared_gust_motion(void)
{
    const uint8_t bright[CHIME_COUNT]={20,22,23,25,26,27}; /* D6 through F#7 */
    const uint8_t expected[CHIME_COUNT]={86,90,93,98,100,102};
    for (unsigned high=0; high<2; ++high) for (unsigned setting=0; setting<2; ++setting) {
        unsigned strength=setting ? 43u : 15u, on_time=0, along=0, trials=0;
        double peak_sum=0;
        for (unsigned seed=0; seed<16; ++seed) {
            start(9452u+7919u*seed,strength,40,50);
            cherry_audio_set_chimes(high ? bright : chime_default_degrees);
            float peak[CHIME_COUNT]={0};
            int onset[CHIME_COUNT]={0}, clapper=0;
            for (unsigned t=1; t<=200; ++t) {
                cherry_audio_render(audio,t%5u==0 ? 352u : 353u,4096);
                CherrySnapshot s;
                cherry_audio_snapshot(&s);
                ChimePose *p=&s.motion;
                if (high && t==1u) assert(!memcmp(s.chime_notes,expected,sizeof expected));
                if (!clapper && hypotf(p->clapper_x,p->clapper_z)>.025f) clapper=(int)t;
                for (unsigned i=0;i<CHIME_COUNT;++i) {
                    float r=hypotf(p->tube_x[i],p->tube_z[i]);
                    if (r>peak[i]) peak[i]=r;
                    if (!onset[i] && r>.025f) onset[i]=(int)t;
                    if (t==40 && p->clapper_x*p->tube_x[i]+p->clapper_z*p->tube_z[i]>0.f) ++along;
                }
            }
            for (unsigned i=0;i<CHIME_COUNT;++i) {
                assert(clapper && onset[i]);
                on_time+=abs(onset[i]-clapper)<=16;
                peak_sum+=peak[i]; ++trials;
            }
        }
        assert(on_time>=.9*trials && along>=.95*trials);
        assert(peak_sum/trials>(setting ? .21 : .13));
        printf("%s tuning at Wind %u: mean shaft excursion %.3f, %u/%u within 128 ms of the clapper.\n",
               high?"High":"Original",strength,peak_sum/trials,on_time,trials);
    }
    Contacts quiet=measure_voicing(9452,15,40,50,180,bright);
    Contacts normal=measure_voicing(9452,43,40,50,180,bright);
    assert(quiet.pairs && normal.answers>=6 && normal.longest_gap>2800u);
}

static void suspension_rock(void)
{
    double mean[2]={0};
    for (unsigned k=0; k<3; ++k) {
        unsigned strength=k==0 ? 15u : k==1 ? 43u : 100u;
        for (unsigned seed=0; seed<12; ++seed) {
            start(9452u+7919u*seed,strength,k==2 ? 0 : 40,k==2 ? 100 : 50);
            float peak=0; unsigned peak_at=0;
            for (unsigned t=0;t<(k==2 ? 4000u : 200u);++t) {
                cherry_audio_render(audio,t%5u==4u?352u:353u,4096);
                CherrySnapshot s; cherry_audio_snapshot(&s);
                float angle=hypotf(s.motion.ring_tilt_x,s.motion.ring_tilt_z);
                assert(angle<=CHIME_RING_TILT_LIMIT+.00001f);
                if (angle>peak) { peak=angle; peak_at=t; }
            }
            if (k<2) {
                assert(peak_at>75u && peak_at<145u);
                mean[k]+=peak/12.;
            }
        }
    }
    assert(mean[1]>.075 && mean[1]<.12 && mean[1]>1.3*mean[0]);
    printf("Suspension first-crest mean %.2f / %.2f degrees in light / default wind.\n",
           57.29578*mean[0],57.29578*mean[1]);
}

int main(void)
{
    pitch_limits();
    chord_voicings();
    chord_root_octaves();
    velocity_ceiling();
    coast_after_gust();
    manual_and_tuning();
    gentle_clusters();
    shared_gust_motion();
    suspension_rock();
    assert(!measure(0,0,100,4).count);
    /* A whisper at maximum spacing can brush without striking, but must
     * also be able to sound a genuinely quiet note without any variation. */
    unsigned whisper_onsets=0;
    for (unsigned seed = 1; seed <= 5; ++seed) {
        Contacts whisper = measure_seed(seed*3050931u, 1, 100, 0, 120);
        unsigned onsets=whisper.count-whisper.pairs; /* A brush sounds two tubes at once. */
        assert(onsets>0 && onsets<=16 && whisper.hardest<40);
        whisper_onsets+=onsets;
    }
    assert(whisper_onsets<=50); /* The quicker groups still leave long quiet periods. */
    assert(measure(100, 0, 100, 100).hardest == 127);
    Contacts low = measure(23,50,0,100), variable = measure(23,50,100,100);
    Contacts strong = measure(70,50,0,100), close = measure(70,0,50,100);
    Contacts spacious = measure(70,100,50,100);
    Contacts medium = measure(50,50,50,180);
    assert(medium.pairs >= 2 && medium.answers > 0 && 2*medium.pairs < medium.count);
    assert(medium.swung == 63 && medium.longest_gap > 2000u);
    assert(close.pairs > 0 && spacious.pairs > 0);
    assert(low.count > 10 && variable.count > 8 && strong.sum/strong.count > low.sum/low.count);
    assert(spread(variable) > 1.15*spread(low));
    assert(close.count > 3*spacious.count && spacious.longest_gap > 6000u);
    assert(strong.seen == 63 && close.seen == 63 && spacious.seen == 63);
    printf("100 s, close/wide spacing: %u/%u contacts; longest wide lull %.1f s. "
           "Velocity spread at 0/100 variation: %.1f/%.1f.\n",
           close.count, spacious.count, spacious.longest_gap*.001, spread(low), spread(variable));
    printf("Three minutes of moderate wind: %u notes, %u neighboring pairs, %u soft answers.\n",
           medium.count, medium.pairs, medium.answers);
    puts("Six-tube wind, shaft contact geometry, tuning, pause and manual strike checks passed.");
    return 0;
}
