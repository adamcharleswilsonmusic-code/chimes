/* SPDX-License-Identifier: GPL-3.0-only */
/* Host regression for the independent strike noise. Compile with cherry_audio.c
 * and cherry_fx.c. */
#include "../firmware/src/dsp/cherry_audio.h"
#include "../firmware/src/dsp/cherry_fx.h"
#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define REQUIRE(x)                                                             \
  do {                                                                         \
    if (!(x)) {                                                                \
      fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #x);                  \
      exit(1);                                                                 \
    }                                                                          \
  } while (0)
#define SR CHERRY_SAMPLE_RATE
enum { FRAMES = 9 * SR, BLOCK = 256 };
static int32_t base[FRAMES * 2], noisy[FRAMES * 2], block[2 * BLOCK];
static CherryParams setup(unsigned voice, unsigned mix, unsigned tone,
                          unsigned rain) {
  CherryParams p = CHERRY_DEFAULT_PARAMS;
  p.key = 9;
  p.scale = 3;
  p.running = !!rain;
  p.rain = rain;
  p.memory = 100;
  cherry_audio_init(736913);
  cherry_audio_set(&p);
  cherry_audio_set_voice(voice);
  cherry_audio_set_noise(mix, tone);
  return p;
}
static void strike(int32_t *out, unsigned voice, unsigned mix, unsigned tone,
                   unsigned velocity) {
  setup(voice, mix, tone, 0);
  cherry_audio_render(block, BLOCK, 4096);
  cherry_audio_pluck(2, velocity);
  cherry_audio_render(out, FRAMES, 4096);
}
static double difference(unsigned start, unsigned end) {
  double e = 0;
  for (unsigned i = 2 * start; i < 2 * end; ++i) {
    double d = (noisy[i] - (double)base[i]) / 8388608.;
    e += d * d;
  }
  return sqrt(e / (2 * (end - start)));
}
/* Normalized derivative energy is a gain-independent index of high-frequency
 * energy. */
static double roughness(void) {
  double e = 0, de = 0;
  for (unsigned i = 2; i < 2 * (SR / 20); ++i) {
    double x = (noisy[i] - (double)base[i]) / 8388608.,
           y = (noisy[i - 2] - (double)base[i - 2]) / 8388608.;
    de += (x - y) * (x - y);
    e += x * x;
  }
  return de / e;
}
static void silence(void) {
  setup(5, 100, 100, 0);
  for (unsigned i = 0; i < SR * 6 / BLOCK; ++i) {
    if (i % 151 == 0) {
      cherry_audio_set_noise(80, i % 101);
      cherry_audio_set_noise_shape(i % (CHERRY_NOISE_SHAPE_MAX + 1),
                                   (i * 3) % (CHERRY_NOISE_SHAPE_MAX + 1));
      cherry_fx_set(100, 50, 90, 100);
    }
    cherry_audio_render(block, BLOCK, 4096);
    for (unsigned j = 0; j < 2 * BLOCK; ++j)
      REQUIRE(block[j] == 0);
  }
}
static void hits(void) {
  const unsigned soft = 36, hard = 112;
  for (unsigned voice = 0; voice < CHERRY_VOICES; ++voice) {
    strike(base, voice, 0, 0, hard);
    strike(noisy, voice, 0, 100, hard);
    REQUIRE(!memcmp(base, noisy, sizeof base));
    strike(noisy, voice, 100, 60, hard);
    double onset = difference(0, SR / 15),
           late = difference(3 * SR / 2, 2 * SR);
    REQUIRE(onset > 1.e-4);
    REQUIRE(late == 0);
    REQUIRE(difference(SR / 5 + 1, FRAMES) == 0);
    strike(noisy, voice, 50, 60, hard);
    double half = difference(0, SR / 15);
    REQUIRE(half > .45 * onset && half < .55 * onset);
    strike(noisy, voice, 25, 60, hard);
    double quarter = difference(0, SR / 15);
    REQUIRE(quarter > .45 * half && quarter < .55 * half);
    strike(base, voice, 0, 60, soft);
    strike(noisy, voice, 100, 60, soft);
    double gentle = difference(0, SR / 15);
    REQUIRE(onset > gentle * 1.9);
    strike(base, voice, 0, 0, hard);
    strike(noisy, voice, 100, 0, hard);
    double dark = roughness();
    strike(noisy, voice, 100, 100, hard);
    double bright = roughness();
    printf("Voice %u noise: hard/soft %.2fx, bright/dark roughness %.2fx, dry "
           "tail exact from 200 ms.\n",
           voice, onset / gentle, bright / dark);
    REQUIRE(bright > dark * 1.3);
    /* Test that opening the layer between taps does not excite a ringing note
     * again. */
    for (unsigned pass = 0; pass < 2; ++pass) {
      setup(voice, 0, 70, 0);
      cherry_audio_pluck(1, hard);
      cherry_audio_render(base, SR / 2, 4096);
      if (pass)
        cherry_audio_set_noise(100, 70);
      cherry_audio_render(pass ? noisy : base, SR / 2, 4096);
      if (!pass)
        memcpy(noisy + SR, base, SR * sizeof(int32_t));
    }
    REQUIRE(!memcmp(noisy, noisy + SR, SR * sizeof(int32_t)));
  }
}
static void rain(void) {
  enum { BLOCKS = 2400 };
  static CherrySnapshot snapshots[BLOCKS];
  static int32_t dry_first_frame[BLOCKS][2];
  unsigned isolated_primary = 0, isolated_secondary = 0;
  for (unsigned pass = 0; pass < 2; ++pass) {
    CherryParams p = setup(5, pass ? 80 : 0, 61, 65);
    p.memory = 70;
    cherry_audio_set(&p);
    uint32_t last_strike = 0;
    bool compare_next = false, secondary = false;
    for (unsigned i = 0; i < BLOCKS; ++i) {
      cherry_audio_render(block, BLOCK, 4096);
      CherrySnapshot s;
      cherry_audio_snapshot(&s);
      if (!pass) {
        snapshots[i] = s;
        dry_first_frame[i][0] = block[0];
        dry_first_frame[i][1] = block[1];
        continue;
      }
      REQUIRE(!memcmp(s.hit_ms, snapshots[i].hit_ms, sizeof s.hit_ms));
      REQUIRE(!memcmp(s.hit_strength, snapshots[i].hit_strength,
                      sizeof s.hit_strength));
      for (unsigned j = 0; j < CHERRY_DROPS; ++j) {
        CherryDrop *a = &s.drops[j], *b = &snapshots[i].drops[j];
        REQUIRE(a->start_ms == b->start_ms && a->impact_ms == b->impact_ms);
        REQUIRE(a->strength == b->strength && a->origin == b->origin &&
                a->branch == b->branch);
      }
      if (compare_next) {
        REQUIRE(block[0] != dry_first_frame[i][0] ||
                block[1] != dry_first_frame[i][1]);
        if (secondary)
          ++isolated_secondary;
        else
          ++isolated_primary;
        compare_next = false;
      }
      if (!i)
        continue;
      const CherrySnapshot *previous = &snapshots[i - 1u];
      for (unsigned j = 0; j < CHERRY_DROPS; ++j) {
        const CherryDrop *d = &previous->drops[j];
        if (!d->strength || d->impact_ms > s.now_ms ||
            d->impact_ms <= previous->now_ms)
          continue;
        /* A default envelope ends within 200 ms, so the first fresh block
         * after this hit independently measures its own noise burst. */
        compare_next = d->impact_ms > last_strike + 220;
        secondary = d->origin != 0;
        last_strike = d->impact_ms;
      }
    }
  }
  printf(
      "Noise confirmed on %u isolated primary rain hits and %u linked drops.\n",
      isolated_primary, isolated_secondary);
  REQUIRE(isolated_primary && isolated_secondary);
}
/* Excite one identical, repeatable note. Comparisons subtract the instrument
 * with the same FX, so a ringing string or a room tail cannot mask a
 * noise-routing defect. */
static void shaped_strike(int32_t *out, unsigned mix, unsigned attack,
                          unsigned decay, unsigned echo, unsigned room) {
  setup(5, mix, 65, 0);
  cherry_audio_set_noise_shape(attack, decay);
  cherry_fx_set(echo, 70, room, 60);
  cherry_fx_set_detail(65, 100, 20, 80);
  for (unsigned i = 0; i < 60; ++i)
    cherry_audio_render(block, BLOCK, 4096);
  cherry_audio_pluck(5, 108);
  cherry_audio_render(out, FRAMES, 4096);
}

/* Estimate decay from the isolated noise RMS, starting after the peak.
 * A wide measurement window reduces random fluctuations in the noise. */
static double noise_window(unsigned start_ms, unsigned end_ms) {
  return difference(start_ms * SR / 1000u, end_ms * SR / 1000u);
}
static void envelopes(void) {
  const unsigned attacks[] = {0,   CHERRY_NOISE_ATTACK_DEFAULT, 65, 100, 101,
                              150, CHERRY_NOISE_SHAPE_MAX};
  const unsigned decays[] = {0,   CHERRY_NOISE_DECAY_DEFAULT, 100, 101,
                             150, CHERRY_NOISE_SHAPE_MAX};
  static int32_t reference_rise[2 * (SR + SR / 100)];
  unsigned fastest_peak = 0, slowest_peak = 0;
  shaped_strike(base, 0, 0, 0, 0, 0);
  for (unsigned a = 0; a < sizeof(attacks) / sizeof(*attacks); ++a) {
    unsigned rise = cherry_audio_noise_attack_ms(attacks[a]);
    /* Skip the end of the roughly 4.24 ms legacy attack, which rounds to 4 ms
     * on the display. */
    unsigned rise_frames = rise * SR / 1000u;
    for (unsigned d = 0; d < sizeof(decays) / sizeof(*decays); ++d) {
      unsigned release = cherry_audio_noise_decay_ms(decays[d]);
      shaped_strike(noisy, 100, attacks[a], decays[d], 0, 0);
      if (!d) {
        memcpy(reference_rise, noisy,
               2 * (rise_frames + SR / 100u) * sizeof(*noisy));
      } else {
        REQUIRE(
            !memcmp(reference_rise, noisy, 2 * rise_frames * sizeof(*noisy)));
        /* The first sample where these otherwise identical attacks diverge
         * is the first sample affected by release, independent of noise RMS. */
        unsigned diverge = rise_frames;
        while (diverge < rise_frames + SR / 100u &&
               !memcmp(reference_rise + 2 * diverge, noisy + 2 * diverge,
                       2 * sizeof(*noisy)))
          ++diverge;
        REQUIRE(diverge < rise_frames + SR / 500u);
      }
      double strongest = 0;
      unsigned peak_ms = 0;
      for (unsigned b = 0; b < rise + 75; b += 5) {
        double rms = noise_window(b, b + 5);
        if (rms > strongest) {
          strongest = rms;
          peak_ms = b;
        }
      }
      REQUIRE(strongest > .002);
      if (decays[d] == CHERRY_NOISE_DECAY_DEFAULT) {
        if (!a)
          fastest_peak = peak_ms;
        if (attacks[a] == CHERRY_NOISE_SHAPE_MAX)
          slowest_peak = peak_ms;
      }
      /* Estimate -60 dB release from two RMS windows at fixed fractions of
       * the displayed time. For 12 ms, the windows contain just 88 samples. */
      unsigned window = release / 6, early_t = rise + release / 10;
      unsigned separation = release / 2;
      double early = noise_window(early_t, early_t + window);
      double late =
          noise_window(early_t + separation, early_t + separation + window);
      double measured = separation * 60.0 / (20.0 * log10(early / late));
      REQUIRE(measured > release * .72 && measured < release * 1.28);
      unsigned cutoff = rise + release * 14 / 10 + 4;
      REQUIRE(cutoff * SR / 1000u < FRAMES);
      REQUIRE(difference(cutoff * SR / 1000u, FRAMES) == 0);
      printf("Attack %u ms, Decay %u ms, measured decay %.1f ms.\n", rise,
             release, measured);
    }
  }
  REQUIRE(slowest_peak >= fastest_peak + 650);
}
static void accumulated_tails(void) {
  const unsigned gap = SR / 6u, hits = 12;
  for (unsigned pass = 0; pass < 2; ++pass) {
    setup(3, pass ? 100 : 0, 76, 0);
    cherry_audio_set_noise_shape(CHERRY_NOISE_SHAPE_MAX,
                                 CHERRY_NOISE_SHAPE_MAX);
    int32_t *out = pass ? noisy : base;
    unsigned frame = 0;
    for (unsigned k = 0; k < hits; ++k) {
      cherry_audio_pluck(4, 106);
      cherry_audio_render(out + 2 * frame, gap, 4096);
      frame += gap;
    }
    cherry_audio_render(out + 2 * frame, FRAMES - frame, 4096);
  }
  /* The same branch is hit again well before its first one-second attack
   * peaks. Its noise must carry through the retriggers and final release. */
  for (unsigned ms = 500; ms <= 3800; ms += 50)
    REQUIRE(noise_window(ms, ms + 50) > 1e-4);
  const unsigned last_hit = (hits - 1u) * gap;
  double body = difference(last_hit + SR, last_hit + SR + SR / 6u);
  double late = difference(last_hit + 5u * SR, last_hit + 5u * SR + SR / 6u);
  REQUIRE(late > 0 && late < body * .006);
  REQUIRE(difference(last_hit + 65u * SR / 10u, FRAMES) == 0);
}
/* New strikes can use the edited envelope without making a current tail jump.
 */
static void change_during_strike(void) {
  const unsigned segment = SR / 2, first = SR / 30;
  for (unsigned pass = 0; pass < 2; ++pass) {
    setup(1, 100, 75, 0);
    cherry_audio_set_noise_shape(CHERRY_NOISE_SHAPE_MAX,
                                 CHERRY_NOISE_SHAPE_MAX);
    cherry_audio_pluck(2, 111);
    int32_t *out = pass ? noisy : base;
    cherry_audio_render(out, first, 4096);
    if (pass)
      cherry_audio_set_noise_shape(0, 0);
    cherry_audio_render(out + 2 * first, segment - first, 4096);
  }
  REQUIRE(!memcmp(base, noisy, 2 * segment * sizeof(*base)));
}
static void effects(void) {
  const unsigned t = cherry_fx_delay_ms(70u) * SR / 1000u;
  for (unsigned type = 0; type < 2; ++type) {
    const unsigned echo = type == 0 ? 100 : 0, room = type == 1 ? 100 : 0;
    const unsigned start = type == 0 ? t : SR / 2;
    const unsigned end = type == 0 ? t + SR / 7 : 3 * SR / 4;
    shaped_strike(base, 0, 0, 0, 0, 0);
    shaped_strike(noisy, 100, 0, 0, 0, 0);
    REQUIRE(difference(start, end) == 0);
    shaped_strike(noisy, 0, 0, 0, echo, room);
    double instrument_tail = difference(start, end);
    REQUIRE(instrument_tail > 1e-5);
    memcpy(base, noisy, sizeof base);
    shaped_strike(noisy, 0, 100, 100, echo, room);
    REQUIRE(!memcmp(base, noisy, sizeof base));
    shaped_strike(noisy, 100, 0, 0, echo, room);
    double strike_noise = difference(0, SR / 25),
           returned_noise = difference(start, end);
    printf("%s: noise at strike %.5f, noise in FX tail %.7f, instrumental "
           "return %.6f.\n",
           type ? "Reverb" : "Echo", strike_noise, returned_noise,
           instrument_tail);
    REQUIRE(strike_noise > 1e-4 && returned_noise > 1e-5);
  }
}
static void stress(void) {
  double peak = 0;
  for (unsigned voice = 0; voice < CHERRY_VOICES; ++voice) {
    CherryParams p = setup(voice, 100, 100, 100);
    cherry_audio_set_noise_shape(CHERRY_NOISE_SHAPE_MAX,
                                 CHERRY_NOISE_SHAPE_MAX);
    cherry_fx_set(100, 15, 100, 100);
    cherry_fx_set_detail(100, 100, 0, 100);
    p.decay = 100;
    p.warmth = 0;
    cherry_audio_set(&p);
    for (unsigned i = 0; i < 800; ++i) {
      if (i % 8 == 0)
        for (unsigned b = 0; b < CHERRY_BRANCHES; ++b)
          cherry_audio_pluck(b, 127);
      cherry_audio_render(block, BLOCK, 4096);
      double block_peak = 0;
      for (unsigned j = 0; j < 2 * BLOCK; ++j)
        block_peak = fmax(block_peak, fabs(block[j] / 8388607.));
      REQUIRE(block_peak > 1e-5);
      peak = fmax(peak, block_peak);
    }
  }
  REQUIRE(peak < 1.);
  printf("Peak under loud, repeated eight-note strikes with full noise %.2f "
         "dBFS.\n",
         20 * log10(peak));
}
int main(void) {
  setvbuf(stdout, NULL, _IONBF, 0);
  silence();
  hits();
  rain();
  envelopes();
  effects();
  change_during_strike();
  accumulated_tails();
  stress();
  puts("Strike noise checks passed.");
  return 0;
}
