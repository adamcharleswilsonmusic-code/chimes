/* SPDX-License-Identifier: GPL-3.0-only */
/* Standalone host regression for the 1.3 range and register controls.
   Build from the root with cc -O2 -ffp-contract=off tests/range_test.c
   firmware/src/dsp/cherry_audio.c firmware/src/dsp/cherry_fx.c -lm -o /tmp/test-range */
#include "../firmware/src/dsp/cherry_audio.h"
#include <math.h>
#include <stdint.h>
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
#define BLOCK 256u
#define AUTO CHERRY_RANGE_AUTO
static int32_t audio[2 * BLOCK];
static CherryParams params(unsigned key, unsigned scale, unsigned memory)
{
    CherryParams p = CHERRY_DEFAULT_PARAMS;
    p.key = key;
    p.scale = scale;
    p.rain = 100;
    p.running = 1;
    p.memory = memory;
    return p;
}
static void init(CherryParams p, unsigned low, unsigned high, unsigned lo_weight, unsigned hi_weight)
{
    cherry_audio_init(736913);
    cherry_audio_set(&p);
    cherry_audio_set_range(low, high, lo_weight, hi_weight);
}
static void tick(CherrySnapshot *s)
{
    cherry_audio_render(audio, BLOCK, 4096);
    cherry_audio_snapshot(s);
}
static void geometry(void)
{
    enum { ROOTS = 12, SCALES = 4 };
    const unsigned short scale_pitches[SCALES] = {
        (1 << 0) | (1 << 2) | (1 << 4) | (1 << 7) | (1 << 9),
        (1 << 0) | (1 << 3) | (1 << 5) | (1 << 7) | (1 << 10),
        (1 << 0) | (1 << 2) | (1 << 4) | (1 << 5) | (1 << 7) | (1 << 9) | (1 << 11),
        (1 << 0) | (1 << 2) | (1 << 3) | (1 << 5) | (1 << 7) | (1 << 8) | (1 << 10)};
    const unsigned legacy[SCALES][CHERRY_BRANCHES] = {{0, 7, 12, 14, 16, 19, 21, 24},
                                                      {0, 7, 12, 15, 17, 19, 22, 24},
                                                      {0, 4, 7, 11, 14, 17, 21, 24},
                                                      {0, 3, 7, 10, 14, 17, 20, 24}};
    unsigned checked = 0;
    for (unsigned key = 0; key < ROOTS; ++key)
        for (unsigned scale = 0; scale < SCALES; ++scale) {
            for (unsigned b = 0; b < CHERRY_BRANCHES; ++b) {
                unsigned expected = 48 + key + legacy[scale][b];
                REQUIRE(cherry_audio_note(key, scale, b) == expected);
                REQUIRE(cherry_audio_range_note(key, scale, b, AUTO, AUTO) == expected);
            }
            for (unsigned low = CHERRY_LOWEST_NOTE; low <= CHERRY_LEGACY_HIGHEST_NOTE; ++low) {
                for (unsigned high = low; high <= CHERRY_LEGACY_HIGHEST_NOTE; ++high) {
                    unsigned allowed = 0, previous = 0;
                    for (unsigned n = low; n <= high; ++n)
                        allowed += !!(scale_pitches[scale] & (1u << ((n + 12 - key) % 12)));
                    for (unsigned b = 0; b < CHERRY_BRANCHES; ++b) {
                        unsigned note = cherry_audio_range_note(key, scale, b, low, high);
                        if (!allowed) {
                            REQUIRE(note == AUTO);
                            continue;
                        }
                        REQUIRE(note >= low && note <= high);
                        REQUIRE(note >= previous);
                        REQUIRE(scale_pitches[scale] & (1u << ((note + 12 - key) % 12)));
                        previous = note;
                    }
                    ++checked;
                }
            }
        }
    printf(
        "Checked %u closed note windows over every root and scale, including empty and singleton windows.\n",
        checked);
}
static void factory_reference(void)
{
    /* Emitted from the 1.2 board-qualified DSP for this seed with factory controls. */
    const double energy[] = {452.619514191, 381.362967400, 591.346290031,
                             353.234718542, 281.753608647, 268.531115822};
    const unsigned events[][3] = {{0, 611, 87},  {4, 1845, 90}, {0, 2196, 65}, {6, 2908, 85},
                                  {3, 3194, 61}, {5, 4443, 87}, {3, 5330, 73}};
    for (unsigned explicit = 0; explicit < 2; ++explicit) {
        cherry_audio_init(736913);
        if (explicit)
            cherry_audio_set_range(AUTO, AUTO, 100, 100);
        unsigned ev = 0;
        uint32_t previous[CHERRY_BRANCHES] = {0};
        double measured[6] = {0};
        for (unsigned at = 0; at < 6 * SR;) {
            unsigned n = 6 * SR - at;
            if (n > BLOCK)
                n = BLOCK;
            cherry_audio_render(audio, n, 4096);
            CherrySnapshot s;
            cherry_audio_snapshot(&s);
            for (unsigned j = 0; j < n; ++j) {
                double l = audio[2 * j] / 8388608., r = audio[2 * j + 1] / 8388608.;
                measured[(at + j) / SR] += l * l + r * r;
            }
            for (unsigned b = 0; b < CHERRY_BRANCHES; ++b)
                if (s.hit_ms[b] != previous[b]) {
                    REQUIRE(ev < 7);
                    REQUIRE(b == events[ev][0] && s.hit_ms[b] == events[ev][1] &&
                            s.hit_strength[b] == events[ev][2]);
                    previous[b] = s.hit_ms[b];
                    ++ev;
                }
            at += n;
        }
        REQUIRE(ev == 7);
        for (unsigned t = 0; t < 6; ++t)
            REQUIRE(fabs(measured[t] / energy[t] - 1.) < .001);
    }
}
static int low_group(CherryParams p, unsigned branch, unsigned low, unsigned high)
{
    unsigned first = cherry_audio_range_note(p.key, p.scale, 0, low, high);
    unsigned last = cherry_audio_range_note(p.key, p.scale, CHERRY_BRANCHES - 1, low, high);
    unsigned n = cherry_audio_range_note(p.key, p.scale, branch, low, high);
    REQUIRE(first != AUTO && last != AUTO && n != AUTO);
    return 2 * n <= first + last;
}
static int eligible(CherryParams p, unsigned b, unsigned lo, unsigned hi, unsigned wl, unsigned wh)
{
    unsigned first = cherry_audio_range_note(p.key, p.scale, 0, lo, hi);
    unsigned last = cherry_audio_range_note(p.key, p.scale, 7, lo, hi);
    if (first == AUTO || last == AUTO)
        return 0;
    if (first == last)
        return wl || wh;
    return low_group(p, b, lo, hi) ? !!wl : !!wh;
}
static void watch(CherryParams p, unsigned lo, unsigned hi, unsigned wl, unsigned wh,
                  CherrySnapshot *previous, unsigned seconds, unsigned *hits, unsigned *bounces)
{
    cherry_audio_set_range(lo, hi, wl, wh);
    for (unsigned t = 0; t < seconds * SR; t += BLOCK) {
        CherrySnapshot now;
        tick(&now);
        REQUIRE(now.now_ms >= previous->now_ms);
        for (unsigned b = 0; b < CHERRY_BRANCHES; ++b)
            if (now.hit_ms[b] != previous->hit_ms[b]) {
                REQUIRE(eligible(p, b, lo, hi, wl, wh));
                ++*hits;
            }
        for (unsigned i = 0; i < CHERRY_DROPS; ++i)
            if (now.drops[i].strength) {
                REQUIRE(eligible(p, now.drops[i].branch, lo, hi, wl, wh));
                if (now.drops[i].origin && (now.drops[i].origin != previous->drops[i].origin ||
                                            now.drops[i].start_ms != previous->drops[i].start_ms))
                    ++*bounces;
            }
        *previous = now;
    }
}
static void locked_edits(void)
{
    CherryParams p = params(0, 2, 100);
    init(p, AUTO, AUTO, 100, 100);
    CherrySnapshot s = {0};
    unsigned n = 0, b = 0;
    watch(p, AUTO, AUTO, 100, 100, &s, 18, &n, &b);
    REQUIRE(n > 28);
    /* Toggle while a secondary drop is visibly airborne. The 1.2 default sequence
       includes such cascades, so this exercises evidence beyond a primary note. */
    int airborne = 0;
    for (unsigned i = 0; i < 20 * SR / BLOCK && !airborne; ++i) {
        tick(&s);
        for (unsigned d = 0; d < CHERRY_DROPS; ++d)
            if (s.drops[d].strength && s.drops[d].origin)
                airborne = 1;
    }
    REQUIRE(airborne);
    n = b = 0;
    watch(p, 36, 84, 0, 0, &s, 2, &n, &b);
    REQUIRE(n == 0 && b == 0);
    n = b = 0;
    watch(p, 36, 84, 0, 100, &s, 10, &n, &b);
    REQUIRE(n > 12);
    n = b = 0;
    watch(p, 36, 84, 100, 0, &s, 10, &n, &b);
    REQUIRE(n > 12);
    n = b = 0;
    watch(p, 61, 61, 100, 100, &s, 3, &n, &b);
    REQUIRE(n == 0);
    n = b = 0;
    watch(p, 60, 60, 0, 100, &s, 5, &n, &b);
    REQUIRE(n > 5);
    n = b = 0;
    watch(p, 60, 60, 100, 0, &s, 5, &n, &b);
    REQUIRE(n > 5);
}
static double distribution(unsigned lo, unsigned hi, unsigned wl, unsigned wh, unsigned *num_low)
{
    CherryParams p = params(0, 2, 0);
    init(p, lo, hi, wl, wh);
    *num_low = 0;
    for (unsigned b = 0; b < CHERRY_BRANCHES; ++b)
        *num_low += low_group(p, b, lo, hi);
    unsigned n = 0, low_hits = 0;
    CherrySnapshot prev = {0}, s;
    for (unsigned t = 0; t < 180 * SR && n < 320; t += BLOCK) {
        tick(&s);
        for (unsigned i = 0; i < CHERRY_DROPS && n < 320; ++i) {
            CherryDrop *a = &s.drops[i], *b = &prev.drops[i];
            if (a->strength && !a->origin && (!b->strength || b->start_ms != a->start_ms)) {
                ++n;
                low_hits += low_group(p, a->branch, lo, hi);
            }
        }
        prev = s;
    }
    REQUIRE(n == 320);
    double observed = (double)low_hits / n;
    printf("%u..%u (%u low branches), %u:%u => %.1f%% low across %u primaries.\n", lo, hi, *num_low, wl, wh,
           100. * observed, n);
    REQUIRE(fabs(observed - (double)wl / (wl + wh)) < .09);
    return observed;
}
static void register_odds(void)
{
    unsigned counts[2] = {0};
    unsigned bounds[2][2] = {{0, 0}, {0, 0}};
    CherryParams p = params(0, 2, 0);
    for (unsigned lo = 40; lo < 66; ++lo)
        for (unsigned hi = lo + 2; hi < 86; ++hi) {
            unsigned first = cherry_audio_range_note(p.key, p.scale, 0, lo, hi),
                     last = cherry_audio_range_note(p.key, p.scale, 7, lo, hi);
            if (first >= last)
                continue;
            unsigned count = 0;
            for (unsigned b = 0; b < 8; ++b)
                count += low_group(p, b, lo, hi);
            unsigned group = count != 4;
            if (!bounds[group][0]) {
                bounds[group][0] = lo;
                bounds[group][1] = hi;
            }
        }
    for (unsigned i = 0; i < 2; ++i) {
        REQUIRE(bounds[i][0] != 0);
        distribution(bounds[i][0], bounds[i][1], 80, 20, &counts[i]);
        distribution(bounds[i][0], bounds[i][1], 20, 80, &counts[i]);
    }
    REQUIRE(counts[0] == 4 && counts[1] != 4);
}
static double energy(const int32_t *wave, unsigned n)
{
    double sum = 0;
    for (unsigned i = 0; i < n * 2; ++i) {
        double x = wave[i] / 8388608.;
        sum += x * x;
    }
    return sum;
}
static void manual_and_tail(void)
{
    CherryParams p = params(0, 2, 100);
    p.running = 0;
    static int32_t left[8192], right[8192];
    for (unsigned v = 0; v < CHERRY_VOICES; ++v) {
        for (unsigned pass = 0; pass < 2; ++pass) {
            init(p, AUTO, AUTO, pass ? 0 : 100, pass ? 0 : 100);
            cherry_audio_set_voice(v);
            cherry_audio_pluck(1, 97);
            cherry_audio_render(pass ? right : left, 4096, 4096);
            REQUIRE(energy(pass ? right : left, 4096) > 1.);
        }
        REQUIRE(!memcmp(left, right, sizeof left)); /* same manual event at any automatic odds */
        static int32_t initial[8192];
        for (unsigned pass = 0; pass < 2; ++pass) {
            init(p, AUTO, AUTO, 100, 100);
            cherry_audio_set_voice(v);
            cherry_audio_pluck(3, 97);
            cherry_audio_render(initial, 4096, 4096);
            if (pass)
                cherry_audio_set_range(61, 61, 0, 0);
            cherry_audio_render(pass ? right : left, 4096, 4096);
        }
        REQUIRE(!memcmp(left, right, sizeof left)); /* range edits preserve ongoing phase and tail */
        init(p, 61, 61, 0, 0);
        cherry_audio_set_voice(v);
        cherry_audio_pluck(3, 97);
        cherry_audio_render(left, 4096, 4096);
        REQUIRE(energy(left, 4096) == 0.);
    }
}
/* Measure the sounding fundamental at both new range extremes, even for a
   glass or bar model with stronger, inharmonic upper modes at the attack. */
static void edge_pitch(void)
{
    enum { MAX_WINDOW = 8192, MAX_HOP = 512, MAX_START = 5000 };
    static int32_t samples[2 * (MAX_START + MAX_WINDOW + MAX_HOP)];
    const double tau = 6.283185307179586;
    const unsigned notes[] = {36, 96};
    double worst = 0;
    for (unsigned v = 0; v < CHERRY_VOICES; ++v)
        for (unsigned n = 0; n < 2; ++n) {
            unsigned note = notes[n];
            unsigned window = note == 36 ? MAX_WINDOW : 1536;
            unsigned hop = note == 36 ? MAX_HOP : 128;
            unsigned start =
                note == 36 ? MAX_START
                           : 300; /* more cycles for the bass halo, early enough for the short high pluck */
            CherryParams p = params(0, 2, 100);
            p.running = 0;
            init(p, note, note, 0, 0);
            cherry_audio_set_voice(v);
            cherry_audio_pluck(3, 94);
            cherry_audio_render(samples, start + window + hop, 4096);
            double hz = 440. * pow(2., ((int)note - 69) / 12.);
            double re[2] = {0}, im[2] = {0};
            for (unsigned k = 0; k < 2; ++k)
                for (unsigned i = 0; i < window; ++i) {
                    unsigned index = 2 * (start + k * hop + i);
                    double x = (samples[index] + (double)samples[index + 1]) / 16777216.;
                    double w = .5 - .5 * cos(tau * i / (window - 1));
                    re[k] += x * w * cos(tau * hz * i / SR);
                    im[k] -= x * w * sin(tau * hz * i / SR);
                }
            REQUIRE(hypot(re[0], im[0]) > .02);
            double phase = atan2(im[1] * re[0] - re[1] * im[0], re[1] * re[0] + im[1] * im[0]);
            double beat = remainder(phase - tau * hz * hop / SR, tau) * SR / (tau * hop);
            double cents = 1200. * log2((hz + beat) / hz);
            worst = fmax(worst, fabs(cents));
            if (fabs(cents) >= 5.)
                fprintf(stderr, "Voice %u, note %u: %.2f cents\n", v, note, cents);
            REQUIRE(fabs(cents) < 5.);
        }
    printf("%u extreme-register strikes: worst pitch error %.2f cents.\n", 2u*CHERRY_VOICES, worst);
}

int main(void)
{
    setvbuf(stdout, NULL, _IONBF, 0);
    geometry();
    factory_reference();
    locked_edits();
    register_odds();
    manual_and_tail();
    edge_pitch();
    puts("Range, register weights, launch constraints, and manual control checks passed.");
    return 0;
}
