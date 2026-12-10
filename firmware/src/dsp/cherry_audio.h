/* SPDX-License-Identifier: GPL-3.0-only */
#ifndef FM1_CHERRY_AUDIO_H
#define FM1_CHERRY_AUDIO_H

#include <stdint.h>
#include "wind_chimes.h"

/* Host regression tools also exercise the previously shipped rain scheduler. */
#if !defined(CHIME_ONLY) && (defined(__APPLE__) || defined(__linux__) || defined(OM_HOST))
#define CHERRY_LEGACY_RAIN 1
#else
#define CHERRY_LEGACY_RAIN 0
#endif

#define CHERRY_BRANCHES 8u
#define CHERRY_DROPS 4u
#define CHERRY_PEARLED_ALUMINUM 9u
#define CHERRY_VOICES 10u
#define CHERRY_SAMPLE_RATE 44100u
#define CHERRY_LOWEST_NOTE 36u    /* C2 to C8, scientific pitch notation */
#define CHERRY_HIGHEST_NOTE 108u
#define CHERRY_LEGACY_HIGHEST_NOTE 96u
#define CHERRY_RANGE_AUTO 255u   /* legacy endpoint following the tonic */
#define CHERRY_NOISE_SHAPE_MAX 200u
#define CHERRY_NOISE_ATTACK_DEFAULT 18u
#define CHERRY_NOISE_DECAY_DEFAULT 55u
#define CHERRY_DEFAULT_PARAMS {2, 0, 43, 66, 64, 40, 1}

typedef struct {
    uint8_t key, scale, rain, warmth, decay, memory, running;
} CherryParams;

typedef struct {
    uint32_t start_ms, impact_ms;
    uint8_t branch, strength; /* strength 1..127, zero means empty */
    uint8_t origin;           /* 0 for sky, otherwise source branch plus one */
} CherryDrop;

typedef struct {
    uint32_t now_ms;
    uint32_t hit_ms[CHERRY_BRANCHES];
    uint8_t hit_strength[CHERRY_BRANCHES]; /* zero until the first strike */
#if CHERRY_LEGACY_RAIN
    CherryDrop drops[CHERRY_DROPS];
#endif
    ChimePose motion;
    uint8_t chime_notes[CHIME_COUNT];
    int16_t pre_master_sample[2];  /* Stereo meter tap before the physical volume control. */
} CherrySnapshot;

/* Initialize before enabling the audio interrupt. One foreground controls
 * producer, one audio producer. Snapshot reads belong in the foreground. */
void cherry_audio_init(uint32_t seed);
void cherry_audio_set(const CherryParams *params);
/* Numeric IDs are stored in patches. The original four precede the voicings. */
enum {
    CHIME_MAJOR_PENTATONIC, CHIME_MINOR_PENTATONIC, CHIME_MAJOR, CHIME_NATURAL_MINOR,
    CHIME_MAJOR_69, CHIME_MINOR_9, CHIME_SUS2, CHIME_MAJOR_9_SHARP_11, CHIME_MODE_COUNT
};
#define CHIME_FIRST_CHORD CHIME_MAJOR_69
extern const uint8_t chime_default_degrees[CHIME_COUNT]; /* Original modeled set and earlier saves. */
extern const uint8_t chime_pearled_degrees[CHIME_COUNT]; /* Pearled Aluminum factory pentatonic. */
const char *cherry_chime_mode_name(unsigned mode);
const uint8_t *cherry_chime_default_degrees(unsigned mode);
/* Publish mode, tonic, and all six edited pitches together for selection/recall. */
void cherry_audio_set_tuning(const CherryParams *params, const uint8_t degrees[CHIME_COUNT]);
/* A chord key of 36..108 is an absolute MIDI root. 0..11 retains the
 * octave-three convention used by previous presets. Scale modes use pitch class. */
unsigned cherry_chime_min_degree(uint8_t key, uint8_t scale);
unsigned cherry_chime_max_degree(uint8_t key, uint8_t scale);
unsigned cherry_chime_max_degree_at(uint8_t key, uint8_t scale, unsigned last_note);
/* Clamp the complete voicing. CHERRY_RANGE_AUTO means its span cannot fit. */
uint8_t cherry_chord_fit_root_at(unsigned mode, const uint8_t degrees[CHIME_COUNT], int requested, unsigned ceiling);
uint8_t cherry_chord_fit_root(unsigned mode, const uint8_t degrees[CHIME_COUNT], int requested);
uint8_t cherry_chime_note(uint8_t key, uint8_t scale, unsigned degree);
void cherry_audio_set_chimes(const uint8_t degrees[CHIME_COUNT]);
/* Strength sets aerodynamic force. Spacing sets the rests between gusts.
 * Variation controls the spread of gust amplitudes independently of spacing. */
void cherry_audio_set_wind(unsigned strength, unsigned spacing, unsigned variation);
/* Chance to repeat the preceding three-gust gesture. 100 holds it. */
void cherry_audio_set_wind_memory(unsigned percent);
/* 0 mutes automatic excitations; 127 gives their original dynamics. */
void cherry_audio_set_max_velocity(unsigned velocity);
/* Changes the sound of future strikes. Existing notes retain their timbre. */
void cherry_audio_set_voice(unsigned index);
/* A short branch-panned rustle at each strike. Mix and Tone are percentages. */
void cherry_audio_set_noise(uint8_t mix, uint8_t tone);
/* Per-strike envelope, always before Echo and Reverb. Attack is time to peak;
 * decay is time from peak to -60 dB. Each encoder spans 0..200, with
 * positions 0..100 retaining the timing of older saved blossoms. */
void cherry_audio_set_noise_shape(uint8_t attack, uint8_t decay);
unsigned cherry_audio_noise_attack_ms(unsigned position);
unsigned cherry_audio_noise_decay_ms(unsigned position);
#if CHERRY_LEGACY_RAIN
uint8_t cherry_audio_note(uint8_t key, uint8_t scale, uint8_t branch);
/* AUTO lower/upper follows tonic +48/+72. Relative weights range from 0
 * through 100. Zero mutes that register for rain, including linked drops. */
void cherry_audio_set_range(unsigned low, unsigned high, unsigned low_weight, unsigned high_weight);
/* Pure lookup shared by the UI and synth. A range containing no scale member
 * yields CHERRY_RANGE_AUTO rather than sounding a pitch outside the limits. */
uint8_t cherry_audio_range_note(uint8_t key, uint8_t scale, uint8_t branch, unsigned low, unsigned high);
void cherry_audio_range_notes(uint8_t out[CHERRY_BRANCHES], uint8_t key, uint8_t scale, unsigned low, unsigned high);
#endif
void cherry_audio_pluck(uint8_t chime, uint8_t velocity); /* 0..5, 1..127 */
void cherry_audio_render(int32_t *output, uint32_t frames, uint32_t master_q12);
void cherry_audio_snapshot(CherrySnapshot *out);
#endif
