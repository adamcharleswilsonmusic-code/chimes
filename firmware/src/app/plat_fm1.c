/* SPDX-License-Identifier: GPL-3.0-only */
/* OMNI platform on the FM-1: plat.h over Felucca's HAL, panel map, USB rings and storage.
 * Part of the unity build (omni.c), after the HAL, usb.c, storage.c and panel.c. */

uint32_t plat_ms(void) { return fm1_ms; }

static uint32_t panel_button_mask(uint32_t raw)
{
    uint32_t out = 0, i;
    for (i = 0; i < NB; i++)
        if (raw & (1u << panel.btn[i]))
            out |= 1u << i;
    return out;
}

uint32_t plat_buttons(void) { return panel_button_mask(fm1_in.buttons); }
uint32_t plat_button_presses(void) { return panel_button_mask(fm1_input_edges(0)); }
uint32_t plat_keys(void) { return fm1_in.notes & ((1u << NKEYS) - 1u); }
uint32_t plat_key_presses(void) { return fm1_input_note_edges(); }

int32_t plat_enc(int role)
{
    if (role < 0 || role >= NE)
        return 0;
    return fm1_enc_take(panel.enc[role]) * panel.dir[role];
}

static volatile uint32_t master_q12 = 2048;
uint32_t plat_master(void) { return master_q12; }

/* LEDs: the picture is built off-line and copied one byte per column (Felucca: clearing
 * and relighting would let the 10 kHz scan catch the dark gap and flicker) */
static uint8_t led_pos[FM1_NKEY];
static void led_pos_init(void)
{
    uint32_t id, p, r;
    for (id = 0; id < FM1_NKEY; id++) {
        led_pos[id] = 0xFF;
        for (p = 0; p < FM1_NCOL; p++)
            for (r = 1; r < 5u; r++)
                if (FM1_KEYMAP[r][p] == (int8_t)id)
                    led_pos[id] = (uint8_t)((p << 3) | r);
    }
}
/* Glow: every button not lit is lit dim, on one scan frame in GLOW_DIV (the HAL's fm1_led_dim) */
#define GLOW_DIV 4u
static uint8_t glow_on = 1;
void plat_glow(int on) { glow_on = (uint8_t)(on != 0); }
/* PLAY has two LEDs: its red at the button's own position, a green at the keyless matrix position
 * column 8, row PA5 (found on the device). Green, unless recording. */
static uint8_t play_red;
void plat_play_red(int red) { play_red = (uint8_t)(red != 0); }

static void button_led_masks(uint32_t buttons, uint8_t lit[FM1_NCOL], uint8_t dim[FM1_NCOL])
{
    for (unsigned i = 0; i < NB; ++i) {
        uint8_t q = led_pos[panel.btn[i]];
        if (i == B_PLAY && !play_red)            /* PLAY's green LED instead (keyless position col 8, row PA5) */
            q = (uint8_t)((8u << 3) | 1u);
        if (q == 0xFF)
            continue;
        if ((buttons >> i) & 1u)
            lit[q >> 3] |= (uint8_t)(1u << (q & 7u));
        else if (glow_on)
            dim[q >> 3] |= (uint8_t)(1u << (q & 7u));
    }
}

void plat_leds(uint32_t buttons, uint32_t keys)
{
    uint8_t lit[FM1_NCOL] = {0}, dim[FM1_NCOL] = {0};
    button_led_masks(buttons, lit, dim);
    for (unsigned key = 0; key < NKEYS; ++key) {
        const uint8_t q = led_pos[14u + key];
        if (q != 0xFF && ((keys >> key) & 1u))
            lit[q >> 3] |= (uint8_t)(1u << (q & 7u));
    }
    for (unsigned col = 0; col < FM1_NCOL; ++col) {
        fm1_led[col] = lit[col];
        fm1_led_dim[col] = dim[col];
    }
    fm1_led_dim_div = glow_on ? GLOW_DIV : 0u;
    fm1_led_pwm_publish(FM1_LED_PWM_LEGACY);
}

void plat_led_levels(uint32_t buttons, const uint8_t levels[NKEYS])
{
    /* Bit-reversed phase order spaces pulses for mid-level brightness.
     * Offset each key's phase to spread current across the cycle. */
    _Static_assert(PLAT_LED_FULL == FM1_LED_PWM_PHASES, "one brightness step per scan phase");
    static const uint8_t phase_order[FM1_LED_PWM_PHASES] = {
        0,16,8,24,4,20,12,28,2,18,10,26,6,22,14,30,
        1,17,9,25,5,21,13,29,3,19,11,27,7,23,15,31
    };
    uint8_t lit[FM1_NCOL] = {0}, dim[FM1_NCOL] = {0};
    const uint8_t slot = fm1_led_pwm_begin();
    uint8_t (*masks)[FM1_NCOL] = fm1_led_pwm[slot];

    button_led_masks(buttons, lit, dim);
    for (unsigned phase = 0; phase < FM1_LED_PWM_PHASES; ++phase)
        for (unsigned col = 0; col < FM1_NCOL; ++col)
            masks[phase][col] = lit[col] | (phase % GLOW_DIV == 0u ? dim[col] : 0u);

    for (unsigned key = 0; key < NKEYS; ++key) {
        const uint8_t q = led_pos[14u + key], level = levels[key];
        if (q == 0xFF || level == 0u)
            continue;
        const uint8_t bit = (uint8_t)(1u << (q & 7u));
        for (unsigned phase = 0; phase < FM1_LED_PWM_PHASES; ++phase)
            if (phase_order[(phase + key) & (FM1_LED_PWM_PHASES - 1u)] < level)
                masks[phase][q >> 3] |= bit;
    }
    fm1_led_pwm_publish(slot);
}

/* MIDI: Felucca's rings carry 4-byte USB-MIDI event packets, byte 0 = cable / CIN */
int plat_midi_in(uint32_t *pkt)
{
    if (mi_r == mi_w)
        return 0;
    *pkt = midi_in_q[mi_r % MQ];
    RING_PUBLISH();
    mi_r++;
    return 1;
}
void plat_midi_out(uint32_t pkt) { midi_out_event(pkt); }
/* the engine's MIDI out (from the render): a USB-MIDI packet, cable 0, CIN = the status's high nibble */
void om_midi_out(uint32_t st, uint32_t d1, uint32_t d2) { plat_midi_out(st >> 4 | st << 8 | d1 << 16 | d2 << 24); }

int plat_store_load(uint32_t obj, void *dst, uint32_t max) { return flash_ok ? st_load(obj, dst, max) : -1; }
int plat_store_save(uint32_t obj, const void *src, uint32_t len) { return flash_ok ? st_save(obj, src, len) : -9; }

static volatile uint32_t audio_cpu_pct, audio_xruns;
uint32_t plat_cpu_pct(void) { return audio_cpu_pct; }
uint32_t plat_xruns(void) { return audio_xruns; }
