/* SPDX-License-Identifier: GPL-3.0-only */
/* Rain Tree audition engines. Stereo float at 44.1 kHz. */
#include <math.h>
#include <stdint.h>
#include <string.h>

enum { RATE = 44100, VOICES = 8, MODES = 9, BLOCK = 48 };
enum { STRIKE, RELEASE, HALO };

typedef struct {
    float ratio, fixed_hz, level, t60, pan_offset;
    int onset;
} ModeSpec;

/* A glass rim radiates a close pair at the pitch and a much brighter, faster
 * pair above it. Slightly different stereo positions reveal their beating. */
static const ModeSpec glass[] = {
    {1.0000f, 0, .75f, 3.90f,   0, STRIKE},
    {1.0021f, 0, .16f, 3.15f, -12, STRIKE},
    {2.7050f, 0, .27f, 1.19f,   4, STRIKE},
    {4.1860f, 0, .18f,  .54f, -15, STRIKE},
    {4.2070f, 0, .11f,  .72f,  16, STRIKE},
    {6.7640f, 0, .13f,  .22f,   6, STRIKE},
    {8.8520f, 0, .07f,  .12f,  -6, STRIKE}
};

/* The fingertip knocks the soundboard first. Its two short resonances stay
 * put as the key changes. The bent tongue then slips past the nail. */
static const ModeSpec thumb[] = {
    {0,      294, .26f, .073f,  -5, STRIKE},
    {0,      803, .15f, .037f,   4, STRIKE},
    {1.000f,   0, .91f, 2.44f,   0, RELEASE},
    {2.000f,   0, .14f,  .84f,  -2, RELEASE},
    {2.988f,   0, .13f,  .68f,  -8, RELEASE},
    {3.018f,   0, .09f,  .57f,   8, RELEASE},
    {5.870f,   0, .27f,  .23f,   0, RELEASE},
    {9.310f,   0, .07f,  .10f,   3, RELEASE}
};

/* Different decay times turn the bright pluck into a rounder string tone.
 * Slower, slightly mistuned sympathetic strings open around that center. */
static const ModeSpec silk[] = {
    {1.0000f, 0, .76f, 2.15f,   0, STRIKE},
    {2.0000f, 0, .35f, 1.03f,   0, STRIKE},
    {3.0020f, 0, .19f,  .64f,   0, STRIKE},
    {4.0040f, 0, .08f,  .34f,   0, STRIKE},
    {5.0080f, 0, .08f,  .21f,   0, STRIKE},
    { .9984f, 0, .34f, 5.70f, -24, HALO},
    {2.0031f, 0, .26f, 4.30f,  28, HALO},
    {1.4980f, 0, .10f, 3.82f,  19, HALO},
    {2.9952f, 0, .12f, 3.94f, -31, HALO}
};

#define COUNT(a) ((int)(sizeof(a) / sizeof((a)[0])))
typedef struct {
    float x, y, step, damping, left, right;
    int remaining, onset;
} Mode;

typedef struct {
    Mode mode[MODES];
    int count, age, duration, release_delay;
    float attack, attack_step, bloom, bloom_step;
    float tail_l, tail_r, last_l, last_r;
} Voice;

static Voice voices[VOICES];
static int program;
static uint32_t strike_rng;

/* Four diffusing paths share an orthogonal feedback matrix. */
static const int path_length[] = {809, 1163, 1601, 2203};
static const int path_start[] = {0, 809, 1972, 3573};
static float reflections[5776], air[4];
static int head[4], room_left;
static const float room_wet[] = {.12f, .055f, .23f};
static const float room_feedback[] = {.60f, .39f, .77f};
static const float room_cutoff[] = {.32f, .24f, .29f};

static float clip(float x, float lo, float hi)
{
    return x < lo ? lo : x > hi ? hi : x;
}

void gr_init(int preset)
{
    program = preset >= 0 && preset <= 2 ? preset : 0;
    memset(voices, 0, sizeof voices);
    memset(reflections, 0, sizeof reflections);
    memset(air, 0, sizeof air);
    memset(head, 0, sizeof head);
    room_left = 0;
    strike_rng = 0xe21058cbu;
}

/* The coupled resonator keeps low notes accurately tuned in single precision.
 * Its poles are r*exp(±iw) where damping = r² and step² = 1+r²-2r*cos(w). */
static void start_mode(Mode *m, float hz, float level, float seconds,
                       float pan, int onset)
{
    double angle = 6.283185307179586 * hz / RATE;
    double radius = exp(-6.907755278982137 / (RATE * seconds));
    double half_sine = sin(.5 * angle);
    double step = sqrt((1.0-radius)*(1.0-radius) + 4.0*radius*half_sine*half_sine);
    m->x = 0;
    m->y = (float)(level * sin(angle) / (radius * step));
    m->step = (float)step;
    m->damping = (float)(radius*radius);
    float pan_angle = clip(pan, 0, 127) * (1.57079632679f / 127);
    m->left = cosf(pan_angle);
    m->right = sinf(pan_angle);
    m->remaining = (int)(1.48f * RATE * seconds);
    m->onset = onset;
}

void gr_pluck(int midi_note, int velocity, int pan)
{
    if (velocity <= 0 || midi_note < 0 || midi_note > 127) return;
    Voice *v = voices;
    for (int i = 0; i < VOICES; ++i) {
        if (voices[i].age >= voices[i].duration) { v = &voices[i]; break; }
        if (voices[i].age > v->age) v = &voices[i];
    }
    float old_l = v->last_l, old_r = v->last_r;
    *v = (Voice){0};
    v->tail_l = old_l;
    v->tail_r = old_r;
    strike_rng = strike_rng * 1664525u + 1013904223u;
    float touch = (float)(strike_rng >> 16) / 65535.0f;
    float strength = clip((float)velocity, 0, 127) / 127;
    float level = .50f * strength * (.53f + .47f * strength);
    float pitch = 440.0f * exp2f((midi_note - 69) / 12.0f);
    float length = clip(1.0f + (62-midi_note)*.007f, .66f, 1.28f);
    const ModeSpec *specs = program == 0 ? glass : program == 1 ? thumb : silk;
    int count = program == 0 ? COUNT(glass) : program == 1 ? COUNT(thumb) : COUNT(silk);
    const float attack_ms[] = {1.75f, .43f, 1.05f};
    v->attack_step = -expm1f(-1000.0f / (RATE * attack_ms[program]));
    v->bloom_step = -expm1f(-1.0f / (RATE * (.145f + .036f*touch)));
    v->release_delay = (int)(RATE * (.0074f + .0023f*touch + .0014f*(1-strength)));
    pan = (int)clip((float)pan, 0, 127);
    for (int i = 0; i < count; ++i) {
        const ModeSpec *s = specs + i;
        float hz = pitch * s->ratio + s->fixed_hz;
        if (hz >= 19800.0f) continue;
        float cutoff = clip((19800.0f-hz) / 4200.0f, 0, 1);
        float treble = clip((s->ratio-1.0f)*.32f, 0, 1);
        float hardness = 1.0f - treble * (.70f - .57f*strength - .12f*touch);
        Mode *m = v->mode + v->count++;
        float seconds = s->t60 * (s->fixed_hz ? 1.0f : length);
        start_mode(m, hz, level*s->level*cutoff*hardness, seconds,
                   pan+s->pan_offset, s->onset);
        int end = m->remaining + (s->onset == RELEASE ? v->release_delay : 0);
        if (end > v->duration) v->duration = end;
    }
    room_left = v->duration + RATE * 3;
    for (int i = 0; i < VOICES; ++i) {
        int other_end = voices[i].duration - voices[i].age + RATE * 3;
        if (other_end > room_left) room_left = other_end;
    }
}

static void render_voice(Voice *v, float *out, int n)
{
    float attack[BLOCK], bloom[BLOCK], l[BLOCK] = {0}, r[BLOCK] = {0};
    int remaining = v->duration - v->age;
    if (n > remaining) n = remaining;
    for (int i = 0; i < n; ++i) {
        v->attack += v->attack_step * (1.0f - v->attack);
        v->bloom += v->bloom_step * (1.0f - v->bloom);
        attack[i] = v->attack;
        bloom[i] = v->bloom;
    }
    for (int j = 0; j < v->count; ++j) {
        Mode *m = &v->mode[j];
        int start = m->onset == RELEASE ? v->release_delay - v->age : 0;
        if (start < 0) start = 0;
        if (!m->remaining || start >= n) continue;
        int end = n < start + m->remaining ? n : start + m->remaining;
        float x = m->x, y = m->y;
        const float *envelope = m->onset == HALO ? bloom : attack;
        for (int i = start; i < end; ++i) {
            y = m->damping*y - m->step*x;
            x += m->step*y;
            float sample = x * envelope[i];
            l[i] += sample * m->left;
            r[i] += sample * m->right;
        }
        m->remaining -= end-start;
        m->x = x;
        m->y = y;
    }
    for (int i = 0; i < n; ++i) {
        v->last_l = l[i] + v->tail_l;
        v->last_r = r[i] + v->tail_r;
        out[2*i] += v->last_l;
        out[2*i+1] += v->last_r;
        if (v->age+i == 1599) v->tail_l = v->tail_r = 0;
        v->tail_l *= .984f;
        v->tail_r *= .984f;
    }
    v->age += n;
    if (v->age >= v->duration) v->last_l = v->last_r = 0;
}

static void render_room(float *out, int n)
{
    float wet = room_wet[program], feedback = .5f * room_feedback[program];
    for (int i = 0; i < n; ++i) {
        if (!room_left) break;
        for (int j = 0; j < 4; ++j)
            air[j] += room_cutoff[program] * (reflections[path_start[j]+head[j]]-air[j]);
        float a = air[0]+air[1], b = air[0]-air[1];
        float c = air[2]+air[3], d = air[2]-air[3];
        float dry_l = out[2*i], dry_r = out[2*i+1];
        reflections[path_start[0]+head[0]] = dry_l + feedback*(a+c);
        reflections[path_start[1]+head[1]] = dry_r + feedback*(b+d);
        reflections[path_start[2]+head[2]] = .53f*dry_r + feedback*(a-c);
        reflections[path_start[3]+head[3]] = -.53f*dry_l + feedback*(b-d);
        out[2*i] += wet*(air[1]+.62f*air[2]-.31f*air[3]);
        out[2*i+1] += wet*(air[0]-.57f*air[3]+.28f*air[2]);
        for (int j = 0; j < 4; ++j)
            if (++head[j] == path_length[j]) head[j] = 0;
        if (!--room_left) {
            memset(reflections, 0, sizeof reflections);
            memset(air, 0, sizeof air);
        }
    }
}

static float protect_peak(float sample)
{
    float magnitude = sample < 0 ? -sample : sample;
    if (magnitude <= .84f) return sample;
    float excess = magnitude - .84f;
    float limited = .84f + excess / (1.0f + 6.25f*excess);
    return sample < 0 ? -limited : limited;
}

void gr_render(float *stereo, int frames)
{
    while (frames > 0) {
        int n = frames < BLOCK ? frames : BLOCK;
        memset(stereo, 0, 2u*(unsigned)n*sizeof *stereo);
        for (int i = 0; i < VOICES; ++i)
            if (voices[i].age < voices[i].duration) render_voice(&voices[i], stereo, n);
        render_room(stereo, n);
        for (int i = 0; i < 2*n; ++i) stereo[i] = protect_peak(stereo[i]);
        stereo += 2*n;
        frames -= n;
    }
}
