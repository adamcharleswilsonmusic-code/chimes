/* SPDX-License-Identifier: GPL-3.0-only */
/* Isolate one identical physical impact at different positions on the tube.
 * Including the DSP gives the fixture its precise contact entry point without
 * adding a simulated-impact API to the playing instrument. */
#include "../firmware/src/dsp/cherry_audio.c"
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

typedef struct { StrikeNoise a,b; } NoiseState;

static float lever_for(unsigned note, float fraction)
{
    float y=chime_head_y(note)-fraction*chime_tube_length(note);
    return (CHIME_SUSPENSION_Y-y)/(CHIME_SUSPENSION_Y-CHIME_CLAPPER_Y);
}

static double at_contact(unsigned voice, float fraction, unsigned mix, NoiseState *state)
{
    const unsigned frames=11025;
    static int32_t samples[2*11025];
    uint8_t tuned[CHIME_COUNT]={5,5,9,10,12,14};
    cherry_audio_init(73);
    cherry_audio_set_chimes(tuned);
    cherry_audio_set_wind(0,40,50);
    cherry_audio_set_voice(voice);
    cherry_audio_set_noise(mix,50);
    cherry_audio_render(samples,256,4096);
    assert(branch_notes[0] == branch_notes[1]);
    strike_brush(0,1,68,1.f,lever_for(branch_notes[0],fraction));
    state->a=noise_branches[0]; state->b=noise_branches[1];
    cherry_audio_render(samples,frames,4096);
    double power=0.;
    for (unsigned i=0; i<2*frames; ++i) power+=(double)samples[i]*samples[i];
    return power;
}

int main(void)
{
    for (unsigned note=CHERRY_LOWEST_NOTE; note<=CHERRY_HIGHEST_NOTE; ++note) {
        assert(fabsf(brush_coupling(note,lever_for(note,.224f))-.76f)<1e-6f);
        assert(fabsf(brush_coupling(note,lever_for(note,.776f))-.76f)<1e-6f);
        for (unsigned i=0; i<=100; ++i) {
            float gain=brush_coupling(note,lever_for(note,.01f*i));
            assert(gain>=.759999f && gain<=1.f);
        }
    }
    /* A shared contact height lies on different parts of unequal tubes. */
    float h=lever_for(60,.224f);
    assert(brush_coupling(60,h)+.035f < brush_coupling(84,h));
    for (unsigned v=0; v<CHERRY_VOICES; ++v) {
        NoiseState center_noise, node_noise;
        double center=at_contact(v,.5f,0,&center_noise);
        double node=at_contact(v,.224f,0,&node_noise);
        double db=10.*log10(node/center);
        assert(db < -2.0 && db > -2.7);
        at_contact(v,.5f,70,&center_noise);
        at_contact(v,.224f,70,&node_noise);
        assert(center_noise.a.remaining && center_noise.b.remaining);
        assert(!memcmp(&center_noise,&node_noise,sizeof center_noise));
        printf("Voice %u: node vs center %.2f dB; both contact-noise envelopes unchanged.\n",v,db);
    }
    return 0;
}
