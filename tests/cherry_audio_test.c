/* SPDX-License-Identifier: GPL-3.0-only */
#include "../firmware/src/dsp/cherry_audio.h"
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define REQUIRE(expr) do { if (!(expr)) { fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #expr); exit(1); } } while (0)
#define SR CHERRY_SAMPLE_RATE
static int32_t sample[SR * 2], alternate[SR * 2], block[512];
static CherryParams defaults = CHERRY_DEFAULT_PARAMS;

static void dry(CherryParams p)
{
    p.running = 0;
    cherry_audio_init(1729u);
    cherry_audio_set(&p);
}

static double energy(const int32_t *data, unsigned frames, unsigned stride)
{
    double sum = 0;
    for (unsigned i = 0; i < frames; ++i) {
        double x = data[i * stride] / 8388607.0;
        sum += x * x;
    }
    return sum / frames;
}

static void check_tuning(void)
{
    double worst = 0;
    unsigned notes = 0;
    for (unsigned key = 0; key < 12; ++key)
        for (unsigned scale = 0; scale < 4; ++scale)
            for (unsigned b = 0; b < CHERRY_BRANCHES; ++b) {
                uint8_t note = cherry_audio_note(key, scale, b);
                REQUIRE(note >= 48 && note <= 83);
                if (b) REQUIRE(note > cherry_audio_note(key, scale, b - 1u));
                /* Sample all scales and registers under three transpositions. */
                if (key != 0 && key != 5 && key != 11) continue;
                CherryParams p = defaults;
                p.key = key; p.scale = scale;
                dry(p); cherry_audio_pluck(b, 106);
                cherry_audio_render(sample, 8192, 4096);
                double target = SR / (440.0 * pow(2.0, (note - 69) / 12.0));
                /* Locate and interpolate the minimum squared period difference
                 * before the room reflections arrive. */
                int center = (int)floor(target + 0.5), best = -1;
                double errors[11] = {0};
                for (int j = 0; j < 11; ++j) {
                    int lag = center + j - 5;
                    for (unsigned i = 500; i < 1600; ++i) {
                        double d = (sample[2 * i] - sample[2 * (i + lag)]) / 8388607.0;
                        errors[j] += d * d;
                    }
                    if (best < 0 || errors[j] < errors[best]) best = j;
                }
                REQUIRE(best > 0 && best < 10);
                double ratio = (errors[best - 1] - errors[best + 1]) /
                        (2 * (errors[best - 1] - 2 * errors[best] + errors[best + 1]));
                double cents = fabs(1200.0 * log2(target / (center + best - 5 + ratio)));
                if (cents > worst) worst = cents;
                REQUIRE(cents < 3.0);
                ++notes;
            }
    printf("Measured %u plucks, worst pitch error %.2f cents.\n", notes, worst);
}

static double attack_roughness(unsigned warmth)
{
    CherryParams p = defaults;
    p.warmth = warmth;
    dry(p);
    cherry_audio_pluck(4, 104);
    cherry_audio_render(sample, 1500, 4096);
    double diff = 0, level = 0;
    for (unsigned i = 500; i < 1500; ++i) {
        double prev = sample[i * 2 - 2], x = sample[i * 2];
        level += x * x;
        diff += (x - prev) * (x - prev);
    }
    return diff / level;
}

static double harmonic_level(unsigned start, double hz)
{
    /* Hann window suppresses leakage from the much louder fundamental. */
    double re = 0.0, im = 0.0;
    for (unsigned i = 0; i < 1024; ++i) {
        double weight = 1.0 - cos(6.283185307 * i / 1024.0);
        double phase = 6.283185307 * hz * i / SR;
        double x = sample[2 * (start + i)] * weight;
        re += x * cos(phase);
        im += x * sin(phase);
    }
    return hypot(re, im);
}

static void check_mallet(void)
{
    double soft = 0.0;
    for (unsigned strike = 0; strike < 2; ++strike) {
        dry(defaults);
        cherry_audio_render(sample, 512, 4096); /* settle the master ramp */
        cherry_audio_pluck(0, strike ? 98 : 32);
        cherry_audio_render(sample, SR / 2, 4096);
        double beginning = energy(sample, 44, 2);
        double settled = energy(sample + 2 * 441, 220, 2);
        REQUIRE(beginning > 0.0 && beginning < 0.16 * settled);
        if (strike) REQUIRE(settled > soft * 12.0);
        else soft = settled;
    }
    double hz = 440.0 * pow(2.0, (cherry_audio_note(defaults.key, defaults.scale, 0) - 69) / 12.0);
    for (unsigned harmonic = 2; harmonic <= 3; ++harmonic) {
        double early = harmonic_level(400, hz * harmonic) / harmonic_level(400, hz);
        double late = harmonic_level(SR / 4, hz * harmonic) / harmonic_level(SR / 4, hz);
        REQUIRE(early > 0.12 && early < 0.8);
        REQUIRE(late < 0.78 * early);
    }
}

static void check_playing(void)
{
    dry(defaults);
    cherry_audio_render(sample, SR, 4096);
    REQUIRE(energy(sample, SR * 2u, 1) == 0.0);
    cherry_audio_pluck(8, 127);
    cherry_audio_pluck(0, 0);
    cherry_audio_render(sample, 256, 4096);
    REQUIRE(energy(sample, 512, 1) == 0.0);
    double energies[2];
    for (unsigned i = 0; i < 2; ++i) {
        CherryParams p = defaults;
        p.decay = i ? 95 : 15;
        dry(p); cherry_audio_pluck(0, 100);
        cherry_audio_render(sample, SR, 4096);
        energies[i] = energy(sample + (SR - 2000u) * 2u, 2000, 2);
        REQUIRE(energy(sample + 800, 600, 2) > 4.0 * energy(sample + 801, 600, 2));
    }
    REQUIRE(energies[1] > 30.0 * energies[0]);
    REQUIRE(attack_roughness(0) > 1.7 * attack_roughness(100));
    dry(defaults); cherry_audio_pluck(3, 112);
    cherry_audio_render(sample, 6000, 4096);
    REQUIRE(energy(sample + 801, 600, 2) > 4.0 * energy(sample + 800, 600, 2));
    int32_t peak = 0;
    for (unsigned i = 0; i < 12000; ++i) if (abs(sample[i]) > peak) peak = abs(sample[i]);
    REQUIRE(peak > 1000000 && peak <= 8388607);

    /* The only difference between these recordings is callback partitioning. */
    cherry_audio_init(521); cherry_audio_render(sample, SR, 4096);
    cherry_audio_init(521);
    for (unsigned at = 0; at < SR;) {
        unsigned n = (at % 243u) + 1u;
        if (n > SR - at) n = SR - at;
        cherry_audio_render(alternate + 2 * at, n, 4096); at += n;
    }
    REQUIRE(memcmp(sample, alternate, sizeof sample) == 0);
    CherrySnapshot s;
    cherry_audio_snapshot(&s);
    REQUIRE(s.now_ms == 1000 && s.hit_ms[0] == 611 && s.hit_strength[0]);
    /* Queue all eight close-spaced manual strikes repeatedly at the loudest
     * settings and then retune. Both output channels retain 24-bit headroom. */
    CherryParams loud = defaults;
    loud.rain = loud.decay = 100; loud.warmth = 0;
    cherry_audio_set(&loud);
    for (unsigned i = 0; i < 200; ++i) {
        for (unsigned b = 0; b < CHERRY_BRANCHES; ++b) cherry_audio_pluck(b, 127);
        if (i == 100) { loud.key = 11; loud.scale = 3; cherry_audio_set(&loud); }
        cherry_audio_render(block, 256, 4096);
        for (unsigned k = 0; k < 512; ++k) REQUIRE(abs(block[k]) < 8388607);
    }
}

static unsigned rain_sequence(unsigned density, unsigned memory, unsigned seconds, CherryDrop *sequence)
{
    cherry_audio_init(100234u);
    CherryParams p = defaults;
    p.rain = density; p.memory = memory;
    cherry_audio_set(&p);
    CherrySnapshot old = {0}, s;
    unsigned n = 0, seen_links = 0, peak_in_flight = 0;
    for (unsigned t = 0; t < seconds * SR;) {
        unsigned remain = seconds * SR - t;
        unsigned frames = remain > 256 ? 256 : remain;
        cherry_audio_render(block, frames, 3000);
        cherry_audio_snapshot(&s);
        t += frames;
        REQUIRE(s.now_ms == (uint32_t)((uint64_t)t * 1000 / SR));
        unsigned airborne = 0;
        for (unsigned j = 0; j < CHERRY_DROPS; ++j) {
            const CherryDrop *d = &s.drops[j], *prev = &old.drops[j];
            airborne += d->strength != 0;
            if (!d->strength || !d->origin || (prev->strength && d->start_ms == prev->start_ms)) continue;
            /* A second leg starts at the impact of a sky drop in the same
             * slot. This covers a full display queue without losing a parent. */
            REQUIRE(prev->strength && !prev->origin && prev->branch + 1u == d->origin);
            REQUIRE(prev->impact_ms == d->start_ms && d->start_ms == s.hit_ms[prev->branch]);
            REQUIRE(d->strength > 0 && d->strength < prev->strength);
            static const unsigned lower[] = {0, 2, 3, 4}, flight[] = {351, 324, 286, 263};
            REQUIRE(prev->branch >= 4 && d->branch == lower[prev->branch - 4u]);
            REQUIRE(d->impact_ms - d->start_ms == flight[prev->branch - 4u]);
            seen_links |= 1u << (prev->branch - 4u);
        }
        if (airborne > peak_in_flight) peak_in_flight = airborne;
        for (unsigned b = 0; b < CHERRY_BRANCHES; ++b)
            if (s.hit_strength[b] && old.hit_ms[b] != s.hit_ms[b]) {
                unsigned announced = 0;
                for (unsigned j = 0; j < CHERRY_DROPS; ++j) {
                    CherryDrop *d = &old.drops[j];
                    if (d->strength && d->branch == b && d->impact_ms == s.hit_ms[b]) {
                        REQUIRE(d->strength == s.hit_strength[b] && d->start_ms < d->impact_ms);
                        if (sequence) sequence[n] = *d;
                        ++announced;
                    }
                }
                REQUIRE(announced == 1);
                ++n;
            }
        old = s;
    }
    if (density == 90 && memory == 40 && seconds == 24) {
        REQUIRE(peak_in_flight == CHERRY_DROPS);
        REQUIRE(seen_links == 0x0fu);
    }
    return n;
}

static void check_rain(void)
{
    CherryDrop a[512], b[512];
    REQUIRE(rain_sequence(0, 50, 8, 0) == 0);
    unsigned slow = rain_sequence(8, 40, 24, 0), fast = rain_sequence(90, 40, 24, 0);
    REQUIRE(slow > 2 && fast > slow * 4);
    unsigned locked = rain_sequence(60, 100, 24, a);
    REQUIRE(locked >= 20);
    unsigned period = 0, primaries = 0;
    while (period < locked) {
        if (!a[period].origin && ++primaries == 6) break;
        ++period;
    }
    REQUIRE(period > 5 && period < locked); /* this seeded motif contains a cascade */
    uint32_t phrase_ms = a[period].impact_ms - a[0].impact_ms;
    for (unsigned i = period; i < locked; ++i) {
        const CherryDrop *d = &a[i], *last = &a[i - period];
        REQUIRE(d->branch == last->branch && d->origin == last->origin);
        REQUIRE(d->start_ms - last->start_ms == phrase_ms);
        REQUIRE(d->impact_ms - last->impact_ms == phrase_ms);
    }
    unsigned fresh = rain_sequence(60, 0, 24, b), changed = 0;
    uint8_t previous[5] = {0};
    primaries = 0;
    for (unsigned i = 0; i < fresh; ++i) {
        if (b[i].origin) continue;
        unsigned slot = primaries % 5;
        if (primaries >= 5) changed += b[i].branch != previous[slot];
        previous[slot] = b[i].branch;
        ++primaries;
    }
    REQUIRE(changed > primaries / 3u);
    for (unsigned i = 0; i < 2; ++i) {
        cherry_audio_init(8);
        cherry_audio_render(block, 256, 4096);
        CherryParams p = defaults;
        if (i) p.rain = 0; else p.running = 0;
        cherry_audio_set(&p);
        cherry_audio_render(sample, SR, 4096);
        CherrySnapshot s;
        cherry_audio_snapshot(&s);
        for (unsigned j = 0; j < CHERRY_DROPS; ++j) REQUIRE(!s.drops[j].strength);
        REQUIRE(energy(sample, 2 * SR, 1) == 0.0);
        cherry_audio_pluck(5, 91);
        cherry_audio_render(block, 256, 4096);
        cherry_audio_snapshot(&s);
        REQUIRE(s.hit_strength[5] == 91 && energy(block, 512, 1) > 0.0);
    }
    printf("24 s of rain at 8%% / 90%%: %u / %u impacts. Verified forecasts and five-note Memory.\n", slow, fast);
}

static void check_cascade_audio(void)
{
    /* The first cascade in this patch falls from branch 5 onto branch 2.
     * Compare the audio of that exact arrival with an identical performance
     * paused 32 samples before it. All earlier plucks ring in both renders. */
    CherryParams p = defaults;
    p.rain = 60; p.memory = 100;
    CherryDrop cascade = {0};
    for (unsigned run = 0; run < 2; ++run) {
        p.running = 1;
        cherry_audio_init(100234u);
        cherry_audio_set(&p);
        unsigned at = 0;
        CherrySnapshot s;
        for (;;) {
            cherry_audio_render(block, 128, 4096);
            at += 128;
            REQUIRE(at < 5 * SR);
            cherry_audio_snapshot(&s);
            for (unsigned k = 0; k < CHERRY_DROPS; ++k)
                if (s.drops[k].strength && s.drops[k].origin) cascade = s.drops[k];
            if (cascade.strength) break;
        }
        REQUIRE(cascade.branch == 2u && cascade.origin == 6u);
        unsigned impact_frame = (cascade.impact_ms * SR + 999u) / 1000u;
        while (at < impact_frame - 32u) {
            unsigned left = impact_frame - 32u - at;
            unsigned n = left > 256u ? 256u : left;
            cherry_audio_render(block, n, 4096);
            at += n;
        }
        if (run) { p.running = 0; cherry_audio_set(&p); }
        cherry_audio_render(run ? alternate : sample, 160, 4096);
        cherry_audio_snapshot(&s);
        if (!run) REQUIRE(s.hit_ms[cascade.branch] == cascade.impact_ms);
        else {
            REQUIRE(s.hit_ms[cascade.branch] < cascade.impact_ms);
            for (unsigned k = 0; k < CHERRY_DROPS; ++k) REQUIRE(!s.drops[k].strength);
        }
        cascade = (CherryDrop){0};
    }
    REQUIRE(!memcmp(sample, alternate, 32u * 2 * sizeof sample[0]));
    REQUIRE(memcmp(sample + 66, alternate + 66, 126u * 2 * sizeof sample[0]) != 0);
}

int main(void)
{
    check_tuning();
    check_mallet();
    check_playing();
    check_rain();
    check_cascade_audio();
    puts("Chimes audio checks passed.");
    return 0;
}
