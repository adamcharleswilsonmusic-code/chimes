/* SPDX-License-Identifier: GPL-3.0-only */
/* The foreground owns the panel and screen. The audio interrupt owns gusts,
 * chime motion and timestamps for the key lights. */
#include "plat.h"
#include "cherry_scene.h"
#include "../dsp/cherry_audio.h"
#include "../dsp/cherry_fx.h"

static CherryParams cherry_params;
static const char *const cherry_roots[] = {
    "C", "C#", "D", "Eb", "E", "F", "F#", "G", "Ab", "A", "Bb", "B"
};
static const char *const cherry_knobs[] = {"Wind Strength", "Gust Spacing", "Strength Variation", "Max Velocity"};
enum { CHORD_BANKS = CHIME_MODE_COUNT - CHIME_FIRST_CHORD };
/* The four scale choices share the editable degree map of earlier releases.
 * Each chord has its own editable voicing. */
static uint8_t scale_degrees[CHIME_COUNT], chord_degrees[CHORD_BANKS][CHIME_COUNT], selected_chime;
static uint8_t chord_root;  /* Concert MIDI pitch of the chord tonic. */

static uint8_t *cherry_active_degrees(void)
{
    unsigned mode = cherry_params.scale;
    return mode < CHIME_FIRST_CHORD ? scale_degrees : chord_degrees[mode - CHIME_FIRST_CHORD];
}
enum { PANEL_GUST_SPACING_DEFAULT = 40u, PANEL_GUST_VARIATION_DEFAULT = 50u };
static uint8_t gust_spacing, strength_variation, max_velocity, wind_memory;
enum { EDIT_TONE, EDIT_DECAY, EDIT_WIND_MEMORY, EDIT_FIELDS };
static const char *const edit_labels[EDIT_FIELDS] = {"Tone", "Decay", "Wind Memory"};
static uint8_t *const edit_values[EDIT_FIELDS] = {&cherry_params.warmth, &cherry_params.decay, &wind_memory};

/* Keep the first four settings in v3 garden order. */
enum { FX_ECHO_MIX, FX_ECHO_TIME, FX_REVERB_MIX, FX_REVERB_DECAY,
       FX_FEEDBACK, FX_FILTER, FX_DAMPING, FX_WIDTH, FX_CONTROL_COUNT };
static const uint8_t cherry_fx_defaults[FX_CONTROL_COUNT] = {0, 45, 0, 55, 41, 75, 42, 75};
static const uint8_t cherry_fx_knobs[2][4] = {
    {FX_ECHO_MIX, FX_ECHO_TIME, FX_FEEDBACK, FX_FILTER},
    {FX_REVERB_MIX, FX_REVERB_DECAY, FX_DAMPING, FX_WIDTH}
};
static const char *const cherry_fx_labels[2][4] = {
    {"Mix", "Time", "Feedback", "Filter"},
    {"Mix", "Decay", "Damping", "Width"}
};
static uint8_t cherry_fx_values[FX_CONTROL_COUNT];
enum { EFFECT_ECHO, EFFECT_REVERB, EFFECT_NOISE, EFFECT_COUNT };
enum { NOISE_MIX, NOISE_TONE, NOISE_ATTACK, NOISE_DECAY, NOISE_CONTROL_COUNT };
static const uint8_t cherry_noise_defaults[NOISE_CONTROL_COUNT] = {
    0, 40, CHERRY_NOISE_ATTACK_DEFAULT, CHERRY_NOISE_DECAY_DEFAULT
};
static uint8_t cherry_noise[NOISE_CONTROL_COUNT];
enum { PAGE_GARDEN, PAGE_FX, PAGE_GLOBAL, PAGE_EDIT };
static uint8_t cherry_page, cherry_fx_effect;
enum { RANGE_LOW, RANGE_HIGH, RANGE_LOW_WEIGHT, RANGE_HIGH_WEIGHT, RANGE_CONTROLS };
static const uint8_t cherry_range_defaults[RANGE_CONTROLS] = {CHERRY_RANGE_AUTO, CHERRY_RANGE_AUTO, 100, 100};
static uint8_t cherry_range[RANGE_CONTROLS];
static char hint_label[24], hint_value[24];
static uint32_t hint_started;
static uint32_t octave_pending;

typedef struct {
    uint32_t magic;
    uint8_t version;
    CherryParams params;
    uint8_t voice, fx[FX_CONTROL_COUNT], range[RANGE_CONTROLS], noise[NOISE_CONTROL_COUNT], max_velocity, chord_root, wind_memory;
    uint8_t degrees[CHIME_COUNT], spacing, variation;
    uint8_t chords[CHORD_BANKS][CHIME_COUNT];
} CherryPatch;

#define CHERRY_PATCH_MAGIC 0x59524843u /* "CHRY" */
#define CHERRY_PATCH_V1_BYTES 12
#define CHERRY_PATCH_V2_BYTES 16
#define CHERRY_PATCH_V3_BYTES 20
#define CHERRY_PATCH_V4_BYTES 24
#define CHERRY_PATCH_V5_V6_BYTES 28
#define CHERRY_PATCH_V7_V10_BYTES 32
#define CHERRY_PATCH_V11_V12_BYTES 40
enum { CHERRY_V14_V15_VOICES = 9u, CHERRY_PATCH_SAMPLED = 16u, CHERRY_PATCH_BRIGHT = 17u, CHERRY_PATCH_HIGH = 18u };
static const uint8_t bright_v17_degrees[CHIME_COUNT] = {15, 17, 18, 20, 21, 22};
_Static_assert(sizeof(CherryParams) == 7 && sizeof(CherryPatch) == 64 && CHIME_COUNT == 6u,
               "the saved garden layout is shared across firmware releases");

static int same_chime_degrees(const uint8_t a[CHIME_COUNT], const uint8_t b[CHIME_COUNT])
{
    for (unsigned i=0; i<CHIME_COUNT; ++i)
        if (a[i] != b[i]) return 0;
    return 1;
}

static int cherry_patch_load(int startup)
{
    CherryPatch patch = {0};
    int size = plat_store_load(OBJ_CHERRY, &patch, sizeof patch);
    if (patch.magic != CHERRY_PATCH_MAGIC)
        return 0;
    if (patch.version == 1u && size == CHERRY_PATCH_V1_BYTES) {
        patch.voice = 0;
    } else if (!((patch.version == 2u && size == CHERRY_PATCH_V2_BYTES) ||
                 (patch.version == 3u && size == CHERRY_PATCH_V3_BYTES) ||
                 (patch.version == 4u && size == CHERRY_PATCH_V4_BYTES) ||
                 ((patch.version == 5u || patch.version == 6u) && size == CHERRY_PATCH_V5_V6_BYTES) ||
                 (patch.version >= 7u && patch.version <= 10u && size == CHERRY_PATCH_V7_V10_BYTES) ||
                 ((patch.version == 11u || patch.version == 12u) && size == CHERRY_PATCH_V11_V12_BYTES) ||
                 ((patch.version >= 13u && patch.version <= CHERRY_PATCH_HIGH) && size == (int)sizeof patch))) {
        return 0;
    }
    if (patch.voice >= CHERRY_VOICES || (patch.version < 14u && patch.voice >= 6u) ||
        (patch.version < CHERRY_PATCH_SAMPLED && patch.voice >= CHERRY_V14_V15_VOICES))
        return 0;
    /* v7 stored decay here, with a routing flag in the following byte.
     * v8 used the decay byte itself for routing. */
    if (patch.version == 7u && patch.max_velocity > 1u)
        return 0;
    if (patch.version == 8u) {
        if (patch.noise[NOISE_DECAY] > 1u)
            return 0;
        patch.noise[NOISE_DECAY] = CHERRY_NOISE_DECAY_DEFAULT;
    }
    for (unsigned i = 0; i < NOISE_CONTROL_COUNT; ++i) {
        if (patch.version < 6u || (patch.version == 6u && i >= NOISE_ATTACK))
            patch.noise[i] = cherry_noise_defaults[i];
        unsigned maximum = patch.version >= 10u && i >= NOISE_ATTACK ? CHERRY_NOISE_SHAPE_MAX : 100u;
        if (patch.noise[i] > maximum)
            return 0;
    }
    for (unsigned i = 0; i < FX_CONTROL_COUNT; ++i) {
        if (patch.version < 3u || (patch.version == 3u && i >= FX_FEEDBACK))
            patch.fx[i] = cherry_fx_defaults[i];
        if (patch.fx[i] > 100u)
            return 0;
    }
    CherryParams *p = &patch.params;
    unsigned mode_count = patch.version < 13u ? CHIME_FIRST_CHORD : CHIME_MODE_COUNT;
    unsigned last_note = patch.version < CHERRY_PATCH_HIGH ? CHERRY_LEGACY_HIGHEST_NOTE : CHERRY_HIGHEST_NOTE;
    unsigned last_degree = patch.version < CHERRY_PATCH_HIGH ? 35u : CHIME_DEGREE_MAX;
    int absolute_key = patch.version >= 14u && p->scale >= CHIME_FIRST_CHORD;
    if ((absolute_key ? (p->key < CHERRY_LOWEST_NOTE || p->key > last_note) : p->key >= 12u) ||
        p->scale >= mode_count || p->running > 1u ||
        p->rain > 100u || p->warmth > 100u || p->decay > 100u || p->memory > 100u)
        return 0;
    if (patch.version < 5u) {
        for (unsigned i = 0; i < RANGE_CONTROLS; ++i)
            patch.range[i] = cherry_range_defaults[i];
    } else {
        unsigned low = patch.range[RANGE_LOW], high = patch.range[RANGE_HIGH];
        if (!(low == CHERRY_RANGE_AUTO && high == CHERRY_RANGE_AUTO) &&
            (low < CHERRY_LOWEST_NOTE || high > last_note || low > high))
            return 0;
        if (patch.range[RANGE_LOW_WEIGHT] > 100u || patch.range[RANGE_HIGH_WEIGHT] > 100u)
            return 0;
    }
    if (patch.version < 11u) {
        patch.spacing = PANEL_GUST_SPACING_DEFAULT;
        patch.variation = PANEL_GUST_VARIATION_DEFAULT;
        for (unsigned i = 0; i < CHIME_COUNT; ++i) {
            patch.degrees[i] = chime_default_degrees[i];
            if (patch.range[RANGE_LOW] != CHERRY_RANGE_AUTO) {
                /* Fit the new set of six to an explicitly saved pitch span. */
                unsigned low = patch.range[RANGE_LOW], high = patch.range[RANGE_HIGH];
                unsigned target = low + ((high - low) * i + (CHIME_COUNT - 1u) / 2u) / (CHIME_COUNT - 1u);
                unsigned distance = 128;
                for (unsigned j = 0; j <= cherry_chime_max_degree_at(p->key, p->scale, last_note); ++j) {
                    unsigned note = cherry_chime_note(p->key, p->scale, j);
                    unsigned d = note < target ? target - note : note - target;
                    if (d < distance) {
                        distance = d;
                        patch.degrees[i] = (uint8_t)j;
                    }
                }
            }
        }
    } else {
        if (patch.spacing > 100 || patch.variation > 100)
            return 0;
        for (unsigned i = 0; i < CHIME_COUNT; ++i)
            if (patch.degrees[i] > last_degree)
                return 0;
    }
    /* Byte 29 was reserved in v11 and a routing flag in the temporary v7
     * schema. From v12 onward it stores the automatic strike velocity. */
    if (patch.version < 12u)
        patch.max_velocity = 127u;
    if (patch.max_velocity > 127u)
        return 0;
    for (unsigned bank = 0; bank < CHORD_BANKS; ++bank) {
        unsigned mode = CHIME_FIRST_CHORD + bank;
        const uint8_t *defaults = cherry_chime_default_degrees(mode);
        unsigned maximum = cherry_chime_max_degree_at(patch.version < 14u ? 0 : CHERRY_LOWEST_NOTE, mode, last_note);
        for (unsigned i = 0; i < CHIME_COUNT; ++i) {
            if (patch.version < 13u)
                patch.chords[bank][i] = defaults[i];
            else if (patch.chords[bank][i] > maximum)
                return 0;
        }
        if (patch.version >= 14u && cherry_chord_fit_root_at(mode, patch.chords[bank], 48, last_note) == CHERRY_RANGE_AUTO)
            return 0;
    }
    if (patch.version < 14u) {
        patch.chord_root = (uint8_t)(48u + p->key);
        if (p->scale >= CHIME_FIRST_CHORD) {
            /* v13 could clip an individual tube at C7 when the key changed.
             * Preserve those actual pitches when loading that older voicing. */
            unsigned highest = cherry_chime_max_degree_at(p->key, p->scale, last_note);
            uint8_t *degrees = patch.chords[p->scale - CHIME_FIRST_CHORD];
            for (unsigned i = 0; i < CHIME_COUNT; ++i)
                if (degrees[i] > highest) degrees[i] = (uint8_t)highest;
            p->key = patch.chord_root;
        }
    } else {
        if (patch.chord_root < CHERRY_LOWEST_NOTE || patch.chord_root > last_note)
            return 0;
        if (p->scale >= CHIME_FIRST_CHORD) {
            const uint8_t *degrees = patch.chords[p->scale - CHIME_FIRST_CHORD];
            if (patch.chord_root != p->key ||
                cherry_chord_fit_root_at(p->scale, degrees, patch.chord_root, last_note) != patch.chord_root)
                return 0;
        }
    }
    /* Wind Memory first occupied byte 31 in v15. Earlier records use
     * params.memory for the separate rain sequencer and have no wind loop. */
    if (patch.version < 15u)
        patch.wind_memory = 0;
    if (patch.wind_memory > 100u)
        return 0;
    if (patch.version < CHERRY_PATCH_HIGH && p->scale < CHIME_FIRST_CHORD) {
        /* A saved change of key could leave its highest degrees beyond C7.
         * Keep the same audible scale notes when reopening that tuning. */
        unsigned highest = cherry_chime_max_degree_at(p->key, p->scale, last_note);
        for (unsigned i = 0; i < CHIME_COUNT; ++i)
            if (patch.degrees[i] > highest) patch.degrees[i] = (uint8_t)highest;
    }
    /* Some older slots carried the first six D pitches through several
     * firmware releases. Identify the sounding scale from its degrees;
     * the separately remembered chord root does not determine its pitch.
     * Recall still offers the older slot exactly as saved. */
    if (startup && patch.version < CHERRY_PATCH_HIGH &&
        p->scale == CHIME_MAJOR_PENTATONIC && p->key == 2u &&
        (patch.version >= 11u || patch.range[RANGE_LOW] == CHERRY_RANGE_AUTO) &&
        (same_chime_degrees(patch.degrees, chime_default_degrees) ||
         same_chime_degrees(patch.degrees, bright_v17_degrees))) {
        for (unsigned i = 0; i < CHIME_COUNT; ++i) patch.degrees[i] = chime_pearled_degrees[i];
        if (patch.chord_root == 50u || patch.chord_root == 62u) {
            int factory_chords = 1;
            for (unsigned bank = 0; bank < CHORD_BANKS; ++bank)
                if (!same_chime_degrees(patch.chords[bank], cherry_chime_default_degrees(CHIME_FIRST_CHORD + bank)))
                    factory_chords = 0;
            if (factory_chords) patch.chord_root = 74u;
        }
    }
    wind_memory = patch.wind_memory;
    chord_root = patch.chord_root;
    max_velocity = patch.max_velocity;
    gust_spacing = patch.spacing;
    strength_variation = patch.variation;
    for (unsigned i = 0; i < CHIME_COUNT; ++i) {
        scale_degrees[i] = patch.degrees[i];
        for (unsigned bank = 0; bank < CHORD_BANKS; ++bank)
            chord_degrees[bank][i] = patch.chords[bank][i];
    }
    cherry_params = *p;
    for (unsigned i = 0; i < FX_CONTROL_COUNT; ++i)
        cherry_fx_values[i] = patch.fx[i];
    for (unsigned i = 0; i < RANGE_CONTROLS; ++i)
        cherry_range[i] = patch.range[i];
    for (unsigned i = 0; i < NOISE_CONTROL_COUNT; ++i)
        cherry_noise[i] = patch.noise[i];
    return 1;
}

static void cherry_apply_fx(void)
{
    cherry_fx_set(cherry_fx_values[FX_ECHO_MIX], cherry_fx_values[FX_ECHO_TIME],
                  cherry_fx_values[FX_REVERB_MIX], cherry_fx_values[FX_REVERB_DECAY]);
    cherry_fx_set_detail(cherry_fx_values[FX_FEEDBACK], cherry_fx_values[FX_FILTER],
                         cherry_fx_values[FX_DAMPING], cherry_fx_values[FX_WIDTH]);
}

static void cherry_apply_noise(void)
{
    cherry_audio_set_noise(cherry_noise[NOISE_MIX], cherry_noise[NOISE_TONE]);
    cherry_audio_set_noise_shape(cherry_noise[NOISE_ATTACK], cherry_noise[NOISE_DECAY]);
}

static void cherry_apply_wind(void)
{
    cherry_audio_set_wind(cherry_params.rain, gust_spacing, strength_variation);
}

static uint8_t cherry_branch_pitch(unsigned chime)
{
    return cherry_chime_note(cherry_params.key, cherry_params.scale, cherry_active_degrees()[chime]);
}

/* Copy status strings because the update countdown and knob values live on
 * their callers' stacks. The idle screen is the entire garden. */
static void cherry_copy_hint(char dst[24], const char *src)
{
    unsigned i = 0;
    while (i < 23u && src[i]) {
        dst[i] = src[i];
        ++i;
    }
    dst[i] = 0;
}

static void ui_say(const char *label, const char *detail)
{
    cherry_copy_hint(hint_label, label);
    cherry_copy_hint(hint_value, detail);
    hint_started = plat_ms();
}

static void cherry_show_tuning(void)
{
    char root[4];
    const char *name = cherry_roots[cherry_params.key % 12u];
    unsigned n = 0;
    while (*name) root[n++] = *name++;
    if (cherry_params.scale >= CHIME_FIRST_CHORD)
        root[n++] = (char)('0' + chord_root / 12u - 1u);
    root[n] = 0;
    ui_say(root, cherry_chime_mode_name(cherry_params.scale));
}

static unsigned cherry_wrap(int value, int count)
{
    int wrapped = value % count;
    return (unsigned)(wrapped < 0 ? wrapped + count : wrapped);
}

/* The front panel uses whole values with at most four digits. */
static void cherry_number(char result[12], unsigned value, const char *unit)
{
    unsigned divisor = 1, n = 0;
    while (value / divisor >= 10u)
        divisor *= 10u;
    do {
        result[n++] = (char)('0' + value / divisor);
        value %= divisor;
        divisor /= 10u;
    } while (divisor);
    while (*unit)
        result[n++] = *unit++;
    result[n] = 0;
}

static void cherry_duration(char value[12], unsigned ms)
{
    if (ms < 1000u) {
        cherry_number(value, ms, "ms");
        return;
    }
    unsigned hundredths = (ms + 5u) / 10u;
    char fraction[] = {'.', (char)('0' + hundredths / 10u % 10u),
                       (char)('0' + hundredths % 10u), 's', 0};
    cherry_number(value, hundredths / 100u, fraction);
}

static void cherry_fx_readout(char value[12], unsigned control)
{
    unsigned setting = cherry_fx_values[control];
    if (control == FX_ECHO_TIME) {
        cherry_number(value, cherry_fx_delay_ms(setting), "ms");
    } else if (control == FX_REVERB_DECAY) {
        unsigned tenths = (cherry_fx_decay_ms(setting) + 50u) / 100u;
        char fraction[4] = {'.', (char)('0' + tenths % 10u), 's', 0};
        cherry_number(value, tenths / 10u, fraction);
    } else if (control == FX_FILTER) {
        cherry_number(value, cherry_fx_filter_hz(setting), "Hz");
    } else {
        cherry_number(value, setting, "%");
    }
}

static void cherry_pitch_readout(char value[12], unsigned chime)
{
    unsigned midi = cherry_branch_pitch(chime), n = 0;
    int written = (int)midi;
    if (cherry_params.scale >= CHIME_FIRST_CHORD) {
        /* A raised fourth uses the tonic's fourth letter (D to G#).
         * The octave belongs to the written letter, including Cb and B#. */
        static const uint8_t steps[12] = {0,1,1,2,2,3,3,4,5,5,6,6};
        static const uint8_t naturals[7] = {9,11,0,2,4,5,7}; /* A through G */
        unsigned key = cherry_params.key % 12u;
        unsigned interval = (midi + 12u - key) % 12u;
        unsigned letter = (cherry_roots[key][0] - 'A' + steps[interval]) % 7u;
        int alteration = (int)((midi + 18u - naturals[letter]) % 12u) - 6;
        value[n++] = (char)('A' + letter);
        int count = alteration < 0 ? -alteration : alteration;
        for (int i = 0; i < count; ++i)
            value[n++] = alteration < 0 ? 'b' : '#';
        written -= alteration;
    } else {
        const char *name = cherry_roots[midi % 12u];
        while (*name)
            value[n++] = *name++;
    }
    value[n++] = (char)('0' + written / 12 - 1);
    value[n] = 0;
}

static void cherry_adjust_controls(void)
{
    int root = plat_enc(EN_SELECT), scale = plat_enc(EN_ALGO);
    if (plat_enc(EN_PRESET))
        ui_say("SAVE stores", "ARP recalls");
    if (cherry_page == PAGE_FX && root) {
        cherry_fx_effect = (uint8_t)cherry_wrap((int)cherry_fx_effect + root % EFFECT_COUNT, EFFECT_COUNT);
        hint_label[0] = 0;
        root = 0;
    }
    if (cherry_page == PAGE_GLOBAL && root) {
        selected_chime = (uint8_t)cherry_wrap((int)selected_chime + root % (int)CHIME_COUNT, CHIME_COUNT);
        hint_label[0] = 0;
        root = 0;
    }
    int tuning_changed = root || scale;
    int changed = 0;
    if (tuning_changed) {
        unsigned old_mode = cherry_params.scale;
        unsigned mode = cherry_wrap((int)old_mode + scale % (int)CHIME_MODE_COUNT, CHIME_MODE_COUNT);
        cherry_params.scale = (uint8_t)mode;
        if (mode >= CHIME_FIRST_CHORD) {
            const uint8_t *degrees = cherry_active_degrees();
            if (mode != old_mode) {
                /* Keep the pitch class across Algorithm changes. If this
                 * voicing needs more headroom, try the same tonic an octave
                 * lower or higher before choosing the nearest valid pitch. */
                int requested = (chord_root / 12) * 12 + cherry_params.key % 12;
                int safe = cherry_chord_fit_root(mode, degrees, requested);
                int distance = safe - requested;
                if (distance) {
                    int octaves = distance > 0 ? (distance + 11) / 12 : (distance - 11) / 12;
                    int same_key = requested + octaves * 12;
                    if (cherry_chord_fit_root(mode, degrees, same_key) == same_key)
                        safe = same_key;
                }
                chord_root = (uint8_t)safe;
            }
            chord_root = cherry_chord_fit_root(mode, degrees, (int)chord_root + clamp(root, -127, 127));
            cherry_params.key = chord_root;
        } else {
            cherry_params.key = (uint8_t)cherry_wrap((int)cherry_params.key + root % 12, 12);
        }
        cherry_show_tuning();
    }
    uint8_t *const wind_knobs[] = {&cherry_params.rain, &gust_spacing, &strength_variation};
    int fx_changed = 0, wind_changed = 0, noise_changed = 0, audition = 0;
    for (unsigned i = 0; i < 4u; ++i) {
        int delta = plat_enc(EN_K1 + (int)i);
        if (!delta)
            continue;
        if (cherry_page == PAGE_FX && cherry_fx_effect == EFFECT_NOISE) {
            int maximum = i >= NOISE_ATTACK ? CHERRY_NOISE_SHAPE_MAX : 100u;
            cherry_noise[i] = (uint8_t)clamp(cherry_noise[i] + 2 * delta, 0, maximum);
            noise_changed = 1;
            continue;
        }
        if (cherry_page == PAGE_GLOBAL) {
            if (i == 0) {
                int minimum = (int)cherry_chime_min_degree(cherry_params.key, cherry_params.scale);
                int maximum = (int)cherry_chime_max_degree(cherry_params.key, cherry_params.scale);
                uint8_t *degrees = cherry_active_degrees();
                int previous = clamp(degrees[selected_chime], minimum, maximum);
                int degree = clamp(previous + clamp(delta, -127, 127), minimum, maximum);
                if (degree != previous) {
                    degrees[selected_chime] = (uint8_t)degree;
                    audition = 1;
                }
            }
        } else if (cherry_page == PAGE_EDIT) {
            if (i < EDIT_FIELDS) {
                const int step = i == EDIT_WIND_MEMORY ? 1 : 2;
                uint8_t *value = edit_values[i];
                *value = (uint8_t)clamp(*value + step * clamp(delta, -100, 100), 0, 100);
                if (i == EDIT_WIND_MEMORY)
                    cherry_audio_set_wind_memory(*value);
                else
                    changed = 1;
            }
        } else if (cherry_page == PAGE_FX) {
            uint8_t *value = &cherry_fx_values[cherry_fx_knobs[cherry_fx_effect][i]];
            *value = (uint8_t)clamp(*value + 2 * delta, 0, 100);
            fx_changed = 1;
        } else {
            char number[12];
            if (i < 3u) {
                uint8_t *value = wind_knobs[i];
                *value = (uint8_t)clamp(*value + 2 * delta, 0, 100);
                cherry_number(number, *value, "%");
                wind_changed = 1;
            } else {
                max_velocity = (uint8_t)clamp(max_velocity + delta, 0, 127);
                cherry_audio_set_max_velocity(max_velocity);
                cherry_number(number, max_velocity, "");
            }
            ui_say(cherry_knobs[i], number);
        }
    }
    if (tuning_changed || audition)
        cherry_audio_set_tuning(&cherry_params, cherry_active_degrees());
    else if (changed)
        cherry_audio_set(&cherry_params);
    if (fx_changed)
        cherry_apply_fx();
    if (wind_changed)
        cherry_apply_wind();
    if (audition)
        cherry_audio_pluck(selected_chime, 100u);
    if (noise_changed)
        cherry_apply_noise();
}

static unsigned cherry_key_branch(unsigned key)
{
    return key * CHIME_COUNT / NKEYS;
}

static int cherry_step_octave(int direction)
{
    uint8_t mode = cherry_params.scale, key = cherry_params.key;
    uint8_t *degrees = cherry_active_degrees();
    if (mode >= CHIME_FIRST_CHORD) {
        int requested = chord_root + 12 * direction;
        if (cherry_chord_fit_root(mode, degrees, requested) != requested)
            return 0;
        cherry_params.key = chord_root = (uint8_t)requested;
    } else {
        int low = (int)cherry_chime_min_degree(key, mode);
        int high = (int)cherry_chime_max_degree(key, mode);
        int octave = high - (int)cherry_chime_max_degree_at(key, mode, CHERRY_HIGHEST_NOTE - 12u);
        uint8_t next[CHIME_COUNT];
        for (unsigned i = 0; i < CHIME_COUNT; ++i) {
            /* Scale switches share their degrees and can clip an edited
             * tube. Transpose the pitch actually sounding in this scale. */
            int degree = clamp(degrees[i], low, high) + direction * octave;
            if (degree < low || degree > high)
                return 0;
            next[i] = (uint8_t)degree;
        }
        for (unsigned i = 0; i < CHIME_COUNT; ++i)
            degrees[i] = next[i];
    }
    cherry_audio_set_tuning(&cherry_params, degrees);
    return 1;
}

static void cherry_octave_buttons(uint32_t pressed)
{
    const uint32_t down = 1u << B_OCTDN, up = 1u << B_OCTUP;
    const uint32_t mask = down | up;
    octave_pending |= pressed & mask;
    if (!octave_pending)
        return;
    uint32_t held = plat_buttons();
    /* Both buttons together belong to system update. Waiting for release
     * also catches the common case where they are pressed a moment apart. */
    if (cherry_page != PAGE_GARDEN || (pressed & ~mask) || (held & mask) == mask)
        octave_pending = mask;
    if (held & mask)
        return;
    if (octave_pending != mask) {
        int direction = octave_pending == up ? 1 : -1;
        if (cherry_step_octave(direction))
            ui_say("All chimes", direction > 0 ? "Octave up" : "Octave down");
        else
            ui_say("All chimes", direction > 0 ? "Upper limit" : "Lower limit");
    }
    octave_pending = 0;
}

static unsigned cherry_midi_branch(int note)
{
    uint8_t pitches[CHIME_COUNT];
    int low = 127, high = 0;
    for (unsigned i = 0; i < CHIME_COUNT; ++i) {
        pitches[i] = cherry_branch_pitch(i);
        if (pitches[i] < low) low = pitches[i];
        if (pitches[i] > high) high = pitches[i];
    }
    while (note < low && note + 12 <= high) note += 12;
    while (note > high && note - 12 >= low) note -= 12;
    unsigned best = 0;
    int best_distance = 128;
    for (unsigned i = 0; i < CHIME_COUNT; ++i) {
        int distance = note - pitches[i];
        if (distance < 0) distance = -distance;
        if (distance < best_distance) {
            best_distance = distance;
            best = i;
        }
    }
    return best;
}

static void ui_discard_input(void)
{
    uint32_t ignored;
    octave_pending = 0;
    plat_button_presses();
    plat_key_presses();
    for (int i = 0; i < NE; ++i)
        plat_enc(i);
    for (unsigned i = 0; i < 64u && plat_midi_in(&ignored); ++i) { }
}

static void ui_input_only(void)
{
    uint32_t pressed = plat_button_presses();
    if (pressed & (1u << B_FX)) {
        cherry_page = cherry_page == PAGE_FX ? PAGE_GARDEN : PAGE_FX;
        hint_label[0] = 0;
    } else if (pressed & (1u << B_GLO)) {
        cherry_page = cherry_page == PAGE_GLOBAL ? PAGE_GARDEN : PAGE_GLOBAL;
        hint_label[0] = 0;
    } else if (pressed & (1u << B_EDIT)) {
        cherry_page = cherry_page == PAGE_EDIT ? PAGE_GARDEN : PAGE_EDIT;
        hint_label[0] = 0;
    }
    cherry_adjust_controls();
    cherry_octave_buttons(pressed);
    if (pressed & (1u << B_SEL))
        cherry_show_tuning();
    if (pressed & (1u << B_PLAY)) {
        cherry_params.running ^= 1u;
        cherry_audio_set(&cherry_params);
        ui_say("Wind", cherry_params.running ? "Playing" : "Paused");
    }
    if (pressed & (1u << B_HOME)) {
        cherry_page = PAGE_GARDEN;
        hint_label[0] = 0;
    } else if (pressed & (1u << B_ARP)) {
        if (cherry_patch_load(0)) {
            cherry_audio_set_tuning(&cherry_params, cherry_active_degrees());
            cherry_audio_set_voice(CHERRY_PEARLED_ALUMINUM);
            cherry_apply_fx();
            cherry_audio_set_max_velocity(max_velocity);
            cherry_apply_wind();
            cherry_audio_set_wind_memory(wind_memory);
            cherry_apply_noise();
            ui_say("Recall", "Chimes loaded");
        } else {
            ui_say("Recall", "No saved chimes");
        }
    } else if (pressed & (1u << B_SAVE)) {
        CherryPatch patch = {.magic = CHERRY_PATCH_MAGIC, .version = CHERRY_PATCH_HIGH,
                             .params = cherry_params, .chord_root = chord_root, .voice = CHERRY_PEARLED_ALUMINUM,
                             .max_velocity = max_velocity, .wind_memory = wind_memory,
                             .spacing = gust_spacing, .variation = strength_variation};
        for (unsigned i = 0; i < CHIME_COUNT; ++i) {
            patch.degrees[i] = scale_degrees[i];
            for (unsigned bank = 0; bank < CHORD_BANKS; ++bank)
                patch.chords[bank][i] = chord_degrees[bank][i];
        }
        for (unsigned i = 0; i < FX_CONTROL_COUNT; ++i)
            patch.fx[i] = cherry_fx_values[i];
        for (unsigned i = 0; i < RANGE_CONTROLS; ++i)
            patch.range[i] = cherry_range[i];
        for (unsigned i = 0; i < NOISE_CONTROL_COUNT; ++i)
            patch.noise[i] = cherry_noise[i];
        int result = plat_store_save(OBJ_CHERRY, &patch, sizeof patch);
        ui_say("Save", result == 0 ? "Chimes saved" :
                       result == PLAT_STORE_OCCUPIED ? "Storage in use" : "Write failed");
    }
    uint32_t keys = plat_key_presses(), packet, branches = 0;
    for (unsigned i = 0; i < NKEYS; ++i)
        if ((keys >> i) & 1u)
            branches |= 1u << cherry_key_branch(i);
    for (unsigned i = 0; i < CHIME_COUNT; ++i)
        if ((branches >> i) & 1u)
            cherry_audio_pluck((uint8_t)i, 100u);
    for (unsigned i = 0; i < 64u && plat_midi_in(&packet); ++i) {
        unsigned status = (packet >> 8) & 0xf0u, velocity = packet >> 24 & 0x7fu;
        if (status == 0x90u && velocity) {
            unsigned branch = cherry_midi_branch((int)(packet >> 16 & 0x7fu));
            if (branch < CHIME_COUNT)
                cherry_audio_pluck((uint8_t)branch, (uint8_t)velocity);
        }
    }
}

enum { CHIME_KEY_FADE_MS = 1200u, CHIME_LED_FLOOR = 4u };

static void cherry_leds(const CherrySnapshot *s)
{
    uint8_t levels[NKEYS];
    uint32_t held = plat_keys();
    for (unsigned i = 0; i < NKEYS; ++i) {
        unsigned branch = cherry_key_branch(i);
        uint32_t age = s->now_ms - s->hit_ms[branch];
        levels[i] = 0;
        if (s->hit_strength[branch] && age < CHIME_KEY_FADE_MS) {
            unsigned peak = 12u + s->hit_strength[branch] * (PLAT_LED_FULL - 12u) / 127u;
            unsigned remaining = CHIME_KEY_FADE_MS - age;
            /* Ease into the dim tail. Its four evenly spaced pulses per cycle
             * keep the longest dark interval as short as on the old driver. */
            unsigned curve = remaining * (remaining + CHIME_KEY_FADE_MS);
            unsigned scale = 2u * CHIME_KEY_FADE_MS * CHIME_KEY_FADE_MS;
            levels[i] = (uint8_t)(CHIME_LED_FLOOR + ((peak - CHIME_LED_FLOOR) * curve + scale / 2u) / scale);
        }
        if ((held >> i) & 1u)
            levels[i] = PLAT_LED_FULL;
    }
    uint32_t buttons = (uint32_t)cherry_params.running << B_PLAY | (uint32_t)(cherry_page == PAGE_FX) << B_FX |
                       (uint32_t)(cherry_page == PAGE_GLOBAL) << B_GLO |
                       (uint32_t)(cherry_page == PAGE_EDIT) << B_EDIT;
    plat_led_levels(buttons, levels);
}

static void cherry_app_init(uint32_t seed)
{
    cherry_params = (CherryParams)CHERRY_DEFAULT_PARAMS;
    chord_root = (uint8_t)(72u + cherry_params.key);
    cherry_fx_effect = selected_chime = 0;
    octave_pending = 0;
    gust_spacing = PANEL_GUST_SPACING_DEFAULT;
    strength_variation = PANEL_GUST_VARIATION_DEFAULT;
    max_velocity = 127u;
    wind_memory = 0;
    for (unsigned i = 0; i < CHIME_COUNT; ++i)
        scale_degrees[i] = chime_pearled_degrees[i];
    for (unsigned bank = 0; bank < CHORD_BANKS; ++bank) {
        const uint8_t *defaults = cherry_chime_default_degrees(CHIME_FIRST_CHORD + bank);
        for (unsigned i = 0; i < CHIME_COUNT; ++i)
            chord_degrees[bank][i] = defaults[i];
    }
    cherry_page = PAGE_GARDEN;
    for (unsigned i = 0; i < FX_CONTROL_COUNT; ++i)
        cherry_fx_values[i] = cherry_fx_defaults[i];
    for (unsigned i = 0; i < RANGE_CONTROLS; ++i)
        cherry_range[i] = cherry_range_defaults[i];
    for (unsigned i = 0; i < NOISE_CONTROL_COUNT; ++i)
        cherry_noise[i] = cherry_noise_defaults[i];
    cherry_patch_load(1);
    cherry_scene_init();
    cherry_audio_init(seed);
    cherry_audio_set_tuning(&cherry_params, cherry_active_degrees());
    cherry_audio_set_voice(CHERRY_PEARLED_ALUMINUM);
    cherry_apply_fx();
    cherry_audio_set_max_velocity(max_velocity);
    cherry_apply_wind();
    cherry_audio_set_wind_memory(wind_memory);
    cherry_apply_noise();
    ui_say("Chimes", "Pearled Aluminum");
    plat_glow(0);
}

static void ui_frame(void)
{
    CherrySnapshot scene;
    cherry_audio_snapshot(&scene);
    cherry_leds(&scene);
    lcd_sync();
    _Static_assert(CV_MAX >= 240u * 240u, "the instrument needs a full LCD canvas");
    cherry_scene_draw(cv_px, &scene, CHERRY_PEARLED_ALUMINUM);
    cv_w = cv_h = 240u;
    cv_band(0, 240);
    int noise_page = cherry_page == PAGE_FX && cherry_fx_effect == EFFECT_NOISE;
    const uint16_t panel = RGB(15, 34, 38), accent = RGB(251, 208, 136);
    const uint16_t ink = RGB(250, 244, 222), secondary = RGB(176, 198, 190);
    if (cherry_page != PAGE_GARDEN) {
        cv_rect(4, 174, 232, 64, panel);
        if (cherry_page == PAGE_FX) {
            static const char *const names[EFFECT_COUNT] = {"Echo", "Reverb", "Noise"};
            static const uint8_t tabs[EFFECT_COUNT] = {92, 141, 196};
            cv_text(9, 176, &FONT_S, "FX / Select", secondary);
            for (unsigned i = 0; i < EFFECT_COUNT; ++i)
                cv_text(tabs[i], 176, &FONT_B, names[i], i == cherry_fx_effect ? accent : secondary);
            cv_rect(tabs[cherry_fx_effect], 192, text_w(&FONT_B, names[cherry_fx_effect]), 2, accent);
        } else if (cherry_page == PAGE_EDIT) {
            const char *guide = "SAVE stores / ARP recalls";
            cv_text(9, 176, &FONT_B, "Edit", accent);
            cv_text(230 - text_w(&FONT_S, guide), 176, &FONT_S, guide, secondary);
        } else {
            char title[] = "Chime 1 of 6";
            title[6] = (char)('1' + selected_chime);
            cv_text(9, 176, &FONT_S, "Global / Select", secondary);
            cv_text(230 - text_w(&FONT_B, title), 176, &FONT_B, title, accent);
            for (unsigned i = 0; i < CHIME_COUNT; ++i) {
                char pitch[12];
                cherry_pitch_readout(pitch, i);
                int x = 22 + (int)i * 39 - text_w(&FONT_S, pitch) / 2;
                cv_text(x, 217, &FONT_S, pitch, i == selected_chime ? accent : secondary);
                if (i == selected_chime)
                    cv_rect(x, 234, text_w(&FONT_S, pitch), 2, accent);
            }
        }
        int divider = cherry_page == PAGE_FX ? 132 : 123;
        unsigned fields = cherry_page == PAGE_FX ? 4u : cherry_page == PAGE_EDIT ? EDIT_FIELDS : 1u;
        for (unsigned i = 0; i < fields; ++i) {
            int left = i % 2 ? divider : 9, right = i % 2 ? 230 : divider - 9;
            int top = 197 + 20 * (int)(i / 2);
            if (cherry_page == PAGE_GLOBAL || (cherry_page == PAGE_EDIT && i == EDIT_WIND_MEMORY))
                right = 230;
            char value[12];
            const char *label;
            if (noise_page) {
                static const char *const labels[] = {"Mix", "Tone", "Attack", "Decay"};
                label = labels[i];
                if (i == NOISE_ATTACK)
                    cherry_duration(value, cherry_audio_noise_attack_ms(cherry_noise[i]));
                else if (i == NOISE_DECAY)
                    cherry_duration(value, cherry_audio_noise_decay_ms(cherry_noise[i]));
                else
                    cherry_number(value, cherry_noise[i], "%");
            } else if (cherry_page == PAGE_FX) {
                label = cherry_fx_labels[cherry_fx_effect][i];
                cherry_fx_readout(value, cherry_fx_knobs[cherry_fx_effect][i]);
            } else if (cherry_page == PAGE_EDIT) {
                label = edit_labels[i];
                cherry_number(value, *edit_values[i], "%");
            } else {
                label = "K1 Pitch";
                cherry_pitch_readout(value, selected_chime);
            }
            cv_text(left, top, &FONT_S, label, ink);
            cv_text(right - text_w(&FONT_B, value), top, &FONT_B, value, accent);
        }
    }
    if (hint_label[0]) {
        if (plat_ms() - hint_started < 1500u) {
            int top = cherry_page == PAGE_GARDEN ? 218 : 151;
            cv_rect(4, top, 232, 21, panel);
            cv_text(11, top + 2, &FONT_S, hint_label, ink);
            cv_text(229 - text_w(&FONT_B, hint_value), top + 2, &FONT_B, hint_value, accent);
        } else {
            hint_label[0] = 0;
        }
    }
    /* Each transfer matches the 57,600-byte physical LCD DMA used by the
     * board reference. The second transfer continues into the next poll. */
    lcd_blit(0, 0, 240, 120, cv_px);
    lcd_blit(0, 120, 240, 120, cv_px + 240u * 120u);
}
