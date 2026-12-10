/* SPDX-License-Identifier: GPL-3.0-only */
/* The player reads the recorded strikes directly from flash. Only the two
 * interpolation samples and the current IMA decoder state survive a span. */
#include "pearled_bank.h"

#define PEARLED_POLYPHONY 8u
#define PEARLED_FRAC 65536u

_Static_assert(PEARLED_SAMPLE_RATE == 24000u && CHERRY_SAMPLE_RATE == 44100u,
               "Recalculate the seven playback steps when changing sample rate");
_Static_assert(PEARLED_BLOCK_FRAMES == 2 * (PEARLED_BLOCK_BYTES - 4u) + 1u,
               "Expected mono IMA ADPCM with a predictor sample in each header");
_Static_assert(PEARLED_FIRST_NOTE == CHERRY_LOWEST_NOTE + 3u && PEARLED_NOTE_STEP == 6u &&
               PEARLED_FIRST_NOTE + (PEARLED_ROOT_COUNT-1u) * PEARLED_NOTE_STEP + 3u == CHERRY_HIGHEST_NOTE,
               "The sampled root zones must span the playable chimes");

typedef struct {
    const uint8_t *cursor;
    unsigned nibbles_left, frames_left;
    int predictor, index;
} PearledReader;

typedef struct {
    PearledReader reader;
    unsigned phase, step, remaining;
    int16_t a, b;
    float gain, pan_l, pan_r, last;
} PearledNote;
static PearledNote pearled_notes[PEARLED_POLYPHONY];
static unsigned pearled_active;
static float pearled_stolen_l, pearled_stolen_r, pearled_loss;
static uint16_t pearled_delta[89][8];

static void pearled_init(void)
{
    static const uint16_t steps[89] = {
        7,8,9,10,11,12,13,14,16,17,19,21,23,25,28,31,34,37,41,45,50,55,60,66,73,80,88,
        97,107,118,130,143,157,173,190,209,230,253,279,307,337,371,408,449,494,544,598,
        658,724,796,876,963,1060,1166,1282,1411,1552,1707,1878,2066,2272,2499,2749,
        3024,3327,3660,4026,4428,4871,5358,5894,6484,7132,7845,8630,9493,10442,11487,
        12635,13899,15289,16818,18500,20350,22385,24623,27086,29794,32767
    };
    for (unsigned i=0; i<89; ++i) {
        unsigned s=steps[i];
        for (unsigned k=0;k<8;++k)
            pearled_delta[i][k]=(s>>3) + (k&1 ? s>>2 : 0) + (k&2 ? s>>1 : 0) + (k&4 ? s : 0);
    }
    for (unsigned i=0;i<PEARLED_POLYPHONY;++i) pearled_notes[i].remaining=0;
    pearled_active=0;
    pearled_stolen_l=pearled_stolen_r=0.f;
    pearled_loss=1.f;
}

static int16_t pearled_next(PearledReader *r)
{
    static const int8_t index_change[8]={-1,-1,-1,-1,2,4,6,8};
    if (!r->frames_left) return (int16_t)r->predictor;
    --r->frames_left;
    if (!r->nibbles_left) {
        r->predictor=(int16_t)(r->cursor[0] | (unsigned)r->cursor[1]<<8);
        r->index=r->cursor[2]; /* independently validated 0..88 in each block */
        r->cursor+=4;
        r->nibbles_left=PEARLED_BLOCK_FRAMES-1u;
    } else {
        unsigned code=*r->cursor;
        if (r->nibbles_left & 1u) { code>>=4; ++r->cursor; } else code&=15u;
        --r->nibbles_left;
        int delta=pearled_delta[r->index][code&7u];
        int pcm=r->predictor + ((code&8u) ? -delta : delta);
        r->predictor=pcm>32767 ? 32767 : pcm< -32768 ? -32768 : pcm;
        int next=r->index+index_change[code&7u];
        r->index=next>88 ? 88 : next<0 ? 0 : next;
    }
    return (int16_t)r->predictor;
}

static void pearled_decay(unsigned decay)
{
    /* At 64 the recorded decay is untouched. Damping can add up to
     * 61 dB/s; the upper range reveals the tail by up to 3 dB/s. */
    float amount = 64.f-(float)decay;
    pearled_loss = amount>=0.f ? 1.f-(7.f/(64.f*CHERRY_SAMPLE_RATE))*amount :
                                 1.f-(.3454f/(36.f*CHERRY_SAMPLE_RATE))*amount;
}

static void pearled_strike(uint8_t note, uint8_t velocity, float pan, float excitation)
{
    /* Q16 steps are round(65536 * 24000/44100 * 2^(semitones/12)).
     * The division for the exact voice lifetime is a compile-time constant. */
#define RATE(s) {s, (uint32_t)(((uint64_t)(PEARLED_FRAMES-1u)*PEARLED_FRAC)/(s))+1u}
    static const struct { unsigned step, frames; } rates[7]={
        RATE(29991),RATE(31775),RATE(33664),RATE(35666),RATE(37787),RATE(40034),RATE(42414)
    };
#undef RATE
    if (note<CHERRY_LOWEST_NOTE) note=CHERRY_LOWEST_NOTE;
    if (note>CHERRY_HIGHEST_NOTE) note=CHERRY_HIGHEST_NOTE;
    unsigned zone=(note-CHERRY_LOWEST_NOTE)/PEARLED_NOTE_STEP;
    if (zone>=PEARLED_ROOT_COUNT) zone=PEARLED_ROOT_COUNT-1u;
    unsigned key=note+3u-(PEARLED_FIRST_NOTE+zone*PEARLED_NOTE_STEP);
    unsigned id=0;
    for (unsigned i=0;i<PEARLED_POLYPHONY;++i) {
        if (!pearled_notes[i].remaining) { id=i; break; }
        if (pearled_notes[i].reader.frames_left<pearled_notes[id].reader.frames_left) id=i;
    }
    PearledNote *v=&pearled_notes[id];
    if (v->remaining) {
        pearled_stolen_l+=v->last*v->pan_l;
        pearled_stolen_r+=v->last*v->pan_r;
    }
    v->reader.cursor=pearled_bank_data+zone*PEARLED_ROOT_BYTES;
    v->reader.frames_left=PEARLED_FRAMES;
    v->reader.nibbles_left=0;
    v->a=pearled_next(&v->reader);
    v->b=pearled_next(&v->reader);
    v->phase=0;
    v->step=rates[key].step;
    v->remaining=rates[key].frames;
    v->last=0;
    float touch=velocity*(1.f/96.f);
    v->gain=(.52f/32768.f)*touch*(.60f+.40f*touch)*excitation;
    float angle=(.19f+.62f*pan)*(TAU_F*.25f);
    v->pan_l=modal_sine(TAU_F*.25f-angle);
    v->pan_r=modal_sine(angle);
    pearled_active|=1u<<id;
}

static void pearled_mix_note(PearledNote *v, float *left,float *right,unsigned count)
{
    unsigned n=count<v->remaining ? count : v->remaining;
    unsigned phase=v->phase, step=v->step;
    /* Even a root pitched up three semitones advances <1 source frame per
     * output frame. Decode in one sequential pass into a bounded scratch. */
    int16_t window[SPAN_SIZE+2u];
    window[0]=v->a;
    window[1]=v->b;
    unsigned advance=(phase+n*step)>>16;
    for (unsigned i=0;i<advance;++i) window[i+2u]=pearled_next(&v->reader);
    float gain=v->gain;
    for (unsigned i=0;i<n;++i) {
        unsigned j=phase>>16;
        float sample=window[j]+(window[j+1u]-window[j])*((phase&65535u)*(1.f/65536.f));
        sample*=gain;
        if (v->remaining-i<128u) sample*=(v->remaining-i)*(1.f/128.f);
        left[i]+=sample*v->pan_l;
        right[i]+=sample*v->pan_r;
        v->last=sample;
        gain*=pearled_loss;
        phase+=step;
    }
    v->phase=phase&65535u;
    v->a=window[advance]; v->b=window[advance+1u];
    v->gain=gain;
    v->remaining-=n;
}

static unsigned pearled_mix(float *left,float *right,unsigned count)
{
    if (!pearled_active && !pearled_stolen_l && !pearled_stolen_r) return 0;
    for (unsigned i=0;i<PEARLED_POLYPHONY;++i) {
        if (!(pearled_active & (1u<<i))) continue;
        pearled_mix_note(&pearled_notes[i],left,right,count);
        if (!pearled_notes[i].remaining) pearled_active&=~(1u<<i);
    }
    if (pearled_stolen_l || pearled_stolen_r) {
        for (unsigned i=0;i<count;++i) {
            left[i]+=pearled_stolen_l; right[i]+=pearled_stolen_r;
            pearled_stolen_l*=.973f; pearled_stolen_r*=.973f;
        }
        if (pearled_stolen_l<1e-8f && pearled_stolen_l> -1e-8f) pearled_stolen_l=0;
        if (pearled_stolen_r<1e-8f && pearled_stolen_r> -1e-8f) pearled_stolen_r=0;
    }
    return 1;
}
