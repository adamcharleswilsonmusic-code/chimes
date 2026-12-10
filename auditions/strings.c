/* Original, sample-free audition voices. Render interleaved stereo at 44100 Hz. */
#include <math.h>
#include <stdint.h>
#include <string.h>

#define GS_RATE 44100.0
#define GS_TAU 6.2831853071795864769
#define GS_VOICES 8
#define GS_MODES 10

/* A damped complex rotation represents one freely vibrating mode. Folding
   its loss into the rotation keeps the audio loop independent of libm. */
typedef struct {
    float x, y, c, s;
} GsMode;

typedef struct {
    GsMode modes[GS_MODES];
    int count, left;
    float gain, pan_l, pan_r, attack, attack_loss;
    float noise, noise_loss, noise_lp, noise_prev, noise_cut;
    float buzz, buzz_loss, level, level_loss, previous;
    uint32_t seed;
} GsVoice;

static GsVoice gs_voices[GS_VOICES];
static uint32_t gs_seed;
static int gs_preset;
static float gs_steal_l, gs_steal_r;

static int gs_clamp(int x, int hi)
{
    return x < 0 ? 0 : (x > hi ? hi : x);
}

static uint32_t gs_random(uint32_t *seed)
{
    uint32_t x = *seed;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    return *seed = x;
}

static float gs_bipolar(uint32_t *seed)
{
    return (float)(gs_random(seed) >> 8) * (1.0f / 8388608.0f) - 1.0f;
}

static float gs_loss(double seconds)
{
    return (float)exp(-1.0 / (GS_RATE * seconds));
}

static void gs_mode(GsVoice *v, double hz, double amplitude, double seconds,
                    double phase)
{
    if (v->count == GS_MODES || hz >= GS_RATE * 0.46) return;
    double angle = GS_TAU * hz / GS_RATE;
    double damp = exp(-1.0 / (GS_RATE * seconds));
    GsMode *m = &v->modes[v->count++];
    m->c = (float)(cos(angle) * damp);
    m->s = (float)(sin(angle) * damp);
    m->x = (float)(amplitude * cos(phase));
    m->y = (float)(amplitude * sin(phase));
}

static void gs_nylon(GsVoice *v, double hz, double touch, double scale)
{
    /* A wide fingertip removes the upper modes. Pluck position sets their
       signs and the moving spectral notch. Two polarizations ring together. */
    double x = (0.207 + 0.012 * gs_bipolar(&v->seed)) * GS_TAU * 0.5;
    for (int h = 1; h <= 7; ++h) {
        double weight = sin(h * x) / (sin(x) * pow(h, 1.68 - 0.21 * touch));
        double tau = 0.57 * scale / (1.0 + 0.36 * (h - 1));
        gs_mode(v, hz * h * (1.0 + 0.000035 * (h*h-1)), weight, tau, 0.05*h);
    }
    gs_mode(v, hz * 1.0013, 0.19, 0.76 * scale, 0.27);
    gs_mode(v, 202.0, 0.090, 0.035, 0.32);
    gs_mode(v, 331.0, 0.052, 0.025, 0.66);
    v->attack_loss = gs_loss(0.0028);
    v->noise = (float)(0.09 + 0.11*touch);
    v->noise_loss = gs_loss(0.010);
    v->noise_cut = 0.14f;
    v->level_loss = gs_loss(0.68 * scale);
    v->left = (int)(GS_RATE * 6.5 * scale);
}

static void gs_koto(GsVoice *v, double hz, double touch, double scale)
{
    static const int partial[] = {1, 2, 3, 4, 5, 7, 9};
    /* A narrow pick close to the bridge produces a bright, taut onset.
       The upper strings decay quickly, leaving an almost bare fundamental. */
    double x = (0.081 + 0.006 * gs_bipolar(&v->seed)) * GS_TAU * 0.5;
    for (int i = 0; i < 7; ++i) {
        int h = partial[i];
        double weight = sin(h*x) / (sin(x) * pow(h, 1.48 - 0.13*touch));
        gs_mode(v, hz*h*(1.0+0.00011*(h*h-1)), weight,
                0.36*scale/(1.0+0.43*(h-1)), -0.18*h);
    }
    gs_mode(v, hz * 2.009, 0.12, 0.21*scale, 1.1);
    gs_mode(v, 740.0, 0.10, 0.028, 0.8);
    gs_mode(v, 1587.0, 0.055, 0.015, -0.5);
    v->attack_loss = gs_loss(0.00082);
    v->noise = (float)(0.18 + 0.22*touch);
    v->noise_loss = gs_loss(0.009);
    v->noise_cut = 0.38f;
    v->buzz = (float)(0.055 + 0.084*touch);
    v->buzz_loss = gs_loss(0.058);
    v->level_loss = gs_loss(0.36*scale);
    v->left = (int)(GS_RATE * 3.4 * scale);
}

static void gs_cedar(GsVoice *v, double hz, double touch, double scale)
{
    /* The undercut bar's first bending overtone is near two octaves.
       The other flexural and torsional modes make the short mallet knock. */
    gs_mode(v, hz, 1.0, 0.31*scale, 0.0);
    gs_mode(v, hz*3.96, 0.24+0.22*touch, 0.085*scale, 0.25);
    gs_mode(v, hz*9.73, 0.05+0.10*touch, 0.025*scale, -0.1);
    gs_mode(v, hz*16.42, 0.026+0.038*touch, 0.010*scale, 0.55);
    gs_mode(v, hz*2.68, 0.066, 0.031*scale, 1.1);
    gs_mode(v, hz*0.998, 0.12, 0.24*scale, -0.3);
    gs_mode(v, 685.0, 0.10, 0.012, 0.6);
    gs_mode(v, 1178.0, 0.055, 0.008, -0.3);
    v->attack_loss = gs_loss(0.00165);
    v->noise = (float)(0.16+0.14*touch);
    v->noise_loss = gs_loss(0.0045);
    v->noise_cut = 0.23f;
    v->level_loss = gs_loss(0.30*scale);
    v->left = (int)(GS_RATE * 2.9 * scale);
}

void gs_init(int preset)
{
    memset(gs_voices, 0, sizeof gs_voices);
    gs_preset = gs_clamp(preset, 2);
    gs_seed = UINT32_C(0x751a4e93);
    gs_steal_l = gs_steal_r = 0.0f;
}

void gs_pluck(int midi_note, int velocity, int pan)
{
    if (velocity <= 0) return;
    int slot = 0;
    for (int i = 0; i < GS_VOICES; ++i) {
        if (!gs_voices[i].left) { slot = i; break; }
        if (gs_voices[i].level < gs_voices[slot].level) slot = i;
    }
    GsVoice *v = &gs_voices[slot];
    gs_steal_l += v->previous * v->pan_l;
    gs_steal_r += v->previous * v->pan_r;
    memset(v, 0, sizeof *v);
    v->seed = gs_random(&gs_seed);
    double touch = gs_clamp(velocity,127) / 127.0;
    double hz = 440.0 * exp2((gs_clamp(midi_note,127)-69) / 12.0);
    double scale = fmin(1.45, fmax(0.64, pow(261.6256/hz, 0.24)));
    double angle = (0.19 + 0.62 * gs_clamp(pan,127)/127.0) * GS_TAU * 0.25;
    v->pan_l = (float)cos(angle);
    v->pan_r = (float)sin(angle);
    v->gain = (float)((gs_preset == 1 ? 0.21 : 0.29) * touch * (0.62+0.38*touch));
    v->level = v->gain;
    v->attack = 1.0f;
    if (gs_preset == 0) gs_nylon(v,hz,touch,scale);
    else if (gs_preset == 1) gs_koto(v,hz,touch,scale);
    else gs_cedar(v,hz,touch,scale);
}

static float gs_limit(float s)
{
    if (s > 0.75f) { float d = s-0.75f; return 0.75f+d/(1.0f+4.0f*d); }
    if (s < -0.75f) { float d = -s-0.75f; return -0.75f-d/(1.0f+4.0f*d); }
    return s;
}

void gs_render(float *stereo, int frames)
{
    for (int i = 0; i < frames; ++i) {
        float l = gs_steal_l, r = gs_steal_r;
        gs_steal_l *= 0.986f;
        gs_steal_r *= 0.986f;
        if (gs_steal_l < 1e-8f && gs_steal_l > -1e-8f) gs_steal_l = 0.0f;
        if (gs_steal_r < 1e-8f && gs_steal_r > -1e-8f) gs_steal_r = 0.0f;
        for (int j = 0; j < GS_VOICES; ++j) {
            GsVoice *v = &gs_voices[j];
            if (!v->left) continue;
            float sum = 0.0f;
            for (int k = 0; k < v->count; ++k) {
                GsMode *m = &v->modes[k];
                float x = m->x*m->c - m->y*m->s;
                m->y = m->y*m->c + m->x*m->s;
                m->x = x;
                sum += m->y;
            }
            /* Contact with the bridge is asymmetric and follows string motion. */
            if (v->buzz > 0.0001f) {
                float contact = v->modes[0].y + 0.28f;
                if (contact > 0.0f) sum += (contact*contact - 0.4f)*v->buzz;
                v->buzz *= v->buzz_loss;
            }
            if (v->noise > 0.0001f) {
                v->noise_lp += v->noise_cut*(gs_bipolar(&v->seed)-v->noise_lp);
                v->noise_prev += 0.033f*(v->noise_lp-v->noise_prev);
                sum += (v->noise_lp-v->noise_prev)*v->noise;
                v->noise *= v->noise_loss;
            }
            v->attack *= v->attack_loss;
            v->previous = sum*(1.0f-v->attack)*v->gain;
            l += v->previous*v->pan_l;
            r += v->previous*v->pan_r;
            v->level *= v->level_loss;
            if (--v->left == 0) v->previous = 0.0f;
        }
        stereo[2*i] = gs_limit(l);
        stereo[2*i+1] = gs_limit(r);
    }
}
