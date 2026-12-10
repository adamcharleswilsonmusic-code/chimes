/* SPDX-License-Identifier: GPL-3.0-only */
/* From the project root:
   cc -O2 -std=c11 tests/sound_palette_test.c firmware/src/dsp/cherry_audio.c firmware/src/dsp/cherry_fx.c -lm
   -o /tmp/rain-tree-sounds && /tmp/rain-tree-sounds The reference audio is the actual, gain-matched audition the
   musician selected. */
#include "../firmware/src/dsp/cherry_audio.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define REQUIRE(x)                                                                                           \
    do {                                                                                                     \
        if (!(x)) {                                                                                          \
            fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #x);                                          \
            exit(1);                                                                                         \
        }                                                                                                    \
    } while (0)
#define SR CHERRY_SAMPLE_RATE
#define TAU 6.2831853071795864769
#define COUNT(a) (sizeof(a) / sizeof((a)[0]))

static const char *const labels[] = {"01 Rain Resonator", "02 Nylon Harp", "03 Paper Koto",
                                     "04 Cedar Marimba",  "05 Glass Dew",  "07 Silk Bloom",
                                     "06 Thumb Piano"};
static const char *const names[] = {"Rain Resonator", "Nylon Harp", "Paper Koto", "Cedar Marimba", "Hollow Reed",
                                    "Silk Bloom", "Aluminum Tube", "Bamboo Chime", "Brass Tube",
                                    "Pearled Aluminum"};
static const unsigned reference_count = COUNT(labels);
static uint32_t le32(const unsigned char *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}
static double audition[SR], rendered[SR];
static int32_t stereo[2 * SR];

static void read_first_pluck(unsigned index)
{
    char path[180];
    snprintf(path, sizeof path, "previews/Sound Auditions/%s.wav", labels[index]);
    FILE *f = fopen(path, "rb");
    REQUIRE(f);
    unsigned char header[44];
    REQUIRE(fread(header, 1, sizeof header, f) == sizeof header);
    REQUIRE(!memcmp(header, "RIFF", 4) && !memcmp(header + 8, "WAVEfmt ", 8));
    REQUIRE(le32(header + 16) == 16 && header[20] == 1 && header[22] == 2);
    REQUIRE(le32(header + 24) == SR && header[34] == 16 && !memcmp(header + 36, "data", 4));
    REQUIRE(fseek(f, 4410 * 4, SEEK_CUR) == 0); /* First A3 at 0.100 s, by itself for 1.42 s. */
    for (unsigned i = 0; i < SR; ++i) {
        unsigned char s[4];
        REQUIRE(fread(s, 1, 4, f) == 4);
        int l = (int16_t)(s[0] | (s[1] << 8)), r = (int16_t)(s[2] | (s[3] << 8));
        audition[i] = (l + r) / 65536.;
    }
    fclose(f);
}
static CherryParams config(unsigned key, unsigned warmth, unsigned decay)
{
    CherryParams p = CHERRY_DEFAULT_PARAMS;
    p.key = key;
    p.scale = 3;
    p.rain = 0;
    p.running = 0;
    p.warmth = warmth;
    p.decay = decay;
    return p;
}
static void start(unsigned voice, const CherryParams *p)
{
    cherry_audio_init(736913u);
    cherry_audio_set(p);
    cherry_audio_set_voice(voice);
    cherry_audio_render(stereo, 4410, 4096);
}
static void render(unsigned voice, unsigned branch, unsigned velocity, CherryParams p)
{
    start(voice, &p);
    cherry_audio_pluck(branch, velocity);
    cherry_audio_render(stereo, SR, 4096);
    for (unsigned i = 0; i < SR; ++i)
        rendered[i] = (stereo[2 * i] + (double)stereo[2 * i + 1]) / 16777216.;
}
static double rms(const double *x, unsigned at, unsigned n)
{
    double energy = 0;
    for (unsigned i = at; i < at + n; ++i)
        energy += x[i] * x[i];
    return sqrt(energy / n);
}
static double brightness(const double *x)
{
    double e = 0, de = 0;
    for (unsigned i = 150; i < 2200; ++i) {
        double d = x[i] - x[i - 1];
        e += x[i] * x[i];
        de += d * d;
    }
    return de / e;
}
/* Hann-windowed complex projection. The same instrument features are inspected on
   the reference WAV and the firmware, independent of mastering gain and polarity. */
static void component(const double *x, unsigned n, unsigned start, double freq, double *re, double *im)
{
    *re = *im = 0;
    double step = TAU * freq / SR;
    for (unsigned i = 0; i < n; ++i) {
        double sample = x[start + i] * (.5 - .5 * cos(TAU * i / (n - 1)));
        *re += sample * cos(step * i);
        *im -= sample * sin(step * i);
    }
}
static double decibels(double ratio)
{
    return fmax(-48., 20 * log10(fmax(ratio, 1e-12)));
}
#define FEATURES 48
static void fingerprint(const double *x, double *f)
{
    /* Resolve the pitched pluck, string harmonics, inharmonic rim/wood modes,
       and the late amplitude profile. These give all seven examples a different identity. */
    const double ratios[] = {1.0, 1.5, 2.0, 2.70, 3.0, 3.98, 4.20, 5., 6.76, 7., 8.85, 9.73, 16.42};
    const unsigned starts[] = {0, 2700, 10200};
    unsigned nf = 0;
    for (unsigned k = 0; k < COUNT(starts); ++k) {
        double f0 = 0;
        for (unsigned j = 0; j < COUNT(ratios); ++j) {
            double re, im;
            component(x, 2048, starts[k], ratios[j] * 220., &re, &im);
            double mag = hypot(re, im);
            if (!j)
                f0 = mag;
            f[nf++] = decibels(mag / fmax(1e-12, f0));
        }
    }
    const unsigned env_starts[] = {0, 128, 500, 1200, 3000, 6500, 13000, 25000, 39000};
    double reference = rms(x, 500, 650);
    for (unsigned j = 0; j < COUNT(env_starts); ++j)
        f[nf++] = decibels(rms(x, env_starts[j], 650) / fmax(1e-12, reference));
    REQUIRE(nf == FEATURES);
}
static void voice_identity(void)
{
    double refs[COUNT(labels)][FEATURES], worst = 0;
    for (unsigned i = 0; i < reference_count; ++i) {
        read_first_pluck(i);
        fingerprint(audition, refs[i]);
    }
    for (unsigned v = 0; v < reference_count - 1; ++v) {
        render(v, 0, 57, config(9, 66, 64));
        double actual[FEATURES], distances[COUNT(labels)];
        fingerprint(rendered, actual);
        unsigned closest = 0;
        for (unsigned i = 0; i < reference_count; ++i) {
            double sum = 0;
            for (unsigned j = 0; j < FEATURES; ++j) {
                double d = actual[j] - refs[i][j];
                sum += d * d;
            }
            distances[i] = sqrt(sum / FEATURES);
            if (distances[i] < distances[closest])
                closest = i;
        }
        printf("%s: audition spectral/envelope distance %.2f dB; closest %s (%.2f).\n", labels[v],
               distances[v], labels[closest], distances[closest]);
        REQUIRE(closest == v);
        worst = fmax(worst, distances[v]);
    }
    REQUIRE(worst < 2.0);
}
static double partial(unsigned start, unsigned n, double ratio)
{
    double real, imaginary;
    component(rendered, n, start, 220.0*ratio, &real, &imaginary);
    return hypot(real, imaginary) / n;
}

static void hanging_materials(void)
{
    /* Compare equal-velocity A3 strikes. Ratios and relative envelopes are
       inspected in output PCM, including the common tone and master stages. */
    const double ratios[] = {5.213, 2.87, 2.54};
    double tails[3];
    for (unsigned i = 0; i < COUNT(ratios); ++i) {
        render(6+i, 0, 110, config(9, 66, 64));
        unsigned early = 176, n = 1100, late = i == 1 ? 2600 : 30000;
        double initial = partial(early, n, ratios[i]) / partial(early, n, 1);
        double final = partial(late, n, ratios[i]) / partial(late, n, 1);
        tails[i] = rms(rendered, 36000, 2800) / rms(rendered, 200, 2800);
        printf("%s: %.3fx partial %.1f dB at onset, %.1f dB later; 0.85 s tail %.1f dB.\n",
               names[6+i], ratios[i], decibels(initial), decibels(final), decibels(tails[i]));
        REQUIRE(initial > .1 && initial < 1);
        REQUIRE(final < initial*.85);
        if (i == 0) {
            double upper = partial(early, n, 8.402) / partial(early, n, 5.213);
            double upper_late = partial(late, n, 8.402) / partial(late, n, 5.213);
            REQUIRE(upper > .08 && upper_late < upper*.5);
        }
    }
    REQUIRE(tails[0] > .25 && tails[2] > .1);
    REQUIRE(tails[1] < .01);
}

static void check_tuning(void)
{
    const unsigned keys[] = {0, 5, 11};
    double worst = 0;
    for (unsigned v = 0; v < CHERRY_VOICES; ++v) {
        for (unsigned k = 0; k < COUNT(keys); ++k)
            for (unsigned b = 0; b < 8; ++b) {
                CherryParams p = config(keys[k], 66, 64);
                render(v, b, 98, p);
                double hz = 440. * pow(2., ((int)cherry_audio_note(p.key, p.scale, b) - 69) / 12.);
                double re1, im1, re2, im2;
                const unsigned hop = 1024;
                component(rendered, 8192, 3000, hz, &re1, &im1);
                component(rendered, 8192, 3000 + hop, hz, &re2, &im2);
                double phase = atan2(im2 * re1 - re2 * im1, re2 * re1 + im2 * im1) - TAU * hz * hop / SR;
                double cents = 1200 * log2((hz + remainder(phase, TAU) * SR / (TAU * hop)) / hz);
                if (fabs(cents) > 5.0)
                    fprintf(stderr, "%s, key %u branch %u: %.2f cents\n", names[v], keys[k], b, cents);
                REQUIRE(fabs(cents) < 5.0);
                worst = fmax(worst, fabs(cents));
            }
    }
    printf("%zu notes: worst fundamental error %.2f cents.\n", COUNT(keys)*8*CHERRY_VOICES, worst);
}
static void controls(void)
{
    for (unsigned v = 0; v < CHERRY_VOICES; ++v) {
        render(v, 0, 90, config(9, 0, 64));
        double bright = brightness(rendered);
        render(v, 0, 90, config(9, 100, 64));
        double warm = brightness(rendered);
        render(v, 0, 90, config(9, 66, 0));
        double short_tail = rms(rendered, 30000, 5000) / rms(rendered, 250, 1750);
        render(v, 0, 90, config(9, 66, 100));
        double long_tail = rms(rendered, 30000, 5000) / rms(rendered, 250, 1750);
        render(v, 0, 32, config(9, 66, 64));
        double soft = rms(rendered, 100, 3100);
        render(v, 0, 110, config(9, 66, 64));
        double hard = rms(rendered, 100, 3100);
        printf("%s: bright/warm %.2fx, long/short tail %.2fx, hard/soft %.2fx.\n", names[v], bright / warm,
               long_tail / fmax(short_tail, 1e-12), hard / soft);
        REQUIRE(bright > warm * 1.02);
        REQUIRE(long_tail > short_tail * 1.5);
        REQUIRE(hard > soft * 2.);
    }
}
static void switch_tails(void)
{
    for (unsigned v = 0; v < CHERRY_VOICES; ++v) {
        int32_t base[1024], switched[1024];
        CherryParams p = config(9, 66, 64);
        for (unsigned pass = 0; pass < 2; ++pass) {
            start(v, &p);
            cherry_audio_pluck(0, 100);
            cherry_audio_render(stereo, 4000, 4096);
            if (pass)
                cherry_audio_set_voice((v + 1) % CHERRY_VOICES);
            cherry_audio_render(pass ? switched : base, 512, 4096);
        }
        double full = 0, err = 0;
        for (unsigned i = 0; i < 1024; ++i) {
            double x = base[i], d = switched[i] - x;
            full += x * x;
            err += d * d;
        }
        REQUIRE(full > 1e9);
        REQUIRE(sqrt(err / full) < .035);
    }
}
/* A sound change mid-flight must never reroll, cancel or delay the rain. A
   locked phrase includes non-primary hits, so compare both ends of each drop. */
static void check_rain_switching(void)
{
    enum { BLOCKS = 1900, FRAMES = 256 };
    static CherrySnapshot steady[BLOCKS];
    for (unsigned pass = 0; pass < 2; ++pass) {
        CherryParams p = CHERRY_DEFAULT_PARAMS;
        p.rain = 93;
        p.memory = 100;
        cherry_audio_init(100234u);
        cherry_audio_set(&p);
        for (unsigned block_index = 0; block_index < BLOCKS; ++block_index) {
            if (pass && block_index % 31 == 0)
                cherry_audio_set_voice((block_index / 31) % CHERRY_VOICES);
            cherry_audio_render(stereo, FRAMES, 4096);
            CherrySnapshot now;
            cherry_audio_snapshot(&now);
            if (pass == 0) {
                steady[block_index] = now;
                continue;
            }
            const CherrySnapshot *reference = &steady[block_index];
            REQUIRE(now.now_ms == reference->now_ms);
            REQUIRE(!memcmp(now.hit_ms, reference->hit_ms, sizeof now.hit_ms));
            REQUIRE(!memcmp(now.hit_strength, reference->hit_strength, sizeof now.hit_strength));
            for (unsigned j = 0; j < CHERRY_DROPS; ++j) {
                const CherryDrop *drop = &now.drops[j];
                const CherryDrop *ref = &reference->drops[j];
                REQUIRE(drop->start_ms == ref->start_ms && drop->impact_ms == ref->impact_ms);
                REQUIRE(drop->branch == ref->branch && drop->strength == ref->strength &&
                        drop->origin == ref->origin);
            }
        }
    }
    puts("The complete rain timeline stays identical across 61 changes of sound.");
}
static void stress(void)
{
    double peak = 0;
    for (unsigned v = 0; v < CHERRY_VOICES; ++v) {
        CherryParams p = config(9, 0, 100);
        start(v, &p);
        for (unsigned n = 0; n < 120; ++n) {
            if (n % 6 == 0)
                for (unsigned b = 0; b < 8; ++b)
                    cherry_audio_pluck(b, 127);
            cherry_audio_render(stereo, 256, 4096);
            for (unsigned i = 0; i < 512; ++i)
                peak = fmax(peak, fabs(stereo[i] / 8388607.));
        }
    }
    REQUIRE(peak < 1.);
    printf("Stress peak %.2f dBFS; each preset retained its ringing tail on selection change.\n",
           20 * log10(peak));
}
int main(void)
{
    REQUIRE(CHERRY_VOICES == COUNT(names));
    setvbuf(stdout, NULL, _IONBF, 0);
    voice_identity();
    hanging_materials();
    check_tuning();
    controls();
    switch_tails();
    check_rain_switching();
    stress();
    return 0;
}
