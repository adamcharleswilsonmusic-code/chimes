/* SPDX-License-Identifier: GPL-3.0-only */
/* Original stereo echo and diffuse room for Rain Tree. Both use a 22.05 kHz
 * wet path; the dry pluck remains full-rate. Parameters are published in one
 * aligned word. All oscillator-independent state belongs to the audio thread. */
#include "cherry_fx.h"
#include <stdint.h>

#if defined(__APPLE__) || defined(__linux__) || defined(OM_HOST)
#define FX_POOL
#else
#define FX_POOL __attribute__((section(".pool")))
#endif

enum { WET_RATE = 22050, ECHO_CAP = 17642, FADE = 768 };
static int16_t echoes[ECHO_CAP][2] FX_POOL;
static const unsigned lengths[] = {977, 1193, 1511, 1747};
static const unsigned offsets[] = {0, 977, 2170, 3681};
static float room_lines[5428] FX_POOL;
static float diff_left[163] FX_POOL, diff_right[227] FX_POOL;
static volatile uint32_t requested, requested_detail;
static struct {
    unsigned head, valid, current, previous, target, fade;
    float damp[2], feedback, cutoff, cutoff_goal;
} echo;
static struct {
    unsigned head[4], diffuse_l, diffuse_r, valid;
    float air[4], feedback[4], damping, width;
} room;
static struct {
    unsigned half, configured;
    uint32_t applied, applied_detail;
    float echo_mix, room_mix, echo_goal, room_goal;
    float in[2], previous_in[2], wet[2], previous_wet[2];
} mix;

static unsigned percent(unsigned n) { return n > 100u ? 100u : n; }

unsigned cherry_fx_delay_ms(unsigned x)
{
    x = percent(x);
    return 65u + (735u*x*x + 5000u)/10000u;
}

unsigned cherry_fx_decay_ms(unsigned x)
{
    x = percent(x);
    return 700u + (7300u*x*x + 5000u)/10000u;
}

unsigned cherry_fx_filter_hz(unsigned x)
{
    x = percent(x);
    return 250u + (8100u*x*x + 5000u)/10000u;
}

/* One-pole coefficient with -3 dB at the displayed frequency, measured at
 * the wet sample rate: a = 2s / (sqrt(1+s*s)+s), s = sin(pi*f/sample_rate).
 * Only calculated when a control changes. The range is 250..8350 Hz. */
static float echo_cutoff(unsigned setting)
{
    float angle = (3.14159265f / WET_RATE)*cherry_fx_filter_hz(setting);
    float x2 = angle*angle;
    float s = angle*(1.0f - x2*(1.0f/6.0f - x2*(1.0f/120.0f - x2/5040.0f)));
    float root = 1.0f + 0.5f*s*s;
    root = 0.5f*(root+(1.0f+s*s)/root);
    return (2.0f*s)/(root+s);
}

void cherry_fx_set(unsigned send, unsigned time, unsigned space, unsigned decay)
{
    requested = percent(send) | (percent(time) << 8) | (percent(space) << 16) | (percent(decay) << 24);
}

void cherry_fx_set_detail(unsigned feedback, unsigned filter, unsigned damping, unsigned width)
{
    requested_detail = percent(feedback) | (percent(filter) << 8) |
                       (percent(damping) << 16) | (percent(width) << 24);
}

static void update_controls(void)
{
    uint32_t p = requested, detail = requested_detail;
    if (mix.configured && p == mix.applied && detail == mix.applied_detail) return;
    mix.applied = p;
    mix.applied_detail = detail;
    unsigned fb = detail & 255u, damp = (detail >> 16) & 255u;
    echo.feedback = fb <= 41u ? .01f*fb : .41f + (fb-41u)*(.52f/59.0f);
    echo.cutoff_goal = echo_cutoff((detail >> 8) & 255u);
    if (!echo.valid) echo.cutoff = echo.cutoff_goal;
    room.damping = damp <= 42u ? .99f - damp*(.37f/42.0f)
                               : .62f - (damp-42u)*(.54f/58.0f);
    room.width = (detail >> 24) * (1.0f/75.0f);
    unsigned ms = cherry_fx_delay_ms((p >> 8) & 255u);
    echo.target = (ms * WET_RATE + 500u) / 1000u;
    if (!echo.valid) echo.previous = echo.current = echo.target;
    mix.echo_goal = (p & 255u) * 0.0072f;
    mix.room_goal = ((p >> 16) & 255u) * 0.0060f;
    float time = 0.001f * cherry_fx_decay_ms(p >> 24);
    for (unsigned d = 0; d < 4; ++d) {
        /* [2/2] Pade approximation of exp(-6.908 * line_time / T60). */
        float x = (6.9077553f / WET_RATE) * lengths[d] / time;
        float a = 1.0f + x*x*(1.0f/12.0f);
        room.feedback[d] = 0.5f * (a - 0.5f*x)/(a + 0.5f*x);
    }
    mix.configured = 1;
}

void cherry_fx_init(void)
{
    /* Validity counters make reinitialization constant-time, including after
     * bypass. Stale delay memory is overwritten before it can feed back. */
    echo.head = echo.valid = echo.fade = 0;
    echo.damp[0] = echo.damp[1] = 0;
    room.diffuse_l = room.diffuse_r = room.valid = 0;
    for (unsigned i = 0; i < 4; ++i) { room.head[i] = 0; room.air[i] = 0; }
    mix.configured = mix.half = 0;
    mix.echo_mix = mix.room_mix = 0;
    for (unsigned i = 0; i < 2; ++i)
        mix.in[i] = mix.previous_in[i] = mix.previous_wet[i] = mix.wet[i] = 0;
    cherry_fx_set(0,45,0,55);
    cherry_fx_set_detail(41,75,42,75);
    update_controls();
}

static float tap(unsigned delay, unsigned ch)
{
    if (delay > echo.valid) return 0;
    unsigned pos = echo.head >= delay ? echo.head - delay : echo.head + ECHO_CAP - delay;
    return echoes[pos][ch] * (1.0f / 32768.0f);
}

static int16_t store(float x)
{
    if (x >= 0.99996f) return 32767;
    if (x <= -1.0f) return -32768;
    return (int16_t)(x * 32768.0f + (x < 0 ? -0.5f : 0.5f));
}

static void echo_step(float l, float r, float *wl, float *wr)
{
    if (!echo.fade && echo.current != echo.target) {
        echo.previous = echo.current;
        echo.current = echo.target;
        echo.fade = FADE;
    }
    float a = tap(echo.current, 0), b = tap(echo.current, 1);
    if (echo.fade) {
        float old = echo.fade * (1.0f / FADE);
        a += (tap(echo.previous, 0) - a) * old;
        b += (tap(echo.previous, 1) - b) * old;
        --echo.fade;
    }
    echo.cutoff += .014f*(echo.cutoff_goal - echo.cutoff);
    echo.damp[0] += echo.cutoff * (a - echo.damp[0]);
    echo.damp[1] += echo.cutoff * (b - echo.damp[1]);
    echoes[echo.head][0] = store(l + echo.feedback*echo.damp[1]);
    echoes[echo.head][1] = store(r + echo.feedback*echo.damp[0]);
    if (++echo.head == ECHO_CAP) echo.head = 0;
    if (echo.valid < ECHO_CAP) ++echo.valid;
    *wl += echo.damp[0] * mix.echo_mix;
    *wr += echo.damp[1] * mix.echo_mix;
}

static float diffuse(float x, float *line, unsigned length, unsigned *head)
{
    float read = room.valid >= length ? line[*head] : 0;
    float y = read - 0.56f*x;
    line[*head] = x + 0.56f*y;
    if (++*head == length) *head = 0;
    return y;
}

static void room_step(float l, float r, float *wl, float *wr)
{
    float a = diffuse(l, diff_left, 163, &room.diffuse_l);
    float b = diffuse(r, diff_right, 227, &room.diffuse_r);
    float dry[4] = {a, b, -0.65f*b, 0.65f*a};
    for (unsigned i = 0; i < 4; ++i) {
        float v = room.valid >= lengths[i] ? room_lines[offsets[i]+room.head[i]] : 0;
        room.air[i] += room.damping * (v - room.air[i]);
    }
    float u = room.air[0]+room.air[1], v = room.air[0]-room.air[1];
    float w = room.air[2]+room.air[3], z = room.air[2]-room.air[3];
    float reflected[4] = {u+w, v+z, u-w, v-z};
    for (unsigned i = 0; i < 4; ++i) {
        room_lines[offsets[i]+room.head[i]] = dry[i] + room.feedback[i]*reflected[i];
        if (++room.head[i] == lengths[i]) room.head[i] = 0;
    }
    if (room.valid < lengths[3]) ++room.valid;
    float left = 0.46f*v + 0.41f*w, right = 0.46f*u - 0.41f*z;
    float mid = .5f*(left+right), side = (.5f*room.width)*(left-right);
    *wl += mix.room_mix*(mid+side);
    *wr += mix.room_mix*(mid-side);
}

static float approach(float x, float target)
{
    float difference = target - x;
    return difference < 0.00001f && difference > -0.00001f ? target : x + 0.004f*difference;
}

static void wet_step(float l, float r, float *out_l, float *out_r)
{
    float wl = 0, wr = 0;
    mix.echo_mix = approach(mix.echo_mix, mix.echo_goal);
    mix.room_mix = approach(mix.room_mix, mix.room_goal);
    if (mix.echo_mix) echo_step(l,r,&wl,&wr);
    else if (echo.valid) {
        echo.head = echo.fade = echo.valid = 0;
        echo.damp[0] = echo.damp[1] = 0;
        echo.current = echo.target;
    }
    if (mix.room_mix) room_step(l+0.38f*wl, r+0.38f*wr, &wl, &wr);
    else if (room.valid) {
        room.valid = room.diffuse_l = room.diffuse_r = 0;
        for (unsigned j = 0; j < 4; ++j) { room.head[j] = 0; room.air[j] = 0; }
    }
    *out_l = wl; *out_r = wr;
}

void cherry_fx_process(float *left, float *right, unsigned frames)
{
    update_controls();
    if (!mix.echo_goal && !mix.room_goal && !mix.echo_mix && !mix.room_mix) return;
    for (unsigned i = 0; i < frames; ++i) {
        float l = left[i], r = right[i];
        if (mix.half) {
            /* Three-tap lowpass before decimation and linear reconstruction. */
            wet_step((l + 2.0f*mix.in[0]+mix.previous_in[0])*0.25f,
                     (r + 2.0f*mix.in[1]+mix.previous_in[1])*0.25f,
                     &mix.wet[0], &mix.wet[1]);
            mix.previous_in[0] = l; mix.previous_in[1] = r;
            left[i] += (mix.previous_wet[0]+mix.wet[0])*0.5f;
            right[i] += (mix.previous_wet[1]+mix.wet[1])*0.5f;
        } else {
            mix.in[0] = l; mix.in[1] = r;
            left[i] += mix.wet[0]; right[i] += mix.wet[1];
            mix.previous_wet[0] = mix.wet[0]; mix.previous_wet[1] = mix.wet[1];
        }
        mix.half ^= 1u;
    }
}
