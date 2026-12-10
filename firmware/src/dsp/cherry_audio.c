/* SPDX-License-Identifier: GPL-3.0-only */
#include "cherry_audio.h"
#include "cherry_fx.h"

#define BARRIER() __asm__ volatile ("" ::: "memory")
#define PICK_TABLE 256u
#define LINE_SIZE 676u  /* one cycle of C2 at 44.1 kHz, plus interpolation */
#define MANUAL_QUEUE 16u
#define PHRASE_SIZE 5u
#define SPAN_SIZE 45u
#if defined(__APPLE__) || defined(__linux__) || defined(OM_HOST)
#define CHERRY_POOL
#else
#define CHERRY_POOL __attribute__((section(".pool")))
#endif

typedef struct {
    float previous, older, a1, a2;
} Partial;

typedef struct {
    float line[LINE_SIZE];
    float old_read, old_interp, last, residual;
    float frac, damping, feedback, pick_step, pick_phase, pick_level, pick_warmth;
    Partial octave, twelfth;
    uint32_t remaining, partial_frames;
    unsigned length, head, pick_count;
    uint8_t note;
} String;

typedef struct {
    float position, speed, stiffness, loss;
} BodyMode;

typedef struct {
    uint8_t branch, strength, cascade;
    uint16_t gap_percent;
} PhraseCell;

#if CHERRY_LEGACY_RAIN
#define STRING_COUNT CHERRY_BRANCHES
static unsigned chime_mode;
#else
#define STRING_COUNT CHIME_COUNT
#define chime_mode 1u
#endif
static String strings[STRING_COUNT];
static float pick_warm[PICK_TABLE + 1], pick_bright[PICK_TABLE + 1];
static BodyMode body[2];
/* Two damped, cross-coupled reflections of different lengths. */
static float wood_left[2027], wood_right[2767] CHERRY_POOL, air_left, air_right;
static unsigned wood_l_head, wood_r_head;
static float master_level;
static float warm_low_l, warm_low_r, warm_blend;
typedef struct { float z1, z2; } WarmShelf;
static WarmShelf finish_l, finish_r;

static CherrySnapshot timeline, published;
static volatile uint32_t snapshot_version, param_slot, manual_read, manual_write;
typedef struct {
    CherryParams params;
    uint8_t degrees[CHIME_COUNT];
    uint32_t tuning;
} ChimeControls;
static ChimeControls control_slots[2];
static CherryParams current;
static uint8_t manual_events[MANUAL_QUEUE][2];
static uint32_t string_rng;
static volatile uint32_t wind_request, max_velocity;
static uint32_t tune_applied;
#if CHERRY_LEGACY_RAIN
static uint32_t rain_rng, next_launch;
#endif
typedef struct {
    uint32_t rng, remaining, attack_left;
    float tail, onset, low, body;
    float rise_slow, rise_fast, release_slow, release_fast, previous;
} StrikeNoise;
static StrikeNoise noise_branches[STRING_COUNT];
static volatile uint32_t noise_request, shape_request;
static uint32_t noise_applied, shape_applied;
static float noise_gain, noise_cut, noise_highpass;
static unsigned active_noise, rise_frames, release_frames;
static float rise_slow, rise_fast, release_slow, release_fast, overlap_guard;
static unsigned clock_tenth, until_tick;
static uint8_t branch_notes[CHERRY_BRANCHES];
#if CHERRY_LEGACY_RAIN
static unsigned phrase_step, phrase_count, last_branch;
static PhraseCell phrase[PHRASE_SIZE];
/* The foreground publishes all four range controls in one aligned store.
 * The audio callback derives its immutable lookup on settings changes. */
static volatile uint32_t range_request;
static uint32_t range_applied;
static uint8_t branch_register[CHERRY_BRANCHES];
static unsigned register_weight[2], allowed_branches, legacy_rain;
/* A primary drop keeps its display slot through both legs. Carry the phrase
 * choice with the airborne primary since the phrase can change before impact. */
static uint8_t linked[CHERRY_DROPS];

/* Front-view branch locations. A stable stereo position lets the eye follow
 * the orbit while the ear retains the location of each string. */
static const float pan_right[CHERRY_BRANCHES] = {
    0.256f, 0.711f, 0.311f, 0.729f, 0.315f, 0.419f, 0.718f, 0.415f
};

#endif
static float pan_for(unsigned tube)
{
#if CHERRY_LEGACY_RAIN
    if (!chime_mode) return pan_right[tube];
#endif
    return .5f + .32f * chime_unit_x[tube];
}

static uint32_t random_word(uint32_t *state)
{
    uint32_t x = *state;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    return *state = x;
}

#include "wind_chimes.inc"
#include "wind_memory.inc"
#if CHERRY_LEGACY_RAIN
static unsigned draw(unsigned limit) { return (random_word(&rain_rng) >> 8) % limit; }
#endif
static uint8_t percent(uint8_t v) { return v > 100 ? 100 : v; }

void cherry_audio_set_noise(uint8_t mix, uint8_t tone)
{
    noise_request = percent(mix) | ((unsigned)percent(tone) << 8);
}

static unsigned shape_position(unsigned value)
{
    return value < CHERRY_NOISE_SHAPE_MAX ? value : CHERRY_NOISE_SHAPE_MAX;
}

/* The original first 100 encoder intervals retain their exact lengths.
 * Continue from their upper slope: 2 ms a click on Attack, 9 ms on Decay. */
unsigned cherry_audio_noise_attack_ms(unsigned value)
{
    if (value <= 100u) return 1u + (99u*value*value + 5000u)/10000u;
    unsigned extra = shape_position(value) - 100u;
    return 100u + 2u*extra + (7u*extra*extra + 50u)/100u;
}

unsigned cherry_audio_noise_decay_ms(unsigned value)
{
    if (value <= 100u) return 12u + (438u*value*value + 5000u)/10000u;
    unsigned extra = shape_position(value) - 100u;
    return 450u + 9u*extra + (265u*extra*extra + 500u)/1000u;
}

void cherry_audio_set_noise_shape(uint8_t attack, uint8_t decay)
{
    shape_request = shape_position(attack) | (shape_position(decay)<<8);
}

static float contact_loss(float exponent)
{
    /* Fourth-order approximation to exp(-x), x <= 0.182. */
    return 1.0f - exponent*(1.0f-exponent*(.5f-exponent*(1.0f/6.0f-exponent/24.0f)));
}

static void shape_controls(void)
{
    uint32_t request = shape_request;
    if (request == shape_applied) return;
    unsigned attack_ms = cherry_audio_noise_attack_ms(request & 255u);
    unsigned decay_ms = cherry_audio_noise_decay_ms(request >> 8);
    /* The original exponentials peak at sample 187 (4.24 ms). Stretch the
     * rise and fall independently, meeting at their common maximum. */
    rise_frames = attack_ms == 4u ? 187u : (attack_ms*CHERRY_SAMPLE_RATE+500u)/1000u;
    float rate = 187.0f/(float)rise_frames;
    rise_slow = contact_loss(.001100605f*rate);
    rise_fast = contact_loss(.015113637f*rate);
    if (decay_ms == 144u) {
        release_slow = .99890f;
        release_fast = .9850f;
    } else {
        float release_rate = 144.0f/(float)decay_ms;
        release_slow = contact_loss(.001100605f*release_rate);
        release_fast = contact_loss(.015113637f*release_rate);
    }
    /* During very long tails, a new full-strength strike needs less energy
     * to lift an already-loud branch. Ease this in above the legacy range. */
    float extended = decay_ms > 450u ? (decay_ms-450u)*(1.0f/3550.0f) : 0.0f;
    overlap_guard = .60f*extended;
    /* The original 8633-sample release reaches below -80 dB before sleep. */
    release_frames = (8633u*decay_ms + 72u)/144u;
    shape_applied = request;
}

static void noise_controls(void)
{
    shape_controls();
    uint32_t requested = noise_request;
    if (requested == noise_applied) return;
    unsigned mix = requested & 255u;
    float tone = (requested >> 8)*.01f;
    noise_cut = .075f + .55f*tone*tone;       /* dark brushed contact to a light hiss */
    noise_highpass = .009f + .031f*tone;
    noise_gain = (mix*.01f)*(.90f - .40f*tone);
    if (!mix) {
        active_noise = 0;
        for (unsigned b = 0; b < STRING_COUNT; ++b)
            noise_branches[b].remaining = 0;
    }
    noise_applied = requested;
}

static void excite_noise(unsigned branch, uint8_t velocity, float excitation)
{
    if (!noise_gain) return;
    StrikeNoise *n = &noise_branches[branch];
    if (!n->remaining) {
        n->tail = n->onset = n->low = n->body = n->previous = 0.0f;
        n->attack_left = 0;
    }
    float force = velocity * (1.0f/127.0f);
    force *= .35f + .65f*force;
    force *= excitation;
    n->release_slow = release_slow;
    n->release_fast = release_fast;
    if (rise_frames == 187u && release_frames == 8633u) {
        /* Both portions of the original attack share the release poles;
         * simultaneous default strikes therefore superpose exactly. */
        n->tail += n->previous + force;
        n->onset += force;
        n->previous = 0.0f;
        n->attack_left = 0;
    } else {
        /* Each branch has one new contact and one decaying contribution
         * from earlier hits. Re-striking preserves the current amplitude. */
        if (n->attack_left != rise_frames || n->rise_slow != rise_slow) {
            n->previous += n->tail - n->onset;
            n->tail = n->onset = 0.0f;
        }
        if (overlap_guard > 0.0f) {
            float room = 1.0f - overlap_guard*(n->previous + n->tail);
            force *= room > 0.0f ? room : 0.0f;
        }
        n->tail += force;
        n->onset += force;
        n->rise_slow = rise_slow;
        n->rise_fast = rise_fast;
        n->attack_left = rise_frames;
    }
    n->remaining = rise_frames + release_frames;
    active_noise |= 1u << branch;
}

/* The release and the default attack take the same small per-sample path as
 * the original burst. A nondefault overlapping attack alone needs one extra
 * decaying amplitude. There is no envelope array or per-contact scan. */
static inline void noise_span(StrikeNoise *n, float *left, float *right, unsigned count,
                              float l, float r, float slow, float fast, unsigned overlap)
{
    uint32_t rng = n->rng;
    float low = n->low, body = n->body, tail = n->tail, onset = n->onset;
    float previous = n->previous, previous_loss = n->release_slow;
    for (unsigned i = 0; i < count; ++i) {
        float white = (float)(random_word(&rng) >> 8) * (1.0f/8388608.0f) - 1.0f;
        low += noise_cut*(white-low);
        body += noise_highpass*(low-body);
        float envelope = tail-onset;
        if (overlap) { envelope += previous; previous *= previous_loss; }
        float sample = (low-body)*envelope;
        left[i] += sample*l;
        right[i] += sample*r;
        tail *= slow; onset *= fast;
    }
    n->rng = rng; n->low = low; n->body = body;
    n->tail = tail; n->onset = onset; n->previous = previous;
}

static void mix_noise(float *left, float *right, unsigned count)
{
    for (unsigned b = 0; b < STRING_COUNT; ++b) {
        StrikeNoise *n = &noise_branches[b];
        unsigned frames = n->remaining < count ? n->remaining : count;
        if (!frames) continue;
        float r = noise_gain*pan_for(b), l = noise_gain-r;
        unsigned rise = n->attack_left < frames ? n->attack_left : frames;
        if (rise) {
            noise_span(n,left,right,rise,l,r,n->rise_slow,n->rise_fast,n->previous != 0.0f);
            n->attack_left -= rise;
            if (!n->attack_left) {
                n->tail += n->previous;
                n->previous = 0.0f;
            }
        }
        if (frames > rise)
            noise_span(n,left+rise,right+rise,frames-rise,l,r,n->release_slow,n->release_fast,0);
        n->remaining -= frames;
        if (!n->remaining) active_noise &= ~(1u << b);
    }
}

const uint8_t chime_default_degrees[CHIME_COUNT] = {5, 7, 9, 10, 12, 14};
const uint8_t chime_pearled_degrees[CHIME_COUNT] = {20, 22, 23, 25, 26, 27};
/* Degrees count upwards from the tonic in octave 2. Voicing indices pick a
 * bass tonic in octave 3 and leave room to edit below it. The pitch classes
 * also constrain every subsequent per-tube edit in the selected mode. */
static const uint8_t major_69_voicing[] = {5,8,10,12,14,16};
static const uint8_t minor_9_voicing[] = {5,8,9,12,13,16};
static const uint8_t sus2_voicing[] = {3,5,6,7,8,9};
static const uint8_t major_9_sharp_11_voicing[] = {6,10,11,14,15,19};
typedef struct {
    const char *name;
    const uint8_t *voicing;
    uint8_t count, tones[7];
} ChimeMode;
static const ChimeMode modes[CHIME_MODE_COUNT] = {
    [CHIME_MAJOR_PENTATONIC] = {"Major pentatonic", chime_default_degrees, 5, {0,2,4,7,9}},
    [CHIME_MINOR_PENTATONIC] = {"Minor pentatonic", chime_default_degrees, 5, {0,3,5,7,10}},
    [CHIME_MAJOR] = {"Major", chime_default_degrees, 7, {0,2,4,5,7,9,11}},
    [CHIME_NATURAL_MINOR] = {"Natural minor", chime_default_degrees, 7, {0,2,3,5,7,8,10}},
    [CHIME_MAJOR_69] = {"Major 6/9", major_69_voicing, 5, {0,2,4,7,9}},
    [CHIME_MINOR_9] = {"Minor 9", minor_9_voicing, 5, {0,2,3,7,10}},
    [CHIME_SUS2] = {"Sus2", sus2_voicing, 3, {0,2,7}},
    [CHIME_MAJOR_9_SHARP_11] = {"Major 9 #11", major_9_sharp_11_voicing, 6, {0,2,4,6,7,11}}
};

const char *cherry_chime_mode_name(unsigned mode)
{
    return modes[mode % CHIME_MODE_COUNT].name;
}

const uint8_t *cherry_chime_default_degrees(unsigned mode)
{
    return modes[mode % CHIME_MODE_COUNT].voicing;
}

static unsigned chime_root(unsigned key, unsigned mode)
{
    if (mode < CHIME_FIRST_CHORD || key < 12u) return 48u + key%12u;
    if (key < CHERRY_LOWEST_NOTE) return CHERRY_LOWEST_NOTE;
    return key > CHERRY_HIGHEST_NOTE ? CHERRY_HIGHEST_NOTE : key;
}

/* The stored degree indexes chord tones starting one octave below its root. */
static int degree_interval(const ChimeMode *mode, unsigned degree)
{
    return (int)(12u*(degree/mode->count) + mode->tones[degree%mode->count]) - 12;
}

unsigned cherry_chime_min_degree(uint8_t key, uint8_t scale)
{
    scale %= CHIME_MODE_COUNT;
    const ChimeMode *mode = &modes[scale];
    int root = (int)chime_root(key, scale);
    unsigned degree = 0;
    while (root + degree_interval(mode, degree) < (int)CHERRY_LOWEST_NOTE) ++degree;
    return degree;
}

unsigned cherry_chime_max_degree_at(uint8_t key, uint8_t scale, unsigned last_note)
{
    scale %= CHIME_MODE_COUNT;
    const ChimeMode *mode = &modes[scale];
    unsigned span = last_note + 12u - chime_root(key, scale);
    unsigned last = 0;
    while (last+1u < mode->count && mode->tones[last+1u] <= span%12u) ++last;
    return (span/12u)*mode->count + last;
}

unsigned cherry_chime_max_degree(uint8_t key, uint8_t scale)
{
    return cherry_chime_max_degree_at(key, scale, CHERRY_HIGHEST_NOTE);
}

uint8_t cherry_chime_note(uint8_t key, uint8_t scale, unsigned degree)
{
    scale %= CHIME_MODE_COUNT;
    unsigned low = cherry_chime_min_degree(key, scale), high = cherry_chime_max_degree(key, scale);
    if (degree < low) degree = low;
    if (degree > high) degree = high;
    return (uint8_t)((int)chime_root(key, scale) + degree_interval(&modes[scale], degree));
}

uint8_t cherry_chord_fit_root_at(unsigned mode, const uint8_t degrees[CHIME_COUNT], int requested, unsigned ceiling)
{
    if (mode < CHIME_FIRST_CHORD || mode >= CHIME_MODE_COUNT) return CHERRY_RANGE_AUTO;
    unsigned lowest = degrees[0], highest = lowest;
    for (unsigned i=1; i<CHIME_COUNT; ++i) {
        if (degrees[i] < lowest) lowest = degrees[i];
        if (degrees[i] > highest) highest = degrees[i];
    }
    int first = (int)CHERRY_LOWEST_NOTE - degree_interval(&modes[mode], lowest);
    int last = (int)ceiling - degree_interval(&modes[mode], highest);
    if (first < (int)CHERRY_LOWEST_NOTE) first = CHERRY_LOWEST_NOTE;
    if (last > (int)ceiling) last = ceiling;
    if (first > last) return CHERRY_RANGE_AUTO;
    if (requested < first) return (uint8_t)first;
    return (uint8_t)(requested > last ? last : requested);
}

uint8_t cherry_chord_fit_root(unsigned mode, const uint8_t degrees[CHIME_COUNT], int requested)
{
    return cherry_chord_fit_root_at(mode, degrees, requested, CHERRY_HIGHEST_NOTE);
}

void cherry_audio_set_max_velocity(unsigned velocity)
{
    if (velocity > 127u) velocity = 127u;
    max_velocity = velocity;
}

void cherry_audio_set_wind_memory(unsigned percent)
{
    wind_memory = percent < 100u ? percent : 100u;
}

void cherry_audio_set_wind(unsigned strength, unsigned spacing, unsigned variation)
{
    if (strength > 100u) strength = 100u;
    if (spacing > 100u) spacing = 100u;
    if (variation > 100u) variation = 100u;
#if CHERRY_LEGACY_RAIN
    if (!control_slots[param_slot].tuning) cherry_audio_set_chimes(chime_default_degrees);
#endif
    wind_request = strength | (spacing << 8) | (variation << 16);
}

#if CHERRY_LEGACY_RAIN
uint8_t cherry_audio_note(uint8_t key, uint8_t scale, uint8_t branch)
{
    /* Spread the available scale degrees across the two-octave canopy. */
    static const uint8_t offsets[4][8] = {
        {0, 7, 12, 14, 16, 19, 21, 24},
        {0, 7, 12, 15, 17, 19, 22, 24},
        {0, 4, 7, 11, 14, 17, 21, 24},
        {0, 3, 7, 10, 14, 17, 20, 24}
    };
    return (uint8_t)(48 + key % 12u + offsets[scale & 3u][branch & 7u]);
}

static unsigned range_bound(unsigned value)
{
    if (value == CHERRY_RANGE_AUTO) return value;
    if (value < CHERRY_LOWEST_NOTE) return CHERRY_LOWEST_NOTE;
    return value > CHERRY_LEGACY_HIGHEST_NOTE ? CHERRY_LEGACY_HIGHEST_NOTE : value;
}

void cherry_audio_range_notes(uint8_t out[CHERRY_BRANCHES], uint8_t key, uint8_t scale, unsigned low, unsigned high)
{
    low = range_bound(low);
    high = range_bound(high);
    unsigned key_pc = key % 12u, root = 48u + key_pc;
    unsigned first = low == CHERRY_RANGE_AUTO ? root : low;
    unsigned last = high == CHERRY_RANGE_AUTO ? root + 24u : high;
    if (first > last) {
        if (low == CHERRY_RANGE_AUTO) first = last;
        else last = first;
    }
    if (first == root && last == root + 24u) {
        for (unsigned i = 0; i < CHERRY_BRANCHES; ++i)
            out[i] = cherry_audio_note(key, scale, (uint8_t)i);
        return;
    }
    /* C-relative degree masks for major/minor pentatonic and major/minor. */
    static const uint16_t scales[] = {0x295, 0x4a9, 0xab5, 0x5ad};
    uint8_t available[CHERRY_LEGACY_HIGHEST_NOTE - CHERRY_LOWEST_NOTE + 1u];
    unsigned count = 0, mask = scales[scale & 3u];
    for (unsigned n = first; n <= last; ++n)
        if (mask & (1u << ((n - key_pc) % 12u))) available[count++] = (uint8_t)n;
    for (unsigned i = 0; i < CHERRY_BRANCHES; ++i) {
        /* Even ranks keep both extremes playable and fold narrow ranges
         * naturally onto multiple keys. */
        unsigned index = count ? (i*(count-1u) + 3u)/7u : 0;
        out[i] = count ? available[index] : CHERRY_RANGE_AUTO;
    }
}

uint8_t cherry_audio_range_note(uint8_t key, uint8_t scale, uint8_t branch, unsigned low, unsigned high)
{
    uint8_t notes[CHERRY_BRANCHES];
    cherry_audio_range_notes(notes, key, scale, low, high);
    return notes[branch & 7u];
}

void cherry_audio_set_range(unsigned low, unsigned high, unsigned low_weight, unsigned high_weight)
{
    low = range_bound(low);
    high = range_bound(high);
    if (low_weight > 100u) low_weight = 100u;
    if (high_weight > 100u) high_weight = 100u;
    range_request = low | (high << 8) | (low_weight << 16) | (high_weight << 24);
}

static void apply_range(uint32_t request, uint8_t key, uint8_t scale)
{
    unsigned low = request & 255u, high = request >> 8 & 255u;
    cherry_audio_range_notes(branch_notes, key, scale, low, high);
    register_weight[0] = request >> 16 & 255u;
    register_weight[1] = request >> 24;
    legacy_rain = low == CHERRY_RANGE_AUTO && high == CHERRY_RANGE_AUTO &&
                  register_weight[0] == 100u && register_weight[1] == 100u;
    allowed_branches = 0;
    if (branch_notes[0] != CHERRY_RANGE_AUTO) {
        unsigned last = branch_notes[CHERRY_BRANCHES - 1u];
        unsigned midpoint = (branch_notes[0] + last)/2u;
        unsigned single = branch_notes[0] == last;
        for (unsigned b = 0; b < STRING_COUNT; ++b) {
            unsigned group = branch_notes[b] > midpoint;
            /* A lone pitch belongs to the entire selected range. */
            if (single && !register_weight[0]) group = 1;
            branch_register[b] = (uint8_t)group;
            if (register_weight[group]) allowed_branches |= 1u << b;
        }
    }
    for (unsigned i = 0; i < CHERRY_DROPS; ++i) {
        if (!(allowed_branches & (1u << timeline.drops[i].branch))) timeline.drops[i].strength = 0;
    }
    range_applied = request;
}

#endif

static float period_for(uint8_t note)
{
    /* Cycle lengths measured at A4 = 440 Hz with equal temperament. */
    static const float octave[12] = {
        337.12302f, 318.20176f, 300.34455f, 283.48785f, 267.57628f, 252.55867f,
        238.38392f, 225.00285f, 212.37474f, 200.45455f, 189.20380f, 178.58439f
    };
    unsigned distance = note - CHERRY_LOWEST_NOTE;
    return (2.0f * octave[distance % 12u]) / (float)(1u << (distance / 12u));
}

static float sine_turn(float turns)
{
    float x = turns - (int)turns;
    if (x > 0.5f) x -= 1.0f;
    const float a = 4.0f * x * (2.0f - (x < 0.0f ? -4.0f * x : 4.0f * x));
    return a * (0.775f + 0.225f * (a < 0.0f ? -a : a));
}

static void make_pick(float *table, float pluck_pos, float bridge_pos)
{
    /* A padded mallet transfers the displacement over two string periods.
     * The raised-cosine weights one period apart add to one, so the string
     * keeps the shape of a pluck after contact ends. */
    const float fundamental = sine_turn(pluck_pos * 0.5f) * sine_turn(bridge_pos * 0.5f);
    for (unsigned i = 0; i <= PICK_TABLE; ++i) {
        float wave = 0.0f;
        float phase = (float)i / PICK_TABLE;
        for (unsigned h = 1; h <= 10; ++h) {
            float weight = sine_turn(h * pluck_pos * 0.5f) * sine_turn(h * bridge_pos * 0.5f);
            wave += weight * sine_turn(2.0f * phase * h) / (float)(h * h);
        }
        float contact = 0.5f - 0.5f * sine_turn(phase + 0.25f);
        table[i] = contact * wave / fundamental;
    }
}

static void set_loop_loss(String *s)
{
    float period = period_for(s->note);
    float decay = current.decay * 0.01f;
    float t60 = 0.65f + 6.8f * decay * decay;
    s->damping = 0.18f + current.warmth * 0.0048f;
    /* Short strings make more trips per second. Above the legacy canopy,
     * reduce the per-trip loss so high notes still have an audible body. */
    if (s->note > 83u) {
        float relative_period = period / period_for(83u);
        s->damping *= relative_period*relative_period*relative_period;
    }
    float delay = period - s->damping;
    s->length = (unsigned)delay;
    s->frac = delay - (float)s->length;
    if (s->note > 83u)
        s->frac = (1.0f - s->frac)/(1.0f + s->frac);
    s->feedback = 1.0f / (1.0f + (6.908f / CHERRY_SAMPLE_RATE) * period / t60);
    if (s->head >= s->length) s->head = 0;
}

static void excite_partial(Partial *m, float radians, float t60, float level)
{
    /* Two-pole impulse response. The Taylor terms cover the full note range
     * (the highest twelfth is below 0.9 radians per sample). Each strike
     * adds velocity to the resonator without resetting its displacement. */
    float square = radians * radians;
    float cosine = 1.0f - square * (0.5f - square * (1.0f / 24.0f - square / 720.0f));
    float sine = radians * (1.0f - square * (1.0f / 6.0f - square / 120.0f));
    float radius = 1.0f - (6.908f / CHERRY_SAMPLE_RATE) / t60;
    m->a1 = 2.0f * radius * cosine;
    m->a2 = radius * radius;
    m->older -= level * sine / radius;
}

#include "cherry_modes.inc"
#include "pearled_player.inc"

static void strike(unsigned branch, uint8_t strength, float excitation, float tone_coupling)
{
    uint8_t note = branch_notes[branch];
    if (note == CHERRY_RANGE_AUTO) return;
    excite_noise(branch, strength, excitation);
    excitation *= tone_coupling;
    unsigned voice = selected_voice;
    timeline.hit_ms[branch] = timeline.now_ms;
    timeline.hit_strength[branch] = strength;
    if (voice == CHERRY_PEARLED_ALUMINUM) {
        pearled_strike(note, strength, pan_for(branch), excitation);
        return;
    }
    if (voice) {
        modal_strike(voice, note, strength, pan_for(branch), excitation);
        return;
    }
    String *s = &strings[branch];
    if (!s->remaining || s->note != note) {
        /* Preserve the preceding sample across a retune. The residual fades
         * while the newly tuned waveguide starts from its resting position. */
        s->residual = s->remaining ? s->last : 0.0f;
        s->head = 0;
        s->old_interp = s->old_read = 0.0f;
        s->octave = s->twelfth = (Partial){0};
        /* Clear the new note's full physical period, including the tap that
         * can enter the loop when Warmth is moved on a ringing note. */
        unsigned span = (unsigned)period_for(note) + 1u;
        for (unsigned i = 0; i < span; ++i) s->line[i] = 0.0f;
    }
    s->note = note;
    set_loop_loss(s);
    s->pick_count = 2u * s->length;
    s->pick_phase = 0.0f;
    s->pick_step = PICK_TABLE / (float)s->pick_count;
    float velocity = strength * (1.0f / 127.0f);
    float variation = (float)(random_word(&string_rng) & 255u) / 255.0f;
    s->pick_warmth = 0.16f + current.warmth * 0.0074f + variation * 0.08f - velocity * 0.13f;
    s->pick_level = (0.30f + velocity * 0.70f) * velocity * 0.64f * excitation;
    float radians = 6.2831853f / period_for(note);
    float brightness = 1.0f - s->pick_warmth;
    float octave_t60 = 0.32f + current.decay * 0.0045f;
    excite_partial(&s->octave, 2.0f * radians, octave_t60,
                   s->pick_level * (0.10f + 0.13f * brightness));
    excite_partial(&s->twelfth, 3.003f * radians, 0.10f + current.decay * 0.0022f,
                   s->pick_level * (0.045f + 0.16f * brightness));
    s->partial_frames = (uint32_t)(1.55f * CHERRY_SAMPLE_RATE * octave_t60);
    s->remaining = CHERRY_SAMPLE_RATE * 13u;
}

#if CHERRY_LEGACY_RAIN
static unsigned choose_branch(unsigned step)
{
    static const uint8_t weights[PHRASE_SIZE][CHERRY_BRANCHES] = {
        {22, 12, 15,  6, 12,  8,  4,  3},
        { 3,  7, 13, 14, 18, 17,  9,  8},
        { 3,  5,  9, 15, 14, 20, 16, 12},
        { 3,  6, 10, 16, 20, 18, 13,  7},
        {13, 10, 15,  7, 14,  8,  6, 14}
    };
    /* First choose the register independently of the number of strings inside
     * it. Preserve the familiar contour and smooth motion within a register. */
    unsigned group = 0;
    if (!legacy_rain) {
        if (branch_notes[0] == branch_notes[CHERRY_BRANCHES-1u]) group = branch_register[0];
        else if (!register_weight[0]) group = 1u;
        else if (register_weight[1])
            group = draw(register_weight[0]+register_weight[1]) >= register_weight[0];
    }
    unsigned cumulative[CHERRY_BRANCHES], total = 0;
    for (unsigned i = 0; i < CHERRY_BRANCHES; ++i) {
        unsigned distance = i > last_branch ? i - last_branch : last_branch - i;
        unsigned bias = !distance ? 1u : distance < 4u ? 4u : 2u;
        if (legacy_rain || branch_register[i] == group) total += weights[step][i] * bias;
        cumulative[i] = total;
    }
    unsigned roll = draw(total);
    unsigned branch = 0;
    while (roll >= cumulative[branch]) ++branch;
    return branch;
}

static PhraseCell next_cell(void)
{
    static const uint16_t rhythm[PHRASE_SIZE] = {92, 69, 105, 77, 171};
    PhraseCell *cell = &phrase[phrase_step];
    if (phrase_count < PHRASE_SIZE || !(allowed_branches & (1u << cell->branch)) ||
        draw(100) >= current.memory) {
        cell->branch = !phrase_count && legacy_rain ? 0 : (uint8_t)choose_branch(phrase_step);
        cell->strength = (uint8_t)(64u + draw(31) + (phrase_step == 0 ? 10u : 0u));
        cell->gap_percent = (uint16_t)((rhythm[phrase_step] * (76u + draw(54))) / 100u);
        cell->cascade = cell->branch >= 4u && draw(100) < 42u;
    }
    if (phrase_count < PHRASE_SIZE) ++phrase_count;
    last_branch = cell->branch;
    phrase_step = (phrase_step + 1u) % PHRASE_SIZE;
    return *cell;
}

static void launch_drop(void)
{
    unsigned slot = 0;
    while (slot < CHERRY_DROPS && timeline.drops[slot].strength) ++slot;
    if (slot == CHERRY_DROPS) {
        next_launch = timeline.now_ms + 25u;
        return;
    }
    PhraseCell cell = next_cell();
    CherryDrop *drop = &timeline.drops[slot];
    /* Canopy height determines time in the air. One fixed path per branch
     * keeps remembered phrases rhythmically recognizable. */
    drop->start_ms = timeline.now_ms;
    drop->impact_ms = timeline.now_ms + 610u - 24u * cell.branch;
    drop->branch = cell.branch;
    drop->origin = 0;
    linked[slot] = cell.cascade;
    drop->strength = (uint8_t)(cell.strength + draw(7));
    uint32_t dry = 100u - current.rain;
    uint32_t spacing = 285u + (dry * dry * 31u) / 100u;
    next_launch = timeline.now_ms + (spacing * cell.gap_percent) / 100u;
}

static void land_drop(unsigned slot)
{
    CherryDrop *drop = &timeline.drops[slot];
    strike(drop->branch, drop->strength, 1.f, 1.f);
    if (!linked[slot]) {
        drop->strength = 0;
        return;
    }
    /* The four neighboring tips are 193, 164, 128 and 108 model units
     * apart vertically. Flight times follow sqrt(height) under the same
     * gravity as the sky drops. A linked drop cannot split a second time. */
    static const uint8_t lower[4] = {0, 2, 3, 4};
    static const uint16_t flight_ms[4] = {351, 324, 286, 263};
    unsigned path = drop->branch - 4u;
    linked[slot] = 0;
    if (!(allowed_branches & (1u << lower[path]))) {
        drop->strength = 0;
        return;
    }
    drop->origin = drop->branch + 1u;
    drop->branch = lower[path];
    drop->strength = (uint8_t)((drop->strength * 72u + 50u) / 100u);
    drop->start_ms = timeline.now_ms;
    drop->impact_ms = timeline.now_ms + flight_ms[path];
}

#endif

/* Keep whispers below the knee untouched, then progressively yield as a
 * harder impact approaches the ceiling. The curve and its slope meet the
 * uncompressed line at the knee, and its derivative stays positive. */
static float wind_excitation(unsigned incoming, unsigned velocity, unsigned ceiling)
{
    if (ceiling == 127u) return 1.f;
    float top = ceiling * (.02f + .98f * ceiling / 127.f);
    float knee = .6f * top;
    if (incoming <= knee) return 1.f;
    float above = incoming - knee;
    float bend = (127.f-top)/((top-knee)*(127.f-knee));
    float intensity = knee + above/(1.f+bend*above);
    return intensity / velocity;
}

/* A tap near either displacement node couples less energy into the bending
 * tone. This shallow approximation never weakens the contact rustle. */
static float brush_coupling(unsigned note, float lever)
{
    float height = CHIME_SUSPENSION_Y - lever*(CHIME_SUSPENSION_Y - CHIME_CLAPPER_Y);
    float fraction = (chime_head_y(note)-height) / (float)chime_tube_length(note);
    if (fraction > .5f) fraction = 1.f-fraction;
    float from_node = (fraction-.224f) / .224f;
    float weight = 1.f-from_node*from_node;
    return weight > 0.f ? 1.f-.24f*weight*weight : 1.f;
}

static void strike_brush(unsigned tube, unsigned partner, unsigned velocity, float excitation, float lever)
{
    strike(tube, (uint8_t)velocity, excitation, brush_coupling(branch_notes[tube], lever));
    strike(partner, (uint8_t)((3u*velocity+2u)/4u), excitation, brush_coupling(branch_notes[partner], lever));
}

static void advance_ms(void)
{
    ++timeline.now_ms;
    if (chime_mode) {
        if (!(timeline.now_ms % CHIME_STEP_MS)) {
            uint32_t controls = wind_request;
            unsigned tube = 0, partner = CHIME_COUNT;
            unsigned strength = current.running ? controls & 255u : 0u;
            unsigned velocity = memory_step(&timeline.motion, timeline.chime_notes, strength, (controls >> 8) & 255u,
                                          controls >> 16, &tube, &partner, timeline.now_ms);
            unsigned ceiling = max_velocity;
            if (velocity && ceiling) {
                unsigned limited = velocity > ceiling ? ceiling : velocity;
                float excitation = wind_excitation(velocity, limited, ceiling);
                if (partner < CHIME_COUNT)
                    strike_brush(tube, partner, limited, excitation, timeline.motion.pair_lever);
                else strike(tube, (uint8_t)limited, excitation, 1.f);
            }
        }
    }
#if CHERRY_LEGACY_RAIN
    else if (current.running && current.rain && allowed_branches) {
        for (unsigned i = 0; i < CHERRY_DROPS; ++i) {
            CherryDrop *drop = &timeline.drops[i];
            if (drop->strength && drop->impact_ms == timeline.now_ms) land_drop(i);
        }
        if ((int32_t)(timeline.now_ms - next_launch) >= 0) launch_drop();
    }
#endif
    clock_tenth = (clock_tenth + 1u) % 10u;
    until_tick = clock_tenth == 0 ? 45u : 44u;
}

static void body_tune(void)
{
    float root_period = period_for((uint8_t)chime_root(current.key, current.scale));
    body[0].stiffness = 6.2831853f / root_period;
    body[1].stiffness = 15.12f / root_period;
    body[0].loss = body[0].stiffness * 0.22f;
    body[1].loss = body[1].stiffness * 0.32f;
}

static void consume_controls(void)
{
    noise_controls();
    unsigned slot = param_slot;
    BARRIER();
    const ChimeControls *request = &control_slots[slot];
    CherryParams p = request->params;
    unsigned tuning = request->tuning;
#if CHERRY_LEGACY_RAIN
    if (tuning) chime_mode = 1u;
#endif
    if (chime_mode && (tune_applied != tuning || p.key != current.key || p.scale != current.scale)) {
        for (unsigned i = 0; i < CHIME_COUNT; ++i) {
            uint8_t note = cherry_chime_note(p.key, p.scale, request->degrees[i]);
            timeline.chime_notes[i] = branch_notes[i] = note;
        }
        wind_tune(timeline.chime_notes);
        tune_applied = tuning;
    }
#if CHERRY_LEGACY_RAIN
    unsigned previous_rain = current.rain;
    unsigned was_wet = current.running && previous_rain && allowed_branches;
    uint32_t range = range_request;
    if (!chime_mode && (range != range_applied || p.key != current.key || p.scale != current.scale))
        apply_range(range, p.key, p.scale);
    unsigned is_wet = p.running && p.rain && allowed_branches;
#endif
    unsigned retune = p.key != current.key;
    unsigned new_loss = p.warmth != current.warmth || p.decay != current.decay;
    if (p.decay != current.decay) {
        modal_decay_change(current.decay, p.decay);
        pearled_decay(p.decay);
    }
    current = p;
    if (retune) body_tune();
    if (new_loss)
        for (unsigned i = 0; i < STRING_COUNT; ++i)
            if (strings[i].remaining) set_loop_loss(&strings[i]);
#if CHERRY_LEGACY_RAIN
    if (!is_wet && was_wet)
        for (unsigned i = 0; i < CHERRY_DROPS; ++i) timeline.drops[i].strength = 0;
    if (is_wet && !was_wet) next_launch = timeline.now_ms + 1u;
    if (is_wet && was_wet && p.rain > previous_rain) {
        unsigned dry = 100u - p.rain;
        uint32_t max_wait = 285u + (dry * dry * 31u) / 100u;
        if ((int32_t)(next_launch - timeline.now_ms) > (int32_t)max_wait)
            next_launch = timeline.now_ms + max_wait;
    }
#endif
    unsigned end = manual_write;
    BARRIER();
    while (manual_read != end) {
        unsigned index = manual_read & (MANUAL_QUEUE - 1u);
        unsigned tube = manual_events[index][0];
        if (!chime_mode || tube < CHIME_COUNT) {
            /* A hand tap lights the tube and sounds immediately. Its separate
             * impulse must not become part of a locked wind gesture. */
            if (chime_mode && (!wind_memory || !current.running || !(wind_request & 255u))) {
                float ux = chime_unit_x[tube], uz = chime_unit_z[tube];
                float radial = wind.tube_vx[tube]*ux + wind.tube_vz[tube]*uz;
                float push = .007f * manual_events[index][1];
                if (radial < 1.6f) {
                    if (radial + push > 1.6f) push = 1.6f - radial;
                    wind.tube_vx[tube] += push*ux;
                    wind.tube_vz[tube] += push*uz;
                }
            }
            strike(tube, manual_events[index][1], 1.f, 1.f);
        }
        BARRIER();
        ++manual_read;
    }
}

static void publish(void)
{
    ++snapshot_version;
    BARRIER();
    published = timeline;
    BARRIER();
    ++snapshot_version;
}

void cherry_audio_snapshot(CherrySnapshot *out)
{
    unsigned version;
    do {
        version = snapshot_version;
        BARRIER();
        *out = published;
        BARRIER();
    } while ((version & 1u) || version != snapshot_version);
}

void cherry_audio_set_tuning(const CherryParams *params, const uint8_t degrees[CHIME_COUNT])
{
    /* One foreground writer fills the inactive slot; the audio interrupt
     * both reads and plays the same mode, root and complete six-note set. */
    unsigned previous = param_slot, next = previous ^ 1u;
    ChimeControls *out = &control_slots[next];
    const ChimeControls *old = &control_slots[previous];
    CherryParams p = *params;
    p.scale %= CHIME_MODE_COUNT;
    p.rain = percent(p.rain);
    p.warmth = percent(p.warmth);
    p.decay = percent(p.decay);
    p.memory = percent(p.memory);
    p.running = p.running != 0;
    if (!degrees && old->params.scale != p.scale && p.scale >= CHIME_FIRST_CHORD)
        degrees = cherry_chime_default_degrees(p.scale);
    out->tuning = old->tuning + (degrees != 0);
    for (unsigned i=0; i<CHIME_COUNT; ++i) {
        unsigned degree = degrees ? degrees[i] : old->degrees[i];
        if (p.scale < CHIME_FIRST_CHORD && degree > CHIME_DEGREE_MAX) degree = CHIME_DEGREE_MAX;
        out->degrees[i] = (uint8_t)degree;
    }
    if (p.scale >= CHIME_FIRST_CHORD) {
        unsigned root = chime_root(p.key, p.scale);
        p.key = cherry_chord_fit_root(p.scale, out->degrees, (int)root);
        if (p.key == CHERRY_RANGE_AUTO) return;
    } else p.key %= 12u;
    out->params = p;
    BARRIER();
    param_slot = next;
}

void cherry_audio_set_chimes(const uint8_t degrees[CHIME_COUNT])
{
    cherry_audio_set_tuning(&control_slots[param_slot].params, degrees);
}

void cherry_audio_set(const CherryParams *params)
{
    cherry_audio_set_tuning(params, 0);
}

void cherry_audio_pluck(uint8_t branch, uint8_t velocity)
{
    if (branch >= STRING_COUNT || !velocity) return;
    unsigned write = manual_write;
    if (write - manual_read >= MANUAL_QUEUE) return;
    unsigned index = write & (MANUAL_QUEUE - 1u);
    manual_events[index][0] = branch;
    manual_events[index][1] = velocity > 127u ? 127u : velocity;
    BARRIER();
    manual_write = write + 1u;
}

void cherry_audio_init(uint32_t seed)
{
    modal_init();
    pearled_init();
    cherry_fx_init();
    for (unsigned i = 0; i < STRING_COUNT; ++i) strings[i].remaining = 0;
    for (unsigned i = 0; i < sizeof wood_left / sizeof wood_left[0]; ++i) wood_left[i] = 0;
    for (unsigned i = 0; i < sizeof wood_right / sizeof wood_right[0]; ++i) wood_right[i] = 0;
    body[0] = body[1] = (BodyMode){0};
    air_left = air_right = master_level = 0.0f;
    warm_low_l = warm_low_r = warm_blend = 0.0f;
    finish_l = finish_r = (WarmShelf){0};
    wood_l_head = wood_r_head = clock_tenth = 0;
    wind_init(seed);
    wind_memory = 0;
    __builtin_memset(&wind_phrase, 0, sizeof wind_phrase);
    wind_phrase.choice = (seed ^ 0x563b79a5u) | 1u;
    tune_applied = ~0u;
    wind_request = 50u | (40u << 8) | (50u << 16);
    max_velocity = 127u;
#if CHERRY_LEGACY_RAIN
    chime_mode = 0;
    phrase_step = phrase_count = last_branch = 0;
    next_launch = 1;
    rain_rng = seed ? seed : 0x73ad10e9u;
#endif
    until_tick = 45;
    seed = seed ? seed : 0x73ad10e9u;
    string_rng = (seed ^ 0x541fb737u) | 1u;
    uint32_t noise_seed = (seed ^ 0xbade753du) | 1u;
    for (unsigned b = 0; b < STRING_COUNT; ++b) {
        noise_branches[b].rng = random_word(&noise_seed);
        noise_branches[b].remaining = 0;
    }
    active_noise = 0;
    noise_applied = shape_applied = ~0u;
    cherry_audio_set_noise_shape(CHERRY_NOISE_ATTACK_DEFAULT, CHERRY_NOISE_DECAY_DEFAULT);
    cherry_audio_set_noise(0, 40);
    noise_controls();
    make_pick(pick_warm, 0.32f, 0.37f);
    make_pick(pick_bright, 0.14f, 0.19f);
    timeline = (CherrySnapshot){0};
    current = (CherryParams)CHERRY_DEFAULT_PARAMS;
    const uint8_t *startup_degrees = CHERRY_LEGACY_RAIN ? chime_default_degrees : chime_pearled_degrees;
    for (unsigned i = 0; i < CHIME_COUNT; ++i)
        timeline.chime_notes[i] = cherry_chime_note(current.key, current.scale, startup_degrees[i]);
#if CHERRY_LEGACY_RAIN
    cherry_audio_set_range(CHERRY_RANGE_AUTO, CHERRY_RANGE_AUTO, 100u, 100u);
    apply_range(range_request, current.key, current.scale);
#endif
    control_slots[0].params = current;
    control_slots[0].tuning = !CHERRY_LEGACY_RAIN;
    for (unsigned i=0; i<CHIME_COUNT; ++i) control_slots[0].degrees[i] = startup_degrees[i];
    param_slot = manual_read = manual_write = snapshot_version = 0;
    body_tune();
    publish();
}

static float ring_partial(Partial *m)
{
    float sample = m->a1 * m->previous - m->a2 * m->older;
    m->older = m->previous;
    m->previous = sample;
    return sample;
}

static void mix_string(String *s, float pan, float *left, float *right, unsigned count)
{
    unsigned n = count < s->remaining ? count : s->remaining;
    unsigned head = s->head;
    float prev = s->old_read, prev_interp = s->old_interp;
    float residual = s->residual;
    for (unsigned i = 0; i < n; ++i) {
        float read = s->line[head];
        /* First-order all-pass interpolation for the new top octave avoids
         * the compound magnitude loss of two linear filters per trip. */
        float interp = s->note > 83u ? prev + s->frac*(read-prev_interp) :
                                       read + s->frac*(prev-read);
        float wave = (interp + s->damping * (prev_interp - interp)) * s->feedback;
        if (s->pick_count) {
            unsigned index = (unsigned)s->pick_phase;
            float fraction = s->pick_phase - (float)index;
            float warm = pick_warm[index] + fraction * (pick_warm[index + 1] - pick_warm[index]);
            float bright = pick_bright[index] + fraction * (pick_bright[index + 1] - pick_bright[index]);
            wave += s->pick_level * (bright + s->pick_warmth * (warm - bright));
            s->pick_phase += s->pick_step;
            --s->pick_count;
        }
        s->line[head] = wave;
        if (++head == s->length) head = 0;
        prev = read;
        prev_interp = interp;
        float sample = wave + residual;
        if (s->partial_frames) {
            sample += ring_partial(&s->octave) + ring_partial(&s->twelfth);
            if (!--s->partial_frames) s->octave = s->twelfth = (Partial){0};
        }
        residual *= 0.989f;
        left[i] += sample * (1.0f - pan);
        right[i] += sample * pan;
        s->last = sample;
    }
    s->head = head;
    s->old_read = prev;
    s->old_interp = prev_interp;
    s->residual = residual;
    s->remaining -= n;
}

static float body_sample(BodyMode *m, float source)
{
    /* Broad resonances of the common wooden body couple all eight branches. */
    m->speed += m->stiffness * (source - m->position) - m->loss * m->speed;
    m->position += m->stiffness * m->speed;
    return m->speed;
}

static int32_t encode_sample(float sample)
{
    /* Spring Poly writes signed 24-bit magnitude into each DMA word and its
     * USB tap takes bits 23..8. Round the positive and negative halves alike. */
    float magnitude = sample < 0 ? -sample : sample;
    if (magnitude > 0.78f) {
        float excess = magnitude - 0.78f;
        float limited = 0.78f + excess / (1.0f + 5.0f * excess);
        sample = sample < 0 ? -limited : limited;
    }
    return (int32_t)(sample * 8388607.0f);
}

/* Fixed 700 Hz high shelf, -8 dB asymptote, unity at DC. The two-pole
 * response lets bass notes retain their level. Varying the dry/wet mix
 * leaves the poles fixed during live moves. */
static float warm_shelf(WarmShelf *s, float input)
{
    float out = .411344672f*input + s->z1;
    s->z1 = -.749852907f*input + 1.888038505f*out + s->z2;
    s->z2 = .344452018f*input - .893982288f*out;
    return out;
}

static void prime_shelf(WarmShelf *s, float value)
{
    s->z1 = (1.0f-.411344672f)*value;
    s->z2 = (.344452018f-.893982288f)*value;
}

static void render_span(int32_t *output, unsigned count, float gain)
{
    float left[SPAN_SIZE] = {0}, right[SPAN_SIZE] = {0};
    ModalBus modal = {0};
    unsigned sampled = pearled_mix(modal.l, modal.r, count);
    modal_mix(&modal, count, sampled);
    for (unsigned b = 0; b < STRING_COUNT; ++b)
        if (strings[b].remaining) mix_string(&strings[b], pan_for(b), left, right, count);
    for (unsigned i = 0; i < count; ++i) {
        float mid = (left[i] + right[i]) * 0.5f;
        float bloom = 0.038f * body_sample(body, mid) +
                      0.029f * body_sample(body + 1, mid);
        /* A short diffuse crossfeed gives the pluck wood and distance while
         * preserving separation between branches. */
        air_left += 0.23f * (wood_left[wood_l_head] - air_left);
        air_right += 0.21f * (wood_right[wood_r_head] - air_right);
        wood_left[wood_l_head] = left[i] + bloom + 0.47f * air_right + 0.20f * air_left;
        wood_right[wood_r_head] = right[i] + bloom + 0.46f * air_left - 0.20f * air_right;
        if (++wood_l_head == sizeof wood_left / sizeof wood_left[0]) wood_l_head = 0;
        if (++wood_r_head == sizeof wood_right / sizeof wood_right[0]) wood_r_head = 0;
        left[i] += bloom + 0.115f * air_left + 0.062f * air_right + modal.l[i];
        right[i] += bloom + 0.115f * air_right + 0.062f * air_left + modal.r[i];
    }
    /* Two gentle shelves above the audition setting. The upper shelf has a
     * higher corner so the attack can go much darker while the bass remains
     * clear. Both have unity gain at DC and leave the string tuning intact. */
    if (current.warmth > 66u) {
        float target = (current.warmth - 66u) * .012f;
        for (unsigned i = 0; i < count; ++i) {
            warm_blend += .003f*(target - warm_blend);
            warm_low_l += .08f*(left[i] - warm_low_l);
            warm_low_r += .08f*(right[i] - warm_low_r);
            left[i] += warm_blend*(warm_low_l - left[i]);
            right[i] += warm_blend*(warm_low_r - right[i]);
            float upper_blend = warm_blend*(1.0f/.408f);
            left[i] += upper_blend*(warm_shelf(&finish_l, left[i]) - left[i]);
            right[i] += upper_blend*(warm_shelf(&finish_r, right[i]) - right[i]);
        }
    } else {
        warm_blend = 0.0f;
        warm_low_l = left[count-1u];
        warm_low_r = right[count-1u];
        prime_shelf(&finish_l, warm_low_l);
        prime_shelf(&finish_r, warm_low_r);
    }
    if (active_noise) mix_noise(left, right, count);
    cherry_fx_process(left, right, count);
    /* A single stereo sample per span lets the service meter distinguish a
     * quiet master knob from a silent synth, without changing the mix. */
    timeline.pre_master_sample[0] = (int16_t)(encode_sample(left[count - 1u]) >> 8);
    timeline.pre_master_sample[1] = (int16_t)(encode_sample(right[count - 1u]) >> 8);
    for (unsigned i = 0; i < count; ++i) {
        master_level += (gain - master_level) * 0.006f;
        output[i * 2u] = encode_sample(left[i] * master_level);
        output[i * 2u + 1u] = encode_sample(right[i] * master_level);
    }
}

void cherry_audio_render(int32_t *output, uint32_t frames, uint32_t master_q12)
{
    if (!frames) return;
    consume_controls();
    float gain = (master_q12 > 4096u ? 4096u : master_q12) * (0.93f / 4096.0f);
    while (frames) {
        unsigned n = frames < until_tick ? frames : until_tick;
        render_span(output, n, gain);
        output += n * 2;
        frames -= n;
        until_tick -= n;
        if (!until_tick) advance_ms();
    }
    publish();
}
