/* SPDX-License-Identifier: GPL-3.0-only */
/* A phrase stores the seed for three gusts. Replaying the aerodynamic drive
 * from the same settled position reproduces the entire contact trajectory,
 * including silent passages and brushes, with the current instrument settings. */
enum { MEMORY_FREE, MEMORY_ARM, MEMORY_PLAY, MEMORY_SETTLE, MEMORY_PAUSE };
enum { MEMORY_GUSTS = 3, MEMORY_SETTLE_TICKS = 160 };
static struct {
    uint32_t seed, choice;
    unsigned state, gusts, tail_ticks, settle_ticks, learned;
} wind_phrase;
static volatile unsigned wind_memory;

static void memory_start(ChimePose *p, const uint8_t notes[CHIME_COUNT])
{
    wind_init(wind_phrase.seed);
    wind_tune(notes);
    p->clapper_x = p->clapper_z = p->sail_x = p->sail_z = 0.f;
    p->ring_tilt_x = p->ring_tilt_z = 0.f;
    for (unsigned i=0; i<CHIME_COUNT; ++i) p->tube_x[i] = p->tube_z[i] = 0.f;
    /* Keep the displays' last strike and pair timestamps on the live clock. */
    wind_phrase.state = MEMORY_PLAY;
    wind_phrase.gusts = wind_phrase.tail_ticks = 0;
}

static void memory_damp(ChimePose *p)
{
    /* Let the final gust ring and then settle its motion gradually. Even from
     * full travel, 160 steps at .96 leave under a tenth of a display pixel. */
    const float drag = .96f;
    wind.vx *= drag; wind.vz *= drag;
    wind.ring_vx *= drag; wind.ring_vz *= drag;
    /* Let the slow shaft-pressure tail settle together with the suspension. */
    wind.tube_breeze_x *= drag; wind.tube_breeze_z *= drag;
    p->ring_tilt_x *= drag; p->ring_tilt_z *= drag;
    p->clapper_x *= drag; p->clapper_z *= drag;
    for (unsigned i=0; i<CHIME_COUNT; ++i) {
        wind.tube_vx[i] *= drag; wind.tube_vz[i] *= drag;
        wind.return_x[i] *= drag; wind.return_z[i] *= drag;
        p->tube_x[i] *= drag; p->tube_z[i] *= drag;
    }
}

static int memory_at_rest(const ChimePose *p)
{
    if (wind.gust_length || wind.vx || wind.vz || wind.breeze_x || wind.breeze_z ||
        p->clapper_x || p->clapper_z || p->ring_tilt_x || p->ring_tilt_z ||
        wind.ring_vx || wind.ring_vz) return 0;
    for (unsigned i=0; i<CHIME_COUNT; ++i)
        if (p->tube_x[i] || p->tube_z[i] || wind.tube_vx[i] || wind.tube_vz[i]) return 0;
    return 1;
}

static unsigned memory_step(ChimePose *p, const uint8_t notes[CHIME_COUNT], unsigned strength,
                            unsigned spacing, unsigned variation, unsigned *tube,
                            unsigned *partner, uint32_t now)
{
    unsigned amount = wind_memory;
    if (!amount || !strength) {
        if (!amount) {
            wind_phrase.seed = wind_phrase.learned = 0;
            wind_phrase.state = MEMORY_FREE;
        } else {
            wind_phrase.state = MEMORY_PAUSE;
        }
        return wind_step(p, strength, spacing, variation, tube, partner, now);
    }
    if (wind_phrase.state == MEMORY_FREE || wind_phrase.state == MEMORY_PAUSE) {
        if (!wind_phrase.seed) wind_phrase.seed = wind.random;
        /* At power-on the first gust can start immediately. When arming in
         * moving wind, finish the current gust and damp before the first loop. */
        if (memory_at_rest(p)) memory_start(p, notes);
        else wind_phrase.state = MEMORY_ARM;
    }
    int between = wind.gust_step == wind.gust_length;
    if (wind_phrase.state == MEMORY_PLAY && wind_phrase.gusts >= MEMORY_GUSTS && between) {
        ++wind_phrase.tail_ticks;
        /* Respect the last gust's own lull, including edits to Spacing. */
        if (wind_phrase.tail_ticks >= 36u && wind.quiet_steps < MEMORY_SETTLE_TICKS) {
            int repeat = wind_phrase.learned && (amount == 100u ||
                         (random_word(&wind_phrase.choice)>>8)%100u < amount);
            if (!repeat) {
                wind_phrase.seed = wind.random;
                wind_phrase.learned = 0;
            }
            wind_phrase.state = MEMORY_SETTLE;
            wind_phrase.settle_ticks = MEMORY_SETTLE_TICKS;
        }
        if (!wind.quiet_steps) wind.quiet_steps = 1u;
    } else if (wind_phrase.state == MEMORY_ARM && between) {
        wind_phrase.state = MEMORY_SETTLE;
        wind_phrase.settle_ticks = MEMORY_SETTLE_TICKS;
    }
    if (wind_phrase.state == MEMORY_SETTLE) {
        if (!wind_phrase.settle_ticks) {
            memory_start(p, notes);
        } else {
            --wind_phrase.settle_ticks;
            wind.lull_spacing = spacing;
            wind.quiet_steps = 2u;
            memory_damp(p);
        }
    }
    unsigned velocity = wind_step(p, strength, spacing, variation, tube, partner, now);
    if (wind_phrase.state == MEMORY_PLAY) {
        if (wind.gust_step == 1u) ++wind_phrase.gusts;
        if (velocity) wind_phrase.learned = 1;
    }
    return velocity;
}
