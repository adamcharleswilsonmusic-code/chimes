/* SPDX-License-Identifier: GPL-3.0-only */
#ifndef FM1_WIND_CHIMES_H
#define FM1_WIND_CHIMES_H

#include <stdint.h>

#define CHIME_COUNT 6u
#define CHIME_DEGREE_MAX 42u
#define CHIME_TUBE_RADIUS .14f
#define CHIME_CLAPPER_RADIUS .31f
#define CHIME_STEP_MS 8u

#define CHIME_RING_RADIUS 263
#define CHIME_TOP_ANCHOR_Y 925
#define CHIME_SWIVEL_Y 754
#define CHIME_CLAPPER_EYE_Y CHIME_SWIVEL_Y
#define CHIME_SUSPENSION_Y 597
#define CHIME_CLAPPER_Y 245

/* A graduated chime set, measured in quarter-pixels. The pitch orders
 * the tubes by length; the display uses a narrower length range than a
 * single untuned tube blank would give. In particular the sixth- and seventh-octave
 * tubes still have long visible shafts and a useful striking surface.
 * The renderer and contact solver share these dimensions. */
static inline int chime_tube_length(unsigned note)
{
    static const uint16_t lengths[73] = {
        510, 508, 507, 505, 503, 502, 500, 498, 497, 495, 493, 492,
        490, 488, 486, 484, 482, 480, 478, 476, 474, 472, 470, 468,
        466, 462, 458, 455, 451, 447, 443, 439, 435, 432, 428, 424,
        420, 416, 412, 408, 404, 400, 396, 392, 388, 384, 380, 376,
        372, 367, 363, 358, 354, 349, 345, 340, 335, 331, 326, 322,
        317, 313, 309, 304, 300, 296, 292, 287, 283, 279, 275, 270,
        266
    };
    if (note == 255u) note = 60u;
    if (note < 36u) note = 36u;
    if (note > 108u) note = 108u;
    return lengths[note-36u];
}

static inline int chime_head_y(unsigned note)
{
    /* Hang each size so the clapper meets the shaft slightly below center. */
    return CHIME_CLAPPER_Y + (58*chime_tube_length(note)+50)/100;
}

static inline int chime_foot_y(unsigned note)
{
    return chime_head_y(note)-chime_tube_length(note);
}

static inline int chime_node_y(unsigned note)
{
    /* Upper displacement node of the fundamental free-free bending mode. */
    return chime_head_y(note)-(224*chime_tube_length(note)+500)/1000;
}

static inline float chime_lever_at_y(int y)
{
    return (CHIME_SUSPENSION_Y-y) * (1.f / (CHIME_SUSPENSION_Y-CHIME_CLAPPER_Y));
}

/* A rigid shaft swinging about its tie rises as it leans. The snapshot
 * stores horizontal displacement at the clapper plane in ring radii.
 * The limited swing keeps norm below 1.34. Two Newton steps recover the
 * cosine of the tilt without a target math-library call. */
static inline float chime_swing_cosine(float x,float z)
{
    const float slope_scale=(float)CHIME_RING_RADIUS/(CHIME_SUSPENSION_Y-CHIME_CLAPPER_Y);
    float norm=1.f+(x*x+z*z)*(slope_scale*slope_scale);
    float c=1.f-.5f*(norm-1.f);
    c*=1.5f-.5f*norm*c*c;
    return c*(1.5f-.5f*norm*c*c);
}

/* Coordinates are at clapper height in units of the suspension ring radius. */
static const float chime_unit_x[CHIME_COUNT] = {1.f, .5f, -.5f, -1.f, -.5f, .5f};
static const float chime_unit_z[CHIME_COUNT] = {0.f, .8660254f, .8660254f, 0.f, -.8660254f, -.8660254f};
/* Resting tube centers and the supporting wooden ring share this radius.
 * World distances and collision diameters retain their original unit. */
#define CHIME_TIE_RADIUS .80f
#define CHIME_RING_TILT_LIMIT .19f /* radians, radial limit */
static inline float chime_rest_x(unsigned i) { return CHIME_TIE_RADIUS*chime_unit_x[i]; }
static inline float chime_rest_z(unsigned i) { return CHIME_TIE_RADIUS*chime_unit_z[i]; }
typedef struct {
    float clapper_x, clapper_z, sail_x, sail_z;
    float tube_x[CHIME_COUNT], tube_z[CHIME_COUNT];
    uint32_t pair_ms; /* latest audible tube-to-tube impact, zero before the first */
    float pair_lever; /* displacement multiplier at the height of contact */
    uint8_t pair_a, pair_b;
    /* Radians. Positive components incline the hanging axis toward +X/+Z
     * beneath the fixed upper-cord anchor. All strike geometry above is local. */
    float ring_tilt_x, ring_tilt_z;
} ChimePose;

#endif
