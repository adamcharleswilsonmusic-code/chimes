/* SPDX-License-Identifier: GPL-3.0-only */
#include <assert.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "../firmware/src/dsp/cherry_audio.h"

/* Each gust produces an isolated physical impact on the same tube. Every
 * material is measured directly at the performance output. */
typedef struct { unsigned wind, variation, velocity; } ImpactFixture;
enum { SEED = 179745, FRAMES = CHERRY_SAMPLE_RATE / 3u };
static int32_t full[2*FRAMES], take[2*FRAMES];
static int32_t block[2*353];

static void prepare(unsigned voice, const ImpactFixture *hit, unsigned cap, unsigned noise)
{
    cherry_audio_init(SEED);
    cherry_audio_set_chimes(chime_default_degrees);
    cherry_audio_set_voice(voice);
    cherry_audio_set_wind(hit->wind, 0, hit->variation);
    cherry_audio_set_max_velocity(cap);
    cherry_audio_set_noise(noise, 58);
}

static unsigned first_hit(const ImpactFixture *hit)
{
    prepare(0, hit, 127, 0);
    CherrySnapshot s;
    for (unsigned i=0; i<600; ++i) {
        cherry_audio_render(block, i%5 == 4u ? 352u : 353u, 4096);
        cherry_audio_snapshot(&s);
        if (s.hit_ms[0]) {
            assert(s.hit_ms[0] == s.now_ms && s.hit_strength[0] == hit->velocity);
            return i+1;
        }
    }
    assert(!"Expected the first wind contact on tube zero");
    return 0;
}

static double render(int32_t *out, unsigned voice, const ImpactFixture *hit, unsigned cap,
                     unsigned steps, unsigned noise, int mute_after_hit)
{
    prepare(voice, hit, cap, noise);
    for (unsigned i=0; i<steps; ++i)
        cherry_audio_render(block, i%5 == 4u ? 352u : 353u, 4096);
    cherry_audio_set_wind(0, 0, 30);
    if (mute_after_hit) cherry_audio_set_max_velocity(0);
    cherry_audio_render(out, FRAMES, 4096);
    double sum = 0.;
    for (unsigned i=0; i<2u*FRAMES; ++i) sum += (double)out[i]*out[i];
    return sum / (2u*FRAMES);
}

int main(void)
{
    const ImpactFixture hits[] = {{1,20,18},{15,35,58},{100,100,127}};
    const unsigned caps[] = {127,96,65,32,1,0};
    unsigned steps[3];
    for (unsigned i=0; i<3; ++i) steps[i] = first_hit(&hits[i]);
    for (unsigned v=0; v<CHERRY_VOICES; ++v) {
        double powers[3][6];
        for (unsigned i=0; i<3; ++i) {
            double full_power = render(full, v, &hits[i], 127, steps[i], 0, 0);
            assert(full_power > 0.);
            for (unsigned j=0; j<6; ++j) {
                double level = render(take, v, &hits[i], caps[j], steps[i], 0, 0);
                powers[i][j] = level;
                if (j == 0 || (i == 0 && caps[j] >= 65))
                    assert(!memcmp(full, take, sizeof full));
                if (!caps[j]) assert(level == 0.);
                else assert(level > 0. && level <= full_power*1.00001);
            }
        }
        printf("voice %u, strong strike at 127/96/65/32/1 in dB relative to full:", v);
        for (unsigned j=0; j<5; ++j) {
            printf(" %5.1f",10.*log10(powers[2][j]/powers[2][0]));
            if (j) assert(10.*log10(powers[2][j-1]/powers[2][j]) > 3.);
            assert(powers[2][j] >= powers[1][j]*.99);
            assert(powers[1][j] >= powers[0][j]*.99);
        }
        printf("; medium at 65: %.1f dB\n",10.*log10(powers[1][2]/powers[1][0]));
        render(full, v, &hits[2], 127, steps[2], 90, 0);
        render(take, v, &hits[2], 127, steps[2], 90, 1);
        assert(!memcmp(full, take, sizeof full)); /* preserve already-excited noise and tone tails */
        assert(render(take, v, &hits[2], 0, steps[2], 90, 0) == 0.);
    }
    puts("Velocity response, whisper preservation, wind mute and ringing-tail checks passed.");
    return 0;
}
