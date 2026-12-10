/* SPDX-License-Identifier: GPL-3.0-only
 * Original Rain Tree audition models, specialized for the FM-1 audio thread.
 * A coupled oscillator avoids subtraction of near-equal pole coefficients at
 * low notes. Each mode retires independently as its tail becomes inaudible.
 * Strike coefficients are computed once; the sample loop needs no libm. */
enum { NYLON = 1, KOTO, CEDAR, GLASS, SILK, ALUMINUM, BAMBOO, BRASS, MODE_COUNT = 10 };
enum { DRY, GLASS_ROOM, SILK_ROOM, BUS_COUNT };
#define TAU_F 6.28318530718f

typedef struct {
    float x, y, step, damping, half_sine, base_seconds;
    float pan_l, pan_r;
    uint32_t remaining;
    uint8_t halo;
} CherryMode;

typedef struct {
    CherryMode mode[MODE_COUNT];
    uint32_t seed, age, remaining;
    unsigned type, count;
    float attack, attack_step, bloom, bloom_step;
    float noise, noise_loss, noise_lp, noise_prev, noise_cut, buzz, buzz_loss;
    float pan_l, pan_r, level, level_loss, last_l, last_r;
} ModalVoice;

typedef struct {
    float line[5776], air[4];
    unsigned head[4], remaining, valid;
} ModalRoom;

static ModalVoice modal_voices[CHERRY_BRANCHES] CHERRY_POOL;
static ModalRoom modal_rooms[2] CHERRY_POOL;
static float modal_stolen_l, modal_stolen_r, modal_low_l, modal_low_r;
static uint32_t string_touch_rng, glass_touch_rng;
static volatile unsigned selected_voice;

static int has_modal_room(unsigned type)
{
    return type == GLASS || type == SILK;
}

static float limit_range(float value, float low, float high)
{
    return value < low ? low : value > high ? high : value;
}

static float modal_sine(float angle)
{
    /* Trigger-only sine. Reduce to +/- pi/2 for the ninth-order polynomial. */
    float turns = angle / TAU_F;
    angle -= (int)(turns + (turns < 0 ? -0.5f : 0.5f)) * TAU_F;
    if (angle > TAU_F * .25f) angle = TAU_F * .5f - angle;
    if (angle < -TAU_F * .25f) angle = -TAU_F * .5f - angle;
    float xx = angle * angle;
    return angle * (1.0f - xx * (1.0f/6.0f - xx * (1.0f/120.0f -
                    xx * (1.0f/5040.0f - xx/362880.0f))));
}

static float attack_rate(float seconds)
{
    float x = 1.0f / (CHERRY_SAMPLE_RATE * seconds);
    return x * (1.0f - x * .5f);
}

static float decay_scale(unsigned decay)
{
    /* Unity at the audition setting of 64 percent. */
    return decay <= 64u ? .25f + decay * (.75f / 64.0f)
                        : 1.0f + (decay - 64u) * (1.0f / 36.0f);
}

static void mode_loss(CherryMode *m, float scale)
{
    float loss = attack_rate(m->base_seconds * scale);
    float r = 1.0f - loss;
    float step = (2.0f - loss) * m->half_sine;
    /* One Newton refinement gives sqrt((1-r)^2 + 4*r*sin(w/2)^2). */
    m->step = .5f * (step + (loss*loss + 4.0f*r*m->half_sine*m->half_sine) / step);
    m->damping = 1.0f - loss*(2.0f - loss);
}

static void mode_add(ModalVoice *v, float hz, float amplitude, float seconds,
                     float phase, float pan_offset, unsigned halo)
{
    if (hz >= .46f * CHERRY_SAMPLE_RATE || v->count >= MODE_COUNT) return;
    CherryMode *m = &v->mode[v->count++];
    float half_angle = (TAU_F * .5f / CHERRY_SAMPLE_RATE) * hz;
    m->half_sine = modal_sine(half_angle);
    m->base_seconds = seconds;
    float scale = decay_scale(current.decay);
    mode_loss(m, scale);
    float sine = modal_sine(phase), cosine = modal_sine(phase + TAU_F * .25f);
    float half_cos = modal_sine(half_angle + TAU_F * .25f);
    float loss = attack_rate(seconds * scale);
    m->x = amplitude * sine;
    m->y = amplitude * ((2.0f*m->half_sine*m->half_sine - loss)*sine +
                         2.0f*m->half_sine*half_cos*cosine) / (m->step*(1.0f-loss));
    /* Ten time constants bring the mode below -86 dB before retirement. */
    m->remaining = (uint32_t)(seconds * scale * (10.0f * CHERRY_SAMPLE_RATE));
    if (m->remaining > v->remaining) v->remaining = m->remaining;
    m->halo = (uint8_t)halo;
    if (has_modal_room(v->type)) {
        float p = limit_range(v->pan_r + pan_offset / 127.0f, 0.0f, 1.0f);
        m->pan_r = modal_sine(p * (TAU_F*.25f));
        m->pan_l = modal_sine((1.0f-p) * (TAU_F*.25f));
    }
}

static float bipolar(uint32_t *rng)
{
    return (float)(random_word(rng) >> 8) * (1.0f/8388608.0f) - 1.0f;
}

static void make_string_modes(ModalVoice *v, float hz, float touch, float length, float gain)
{
    /* Measured against the two audition voices at low and high velocity.
     * Interpolating these endpoint weights avoids a general pow on each hit. */
    static const struct { unsigned h; float soft, firm; } weights[][7] = {
        {{1,1,1},{2,.3120826f,.3609823f},{3,.1579197f,.1988986f},{4,.0973956f,.1303082f},
         {5,.0669469f,.0938672f},{6,.0492840f,.0717989f},{7,.0380395f,.0572408f}},
        {{1,1,1},{2,.3584888f,.3922920f},{3,.1967254f,.2269271f},{4,.1285142f,.1538931f},
         {5,.0923686f,.1138651f},{7,.0561377f,.0722966f},{9,.0387009f,.0514959f}}
    };
    unsigned k = v->type == KOTO;
    float position = (k ? .081f + .006f*bipolar(&v->seed)
                        : .207f + .012f*bipolar(&v->seed)) * (TAU_F*.5f);
    float norm = gain / modal_sine(position);
    for (unsigned i = 0; i < 7u; ++i) {
        unsigned h = weights[k][i].h;
        float weight = weights[k][i].soft + touch*(weights[k][i].firm-weights[k][i].soft);
        float stretch = 1.0f + (k ? .00011f : .000035f) * (float)(h*h-1u);
        float seconds = (k ? .36f : .57f) * length / (1.0f + (k ? .43f : .36f)*(h-1u));
        mode_add(v, hz*h*stretch, norm * modal_sine(h*position)*weight,
                 seconds, (k ? -.18f : .05f)*h, 0, 0);
    }
    if (k) {
        mode_add(v, hz*2.009f, .12f*gain, .21f*length, 1.1f, 0, 0);
        mode_add(v, 740.0f, .10f*gain, .028f, .8f, 0, 0);
        mode_add(v, 1587.0f, .055f*gain, .015f, -.5f, 0, 0);
        v->buzz = gain*(.055f + .084f*touch);
        v->buzz_loss = 1.0f - attack_rate(.058f);
        v->noise = gain*(.18f + .22f*touch);
        v->noise_cut = .38f;
        v->noise_loss = 1.0f - attack_rate(.009f);
        v->attack_step = attack_rate(.00082f);
    } else {
        mode_add(v, hz*1.0013f, .19f*gain, .76f*length, .27f, 0, 0);
        mode_add(v, 202.0f, .090f*gain, .035f, .32f, 0, 0);
        mode_add(v, 331.0f, .052f*gain, .025f, .66f, 0, 0);
        v->noise = gain*(.09f + .11f*touch);
        v->noise_cut = .14f;
        v->noise_loss = 1.0f - attack_rate(.010f);
        v->attack_step = attack_rate(.0028f);
    }
}

static void make_cedar_modes(ModalVoice *v, float hz, float touch, float length, float gain)
{
    mode_add(v, hz, gain, .31f*length, 0, 0, 0);
    mode_add(v, hz*3.96f, gain*(.24f+.22f*touch), .085f*length, .25f, 0, 0);
    mode_add(v, hz*9.73f, gain*(.05f+.10f*touch), .025f*length, -.1f, 0, 0);
    mode_add(v, hz*16.42f, gain*(.026f+.038f*touch), .010f*length, .55f, 0, 0);
    mode_add(v, hz*2.68f, gain*.066f, .031f*length, 1.1f, 0, 0);
    mode_add(v, hz*.998f, gain*.12f, .24f*length, -.3f, 0, 0);
    mode_add(v, 685.0f, gain*.10f, .012f, .6f, 0, 0);
    mode_add(v, 1178.0f, gain*.055f, .008f, -.3f, 0, 0);
    v->noise = gain*(.16f+.14f*touch);
    v->noise_cut = .23f;
    v->noise_loss = 1.0f - attack_rate(.0045f);
    v->attack_step = attack_rate(.00165f);
}

/* The free-hanging aluminum ratios follow Tom Irvine's measured 244 Hz tube.
 * Bamboo couples a fast 2.87x wall mode to a short hollow resonance. The
 * brass design pairs a 2.54x strike partial with a slow fundamental doublet. */
typedef struct { float ratio, weight, seconds; } TubeMode;
static const TubeMode hanging_modes[][5] = {
    {{1, 1, 1.44f}, {2.717f, .49f, .72f}, {5.213f, .69f, .69f},
     {8.402f, .25f, .30f}, {1.0022f, .11f, 1.25f}},
    {{1, 1, .14f}, {2.87f, .36f, .028f}, {4.76f, .24f, .029f},
     {3.02f, .19f, .052f}, {7.38f, .17f, .015f}},
    {{1, 1, 1.03f}, {1.0041f, .34f, .94f}, {2.54f, .61f, .46f},
     {5.31f, .25f, .16f}, {8.61f, .095f, .085f}}
};
static void make_hanging_modes(ModalVoice *v, float hz, float touch, float length, float gain)
{
    const TubeMode *modes = hanging_modes[v->type - ALUMINUM];
    for (unsigned i = 0; i < 5u; ++i) {
        const TubeMode *m = &modes[i];
        float brightness = limit_range((m->ratio-1.0f)*.40f, 0, 1);
        float weight = m->weight*(1.0f - brightness*(.73f - .64f*touch));
        mode_add(v, hz*m->ratio, gain*weight, m->seconds*length, 0, 0, 0);
    }
    unsigned bamboo = v->type == BAMBOO;
    v->noise = gain*(bamboo ? .43f + .43f*touch : .04f + .11f*touch);
    v->noise_cut = bamboo ? .31f : .41f;
    v->noise_loss = 1.0f - attack_rate(bamboo ? .0068f : .0024f);
    v->attack_step = attack_rate(bamboo ? .00110f : v->type == ALUMINUM ? .0016f : .0026f);
}

typedef struct { float ratio, amplitude, t60; int8_t offset; uint8_t halo; } RimMode;
static const RimMode glass_modes[] = {
    {1,.75f,3.90f,0,0},{1.0021f,.16f,3.15f,-12,0},{2.705f,.27f,1.19f,4,0},
    {4.186f,.18f,.54f,-15,0},{4.207f,.11f,.72f,16,0},{6.764f,.13f,.22f,6,0},
    {8.852f,.07f,.12f,-6,0}
};
static const RimMode silk_modes[] = {
    {1,.76f,2.15f,0,0},{2,.35f,1.03f,0,0},{3.002f,.19f,.64f,0,0},
    {4.004f,.08f,.34f,0,0},{5.008f,.08f,.21f,0,0},{.9984f,.34f,5.70f,-24,1},
    {2.0031f,.26f,4.30f,28,1},{1.498f,.10f,3.82f,19,1},{2.9952f,.12f,3.94f,-31,1}
};

static void make_rim_modes(ModalVoice *v, float hz, float vel, int note, float gain)
{
    glass_touch_rng = glass_touch_rng * 1664525u + 1013904223u;
    float variation = (float)(glass_touch_rng >> 16) * (1.0f/65535.0f);
    float length = 1.0f + (62-note)*.007f;
    unsigned silk = v->type == SILK;
    const RimMode *spec = silk ? silk_modes : glass_modes;
    unsigned count = silk ? sizeof silk_modes / sizeof *spec : sizeof glass_modes / sizeof *spec;
    v->attack_step = attack_rate(silk ? .00105f : .00175f);
    v->bloom_step = attack_rate(.145f + .036f*variation);
    for (unsigned i = 0; i < count; ++i) {
        float treble = limit_range((spec[i].ratio-1)*.32f,0,1);
        float hardness = 1.0f - treble*(.70f-.57f*vel-.12f*variation);
        mode_add(v, hz*spec[i].ratio, gain*spec[i].amplitude*hardness,
                 spec[i].t60*length*(1.0f/6.907755f), 0, spec[i].offset, spec[i].halo);
    }
}

static void modal_strike(unsigned type, uint8_t note, uint8_t velocity, float pan, float excitation)
{
    ModalVoice *v = modal_voices;
    for (unsigned i = 0; i < CHERRY_BRANCHES; ++i) {
        if (!modal_voices[i].remaining) { v = &modal_voices[i]; break; }
        if (modal_voices[i].level < v->level) v = &modal_voices[i];
    }
    modal_stolen_l += v->last_l;
    modal_stolen_r += v->last_r;
    /* Express an in-place clear. The board compiler materializes compound
     * literals on its stack before copying them, even at -O2. */
    __builtin_memset(v, 0, sizeof *v);
    v->type = type;
    v->seed = random_word(&string_touch_rng);
    float touch = velocity*(1.0f/127.0f), hz = CHERRY_SAMPLE_RATE/period_for(note);
    /* Level-match the actual audition phrase across presets. */
    static const float trim[CHERRY_PEARLED_ALUMINUM] = {1.0f, 1.434f, 2.173f, 2.096f, 1.126f, .993f, 1.00f, 2.15f, 1.14f};
    float strength = touch * (has_modal_room(type) ? .53f+.47f*touch : .62f+.38f*touch);
    float gain = trim[type] * strength * (has_modal_room(type) ? .50f : type == KOTO ? .21f : .29f);
    gain *= excitation;
    v->level = gain;
    v->level_loss = 1.0f - attack_rate((type == CEDAR || type == KOTO || type == BAMBOO ? .34f : .70f)*decay_scale(current.decay));
    float pan127 = (int)(pan*127.0f+.5f)*(1.0f/127.0f);
    if (has_modal_room(type)) {
        v->pan_r = pan127;
        make_rim_modes(v, hz, touch, note, gain);
    } else {
        float angle = (.19f+.62f*pan127)*(TAU_F*.25f);
        v->pan_l = modal_sine(TAU_F*.25f-angle);
        v->pan_r = modal_sine(angle);
        /* exp((60-note)*.02*ln2), bounded by the canopy pitch range. */
        float x = (60-(int)note)*.013862944f;
        float length = 1.0f + x*(1.0f+x*(.5f+x*(1.0f/6.0f+x/24.0f)));
        if (type >= ALUMINUM) make_hanging_modes(v, hz, touch, length, gain);
        else if (type == CEDAR) make_cedar_modes(v, hz, touch, length, gain);
        else make_string_modes(v, hz, touch, length, gain);
    }
}

static void modal_decay_change(unsigned old, unsigned decay)
{
    float scale = decay_scale(decay), ratio = scale/decay_scale(old);
    for (unsigned b = 0; b < CHERRY_BRANCHES; ++b) {
        ModalVoice *v = &modal_voices[b];
        if (!v->remaining) continue;
        v->remaining = 0;
        for (unsigned k = 0; k < v->count; ++k) {
            CherryMode *m = &v->mode[k];
            if (!m->remaining) continue;
            mode_loss(m, scale);
            m->remaining = (uint32_t)(m->remaining*ratio + .5f);
            if (m->remaining > v->remaining) v->remaining = m->remaining;
        }
        v->level_loss = 1.0f - attack_rate((v->type == CEDAR || v->type == KOTO || v->type == BAMBOO ? .34f : .70f)*scale);
    }
}

typedef struct { float l[SPAN_SIZE], r[SPAN_SIZE]; } ModalBus;

static void modal_mix_voice(ModalVoice *v, ModalBus *bus, unsigned count)
{
    unsigned n = count < v->remaining ? count : v->remaining;
    unsigned stereo = has_modal_room(v->type);
    float l[SPAN_SIZE] = {0}, r[SPAN_SIZE] = {0}, halo[SPAN_SIZE];
    if (v->type == SILK) {
        for (unsigned i = 0; i < n; ++i) {
            v->bloom += v->bloom_step*(1.0f-v->bloom);
            halo[i] = v->bloom;
        }
    }
    for (unsigned k = 0; k < v->count; ++k) {
        CherryMode *m = &v->mode[k];
        unsigned end = n < m->remaining ? n : m->remaining;
        if (!end) continue;
        float x = m->x, y = m->y, step = m->step, damping = m->damping;
        if (stereo) {
            float pan_l = m->pan_l, pan_r = m->pan_r;
            if (m->halo) {
                for (unsigned i = 0; i < end; ++i) {
                    y = damping*y - step*x;
                    x += step*y;
                    float signal = x*halo[i];
                    l[i] += signal*pan_l; r[i] += signal*pan_r;
                }
            } else {
                for (unsigned i = 0; i < end; ++i) {
                    y = damping*y - step*x;
                    x += step*y;
                    l[i] += x*pan_l; r[i] += x*pan_r;
                }
            }
        } else {
            for (unsigned i = 0; i < end; ++i) {
                y = damping*y - step*x;
                x += step*y;
                l[i] += x;
            }
        }
        m->x = x; m->y = y;
        m->remaining -= end;
    }
    for (unsigned i = 0; i < n; ++i) {
        v->attack += v->attack_step * (1.0f-v->attack);
        if (stereo) {
            v->last_l = l[i]*v->attack;
            v->last_r = r[i]*v->attack;
        } else {
            float sum = l[i];
            if (v->noise > .00002f) {
                v->noise_lp += v->noise_cut*(bipolar(&v->seed)-v->noise_lp);
                v->noise_prev += .033f*(v->noise_lp-v->noise_prev);
                sum += (v->noise_lp-v->noise_prev)*v->noise;
                v->noise *= v->noise_loss;
            }
            if (v->buzz > .00002f) {
                /* Bridge chatter follows the string displacement asymmetrically. */
                float contact = sum + .06f;
                if (contact > 0) sum += (contact*contact*5.0f - .12f)*v->buzz;
                v->buzz *= v->buzz_loss;
            }
            sum *= v->attack;
            v->last_l = sum*v->pan_l; v->last_r = sum*v->pan_r;
        }
        bus->l[i] += v->last_l; bus->r[i] += v->last_r;
        v->level *= v->level_loss;
    }
    v->age += n;
    v->remaining -= n;
    if (!v->remaining) v->last_l = v->last_r = 0;
}

static void modal_room(ModalRoom *room, ModalBus *bus, unsigned count, unsigned silk)
{
    static const unsigned offset[4] = {0,809,1972,3573}, length[4] = {809,1163,1601,2203};
    float wet = silk ? .23f : .12f, fb = silk ? .385f : .30f, cut = silk ? .29f : .32f;
    for (unsigned i = 0; i < count && room->remaining; ++i) {
        unsigned ix[4];
        for (unsigned j = 0; j < 4u; ++j) {
            ix[j] = room->head[j] + offset[j];
            float delayed = room->valid >= length[j] ? room->line[ix[j]] : 0.0f;
            room->air[j] += cut*(delayed-room->air[j]);
            if (++room->head[j] == length[j]) room->head[j] = 0;
        }
        float a = room->air[0]+room->air[1], b = room->air[0]-room->air[1];
        float c = room->air[2]+room->air[3], d = room->air[2]-room->air[3];
        float l = bus->l[i], r = bus->r[i];
        room->line[ix[0]] = l+fb*(a+c);
        room->line[ix[1]] = r+fb*(b+d);
        room->line[ix[2]] = .53f*r+fb*(a-c);
        room->line[ix[3]] = -.53f*l+fb*(b-d);
        bus->l[i] += wet*(room->air[1]+.62f*room->air[2]-.31f*room->air[3]);
        bus->r[i] += wet*(room->air[0]-.57f*room->air[3]+.28f*room->air[2]);
        if (room->valid < length[3]) ++room->valid;
        --room->remaining;
    }
}

static void modal_mix(ModalBus *out, unsigned count, unsigned sampled)
{
    unsigned active = modal_rooms[0].remaining | modal_rooms[1].remaining;
    for (unsigned b = 0; b < CHERRY_BRANCHES; ++b) active |= modal_voices[b].remaining;
    if (!active && !modal_stolen_l && !modal_stolen_r && !sampled) return;
    ModalBus reverb[2] = {0};
    for (unsigned b = 0; b < CHERRY_BRANCHES; ++b) {
        ModalVoice *v = &modal_voices[b];
        if (!v->remaining) continue;
        if (has_modal_room(v->type)) {
            unsigned index = v->type - GLASS;
            modal_rooms[index].remaining = CHERRY_SAMPLE_RATE*3u + count;
            modal_mix_voice(v,&reverb[index],count);
        } else {
            modal_mix_voice(v,out,count);
        }
    }
    unsigned wet[2] = {modal_rooms[0].remaining, modal_rooms[1].remaining};
    for (unsigned j = 0; j < 2u; ++j)
        if (wet[j]) modal_room(&modal_rooms[j], &reverb[j], count, j);
    float tilt = ((int)current.warmth - 66)*.012f;
    for (unsigned i = 0; i < count; ++i) {
        float l = out->l[i] + modal_stolen_l, r = out->r[i] + modal_stolen_r;
        if (wet[0]) { l += reverb[0].l[i]; r += reverb[0].r[i]; }
        if (wet[1]) { l += reverb[1].l[i]; r += reverb[1].r[i]; }
        modal_low_l += .08f*(l-modal_low_l);
        modal_low_r += .08f*(r-modal_low_r);
        out->l[i] = l + tilt*(modal_low_l-l);
        out->r[i] = r + tilt*(modal_low_r-r);
        modal_stolen_l *= .986f; modal_stolen_r *= .986f;
    }
    if (modal_stolen_l > -1e-8f && modal_stolen_l < 1e-8f) modal_stolen_l = 0;
    if (modal_stolen_r > -1e-8f && modal_stolen_r < 1e-8f) modal_stolen_r = 0;
}

static void modal_init(void)
{
    for (unsigned i = 0; i < CHERRY_BRANCHES; ++i) {
        modal_voices[i].remaining = 0;
        modal_voices[i].last_l = modal_voices[i].last_r = 0.0f;
    }
    /* No 23 KB temporary or clearing delay on reset. Each delay can be
     * read once audio has overwritten a full trip around its own ring. */
    for (unsigned i = 0; i < 2u; ++i) {
        ModalRoom *room = &modal_rooms[i];
        room->valid = room->remaining = 0;
        for (unsigned j = 0; j < 4u; ++j) {
            room->head[j] = 0;
            room->air[j] = 0.0f;
        }
    }
    modal_stolen_l = modal_stolen_r = modal_low_l = modal_low_r = 0;
    string_touch_rng = 0x751a4e93u;
    glass_touch_rng = 0xe21058cbu;
    selected_voice = 0;
}

void cherry_audio_set_voice(unsigned index)
{
    selected_voice = index < CHERRY_VOICES ? index : 0;
}
