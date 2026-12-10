/* SPDX-License-Identifier: GPL-3.0-only */
/* Run the real foreground controls, DSP and scene against a virtual panel. */
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "../firmware/src/app/plat.h"

static uint32_t wall_ms, buttons, held_buttons, keys, held, midi, button_lights;
static int32_t detents[NE];
static uint8_t key_lights[NKEYS];
static int32_t clamp(int32_t x, int32_t lo, int32_t hi) { return x < lo ? lo : x > hi ? hi : x; }
uint32_t plat_ms(void) { return wall_ms; }
uint32_t plat_buttons(void) { return held_buttons; }
uint32_t plat_keys(void) { return held; }
uint32_t plat_button_presses(void) { uint32_t b = buttons; buttons = 0; return b; }
uint32_t plat_key_presses(void) { uint32_t k = keys; keys = 0; return k; }
int32_t plat_enc(int e) { int32_t n = detents[e]; detents[e] = 0; return n; }
void plat_glow(int on) { assert(!on); }
void plat_led_levels(uint32_t b, const uint8_t levels[NKEYS])
{
    button_lights = b;
    memcpy(key_lights, levels, sizeof key_lights);
}
int plat_midi_in(uint32_t *p)
{
    if (!midi) return 0;
    *p = midi;
    midi = 0;
    return 1;
}
/* NOR model. Any access to the separate panel or project sectors is a bug in
 * a garden save. Page programs can only clear bits until the sector erases. */
static uint8_t flash_pair[8192];
static unsigned erased, fail_header, storage_reads;
static uint8_t *flash_ptr(uint32_t off, uint32_t n)
{
    assert(off >= 0xde000u && off + n <= 0xe0000u);
    return flash_pair + (off - 0xde000u);
}
static int st_read(uint32_t off, void *dst, uint32_t n)
{
    ++storage_reads;
    memcpy(dst, flash_ptr(off, n), n);
    return 0;
}
static int st_erase(uint32_t off)
{
    assert(!(off & 4095u));
    memset(flash_ptr(off, 4096), 0xff, 4096);
    ++erased;
    return 0;
}
static int st_prog(uint32_t off, const void *src, uint32_t n)
{
    if (fail_header && !(off & 4095u) && n == 32u) return -1;
    uint8_t *p = flash_ptr(off, n);
    for (unsigned i = 0; i < n; ++i) p[i] &= ((const uint8_t *)src)[i];
    return 0;
}
#include "../firmware/src/storage.c"
int plat_store_load(uint32_t obj, void *dst, uint32_t max) { return st_load(obj, dst, max); }
int plat_store_save(uint32_t obj, const void *src, uint32_t n) { return st_save(obj, src, n); }

#define CV_MAX (240u * 240u)
#define RGB(r, g, b) (((r) >> 3) << 11 | ((g) >> 2) << 5 | ((b) >> 3))
static uint16_t cv_px[CV_MAX];
static int cv_w, cv_h, dma_busy, overlays;
typedef struct {
    uint8_t h, pad, first, last;
    const uint8_t *adv, *bw;
    const uint16_t *off;
    const uint8_t *data;
} felucca_font_t;
#include "../assets/fonts/felucca_font.h"
static uint8_t text_used[240][240];
static unsigned drawn_fields, drawn_max_velocity;
static char drawn_gesture[24], drawn_lower_left[12], drawn_lower_right[12], drawn_first_knob[12];
static int drawn_wind_memory;
static unsigned drawn_preset_guide, drawn_pitch_guide;
static void lcd_sync(void) { dma_busy = 0; memset(text_used, 0, sizeof text_used); }
static void lcd_blit(int x, int y, int w, int h, const uint16_t *pixels)
{
    if (y == 120) lcd_sync();   /* lcd_window waits for the first strip */
    assert(!dma_busy && !x && (y == 0 || y == 120) && w == 240 && h == 120 && pixels == cv_px + 240 * y);
    dma_busy = 1;
}
static void cv_band(int y, int h) { assert(!y && h == 240); }
static void cv_rect(int x, int y, int w, int h, uint16_t color)
{
    assert(!dma_busy && x >= 0 && y >= 151 && x + w <= 240 && y + h <= 240 && color);
    ++overlays;
}
static int text_w(const felucca_font_t *font, const char *s)
{
    int width = 0;
    for (; *s; ++s) {
        unsigned c = (unsigned char)*s;
        assert(c >= font->first && c <= font->last);
        width += font->adv[c - font->first];
    }
    return width;
}
static void cv_text(int x, int y, const felucca_font_t *font, const char *s, uint16_t color)
{
    int width = text_w(font, s);
    assert(x >= 0 && x + width <= 240 && y >= 151 && y + font->h <= 240 && color);
    for (int i = x; i < x + width; ++i) {
        assert(!text_used[y][i]);
        text_used[y][i] = 1;
    }
    if (font == &FONT_S && (y == 197 || y == 217)) {
        assert(s[0] < '0' || s[0] > '9');
        ++drawn_fields;
    }
    if (font == &FONT_S && x == 9 && y == 176)
        snprintf(drawn_gesture, sizeof drawn_gesture, "%s", s);
    if (font == &FONT_S && x == 11 && y == 220 && !strcmp(s, "Max Velocity"))
        ++drawn_max_velocity;
    if (font == &FONT_S && y == 217 && !strcmp(s, "Wind Memory")) ++drawn_wind_memory;
    if (font == &FONT_S && y == 176 && !strcmp(s, "SAVE stores / ARP recalls")) ++drawn_preset_guide;
    if (font == &FONT_S && y == 197 && !strcmp(s, "K1 Pitch")) ++drawn_pitch_guide;
    if (font == &FONT_B && y == 197 && x < 125)
        snprintf(drawn_first_knob, sizeof drawn_first_knob, "%s", s);
    if (font == &FONT_B && y == 217)
        snprintf(x < 125 ? drawn_lower_left : drawn_lower_right, sizeof drawn_lower_left, "%s", s);
}

/* Observe the panel boundary while still exercising the production engine. */
#include "../firmware/src/dsp/cherry_audio.h"
static unsigned applied_wind_memory, wind_memory_applies;
static void observe_wind_memory(unsigned percent)
{
    ++wind_memory_applies;
    applied_wind_memory = percent;
    cherry_audio_set_wind_memory(percent);
}
#include "../firmware/src/app/cherry_scene.h"
static unsigned applied_voice = UINT32_MAX, applied_voice_writes;
static void observe_voice(unsigned voice)
{
    assert(voice == CHERRY_PEARLED_ALUMINUM);
    applied_voice = voice;
    ++applied_voice_writes;
    cherry_audio_set_voice(voice);
}
static void observe_scene(uint16_t *pixels, const CherrySnapshot *state, unsigned material)
{
    assert(material == CHERRY_PEARLED_ALUMINUM);
    cherry_scene_draw(pixels, state, material);
}
#define cherry_scene_draw observe_scene
#define cherry_audio_set_voice observe_voice
#define cherry_audio_set_wind_memory observe_wind_memory
#include "../firmware/src/app/cherry_app.c"
#undef cherry_audio_set_wind_memory
#undef cherry_audio_set_voice
#undef cherry_scene_draw

static void audio_tick(void)
{
    int32_t out[2u * 256u];
    cherry_audio_render(out, 256u, 2048u);
}

static void render_manual_note(int32_t output[2048])
{
    keys = 1u << 9;
    ui_input_only();
    cherry_audio_render(output, 1024, 2048);
}

/* Home dismisses the front panel immediately, even while an edit or status
 * overlay is on screen. Navigation must not access patch storage. */
static void check_home_preserves_edits(void)
{
    const CherryParams params = cherry_params;
    const uint8_t voice = applied_voice, spacing = gust_spacing, variation = strength_variation, velocity = max_velocity, memory = wind_memory;
    uint8_t degrees[CHIME_COUNT];
    memcpy(degrees, cherry_active_degrees(), sizeof degrees);
    uint8_t fx[FX_CONTROL_COUNT], range[RANGE_CONTROLS], noise[NOISE_CONTROL_COUNT];
    memcpy(fx, cherry_fx_values, sizeof fx);
    memcpy(range, cherry_range, sizeof range);
    memcpy(noise, cherry_noise, sizeof noise);
    const unsigned reads = storage_reads, erases = erased;

    buttons = 1u << B_HOME;
    ui_input_only();
    assert(cherry_page == PAGE_GARDEN && !hint_label[0]);
    assert(!memcmp(&params, &cherry_params, sizeof params) && voice == applied_voice);
    assert(!memcmp(degrees, cherry_active_degrees(), sizeof degrees) && spacing == gust_spacing && variation == strength_variation && velocity == max_velocity && memory == wind_memory);
    assert(!memcmp(fx, cherry_fx_values, sizeof fx));
    assert(!memcmp(range, cherry_range, sizeof range));
    assert(!memcmp(noise, cherry_noise, sizeof noise));
    int previous_overlays = overlays;
    ui_frame();
    assert(overlays == previous_overlays);
    assert(!(button_lights & ((1u << B_GLO) | (1u << B_FX) | (1u << B_EDIT))));
    assert(reads == storage_reads && erases == erased);
}

static void check_saved_fx_audio(void)
{
    enum { frames = 22050 };
    static int32_t wet[frames * 2], comparison[frames * 2];
    for (unsigned pass = 0; pass < 4; ++pass) {
        cherry_app_init(109);
        if (pass == 1) {
            cherry_fx_set(44, 0, 60, 100);
            cherry_fx_set_detail(51, 61, 46, 83);
            cherry_audio_set_noise_shape(134, 172);
        }
        if (pass == 2) {
            buttons = 1u << B_FX;
            detents[EN_K1] = -100;
            ui_input_only();
            detents[EN_SELECT] = 1;
            detents[EN_K1] = -100;
            ui_input_only();
        }
        if (pass == 3) {
            buttons = 1u << B_FX;
            detents[EN_SELECT] = -1;
            detents[EN_K4] = -100;
            ui_input_only();
            assert(cherry_fx_effect == EFFECT_NOISE && cherry_noise[NOISE_DECAY] == 0);
        }
        keys = 1u << 9;
        ui_input_only();
        cherry_audio_render(pass ? comparison : wet, frames, 2048);
        if (pass == 1)
            assert(!memcmp(wet, comparison, sizeof wet));
        if (pass == 2 || pass == 3)
            assert(memcmp(wet, comparison, sizeof wet));
    }
    cherry_app_init(109);
}

static void check_global_page(void)
{
    cherry_app_init(311);
    const uint8_t root = cherry_params.key, original_decay = cherry_params.decay, original_tone = cherry_params.warmth;
    uint8_t tuned[CHIME_COUNT];
    memcpy(tuned, cherry_active_degrees(), sizeof tuned);
    buttons = 1u << B_FX; ui_input_only();
    buttons = 1u << B_GLO; ui_input_only();
    detents[EN_PRESET] = 1 - CHERRY_PEARLED_ALUMINUM;
    ui_input_only();
    assert(cherry_page == PAGE_GLOBAL && selected_chime == 0 && applied_voice == CHERRY_PEARLED_ALUMINUM);
    unsigned last = cherry_chime_max_degree(root, cherry_params.scale);
    /* Tune each independently. The crossing of the first two pitches also
     * tests MIDI when visual chime order no longer follows pitch order. */
    for (unsigned i = 0; i < CHIME_COUNT; ++i) {
        detents[EN_SELECT] = i != 0;
        ui_input_only();
        assert(selected_chime == i && cherry_params.key == root);
        unsigned degree = i == 0 ? last : i - 1u;
        detents[EN_K1] = (int)degree - cherry_active_degrees()[i];
        ui_input_only();
        tuned[i] = (uint8_t)degree;
        assert(!memcmp(cherry_active_degrees(), tuned, sizeof tuned));
        assert(cherry_midi_branch(cherry_branch_pitch(i)) == i);
        audio_tick();
        CherrySnapshot heard;
        cherry_audio_snapshot(&heard);
        assert(heard.chime_notes[i] == cherry_branch_pitch(i) && heard.hit_strength[i] == 100);
        ui_frame();
        assert(button_lights == ((1u << B_PLAY) | (1u << B_GLO)));
        assert(!strcmp(drawn_gesture, "Global / Select"));
        for (unsigned k = 0; k < NKEYS; ++k)
            if (cherry_key_branch(k) == i) assert(key_lights[k] > 0);
    }
    detents[EN_K2] = -3;
    detents[EN_K3] = 50;
    detents[EN_K4] = -100;
    ui_input_only();
    assert(cherry_params.decay == original_decay && cherry_params.warmth == original_tone &&
           max_velocity == 127 && !memcmp(cherry_active_degrees(), tuned, sizeof tuned));
    buttons = 1u << B_EDIT; ui_input_only();
    ui_frame();
    assert(cherry_page == PAGE_EDIT && button_lights == ((1u << B_PLAY) | (1u << B_EDIT)));
    detents[EN_K1] = 100; detents[EN_K2] = -3;
    detents[EN_K3] = -65; detents[EN_K4] = -40; ui_input_only();
    assert(cherry_params.decay == original_decay - 6u && cherry_params.warmth == 100 && max_velocity == 127);
    ui_frame();
    assert(!strcmp(drawn_first_knob, "100%"));
    check_home_preserves_edits();
    buttons = 1u << B_EDIT; ui_input_only();
    buttons = 1u << B_EDIT; ui_input_only();
    assert(cherry_page == PAGE_GARDEN);
    buttons = 1u << B_EDIT; ui_input_only();
    buttons = 1u << B_FX; ui_input_only();
    assert(cherry_page == PAGE_FX);
    buttons = 1u << B_EDIT; ui_input_only();
    buttons = 1u << B_GLO; ui_input_only();
    assert(cherry_page == PAGE_GLOBAL);
    detents[EN_SELECT] = 1;
    ui_input_only();
    assert(!selected_chime);
    detents[EN_SELECT] = -1;
    ui_input_only();
    assert(selected_chime == CHIME_COUNT - 1u);
    check_home_preserves_edits();
    /* Single knob edits have four independent destinations; Tone and Decay
     * are separate from the three motion controls. */
    detents[EN_K1] = -100; ui_input_only();
    assert(!cherry_params.rain && !strcmp(hint_label, "Wind Strength"));
    detents[EN_K2] = 100; ui_input_only();
    assert(!cherry_params.rain && gust_spacing == 100 && !strcmp(hint_label, "Gust Spacing"));
    detents[EN_K3] = -100; ui_input_only();
    assert(gust_spacing == 100 && !strength_variation && !strcmp(hint_label, "Strength Variation"));
    detents[EN_K4] = 100; ui_input_only();
    assert(max_velocity == 127 && cherry_params.warmth == 100 && !strcmp(hint_label, "Max Velocity"));
    ui_frame();
    assert(cherry_params.decay == original_decay - 6u);
    buttons = 1u << B_SAVE; ui_input_only();
    detents[EN_K2] = -100; detents[EN_K3] = 100; ui_input_only();
    buttons = 1u << B_GLO; ui_input_only();
    detents[EN_K1] = 9; detents[EN_K2] = 100; ui_input_only();
    assert(memcmp(cherry_active_degrees(), tuned, sizeof tuned));
    buttons = 1u << B_ARP; ui_input_only();
    assert(cherry_page == PAGE_GLOBAL && !memcmp(cherry_active_degrees(), tuned, sizeof tuned));
    assert(gust_spacing == 100 && !strength_variation && cherry_params.decay == original_decay - 6u);
    ui_frame();
    buttons = 1u << B_FX; ui_input_only();
    assert(cherry_page == PAGE_FX);
    cherry_app_init(312);
    assert(cherry_page == PAGE_GARDEN && !memcmp(cherry_active_degrees(), tuned, sizeof tuned));
    assert(applied_voice == CHERRY_PEARLED_ALUMINUM && gust_spacing == 100 && !strength_variation);
    assert(cherry_params.warmth == 100 && cherry_params.decay == original_decay - 6u);
    buttons = 1u << B_ARP; ui_input_only();
    assert(applied_voice == CHERRY_PEARLED_ALUMINUM);
    detents[EN_ALGO] = -1; detents[EN_SELECT] = 1;
    ui_input_only();
    assert(!memcmp(cherry_active_degrees(), tuned, sizeof tuned));
    for (unsigned i = 0; i < CHIME_COUNT; ++i)
        assert(cherry_branch_pitch(i) == cherry_chime_note(cherry_params.key, cherry_params.scale, tuned[i]));
    CherryPatch invalid;
    assert(st_load(OBJ_CHERRY, &invalid, sizeof invalid) == sizeof invalid && invalid.version == 18u);
    invalid.degrees[3] = CHIME_DEGREE_MAX + 1u;
    assert(st_save(OBJ_CHERRY, &invalid, sizeof invalid) == 0);
    const unsigned last_erase = erased;
    const CherryParams edits = cherry_params;
    buttons = 1u << B_ARP; ui_input_only();
    assert(!strcmp(hint_value, "No saved chimes") && !memcmp(cherry_active_degrees(), tuned, sizeof tuned));
    assert(!memcmp(&cherry_params, &edits, sizeof edits) && erased == last_erase);
}

static void check_velocity_ceiling(void)
{
    /* Exact v11 layout from 1.4.0. Its former spare byte has no bearing
     * on the automatic cap, even when it contains a nonzero value. */
    uint8_t v11[] = {'C','H','R','Y',11, 2,0,43,66,64,40,1, 3, 0,45,0,55,41,75,42,75,
                     255,255,100,100, 0,40,18,55,209,0,0, 5,7,9,10,12,14,40,50};
    assert(st_save(OBJ_CHERRY, v11, sizeof v11) == 0);
    cherry_app_init(21);
    assert(max_velocity == 127 && !memcmp(cherry_active_degrees(), chime_pearled_degrees, CHIME_COUNT));
    detents[EN_K4] = 1; ui_input_only();
    drawn_max_velocity = 0;
    ui_frame();
    assert(drawn_max_velocity == 1 && !strcmp(hint_value, "127"));
    detents[EN_K4] = -200; ui_input_only();
    ui_frame();
    assert(max_velocity == 0 && !strcmp(hint_value, "0"));
    buttons = 1u << B_SAVE; ui_input_only();
    detents[EN_K4] = 10; ui_input_only();
    buttons = 1u << B_ARP; ui_input_only();
    assert(max_velocity == 0);
    cherry_app_init(21);
    assert(max_velocity == 0 && cherry_params.running);
    for (unsigned i = 0; i < 750; ++i) {
        audio_tick();
        CherrySnapshot quiet;
        cherry_audio_snapshot(&quiet);
        for (unsigned j = 0; j < CHIME_COUNT; ++j) assert(quiet.hit_strength[j] == 0);
        if (i == 74) assert(quiet.motion.clapper_x != 0.f || quiet.motion.clapper_z != 0.f);
    }
    keys = 1u; ui_input_only(); audio_tick();
    CherrySnapshot manual;
    cherry_audio_snapshot(&manual);
    assert(manual.hit_strength[0] == 100);
    detents[EN_K4] = 19; ui_input_only();
    assert(max_velocity == 19);
    const CherryParams settings = cherry_params;
    const uint8_t spacing = gust_spacing, variation = strength_variation;
    buttons = 1u << B_SAVE; ui_input_only();
    detents[EN_K4] = 200; ui_input_only();
    assert(max_velocity == 127);
    buttons = 1u << B_ARP; ui_input_only();
    assert(max_velocity == 19 && !memcmp(&cherry_params, &settings, sizeof settings));
    assert(!memcmp(cherry_active_degrees(), chime_pearled_degrees, CHIME_COUNT) && gust_spacing == spacing && strength_variation == variation);
    cherry_app_init(21);
    assert(max_velocity == 19);
    for (unsigned i = 0; i < 1500; ++i) {
        audio_tick();
        CherrySnapshot s;
        cherry_audio_snapshot(&s);
        for (unsigned j = 0; j < CHIME_COUNT; ++j) assert(s.hit_strength[j] <= 19);
        if (i == 1499) {
            unsigned played = 0;
            for (unsigned j = 0; j < CHIME_COUNT; ++j) played += s.hit_strength[j] != 0;
            assert(played >= 2);
        }
    }
    /* MIDI and physical/tuning auditions keep their own dynamics. */
    buttons = 1u << B_GLO; detents[EN_K1] = 1; ui_input_only();
    keys = 1u << 26;
    midi = 110u << 24 | (uint32_t)cherry_branch_pitch(2) << 16 | 0x9009u;
    ui_input_only(); audio_tick();
    CherrySnapshot s;
    cherry_audio_snapshot(&s);
    assert(s.hit_strength[0] == 100 && s.hit_strength[2] == 110 && s.hit_strength[5] == 100);
    CherryPatch invalid;
    assert(st_load(OBJ_CHERRY, &invalid, sizeof invalid) == sizeof invalid);
    invalid.max_velocity = 128;
    assert(st_save(OBJ_CHERRY, &invalid, sizeof invalid) == 0);
    assert(!cherry_patch_load(0) && max_velocity == 19);
    assert(st_save(OBJ_CHERRY, v11, sizeof v11) == 0);
    buttons = 1u << B_ARP; ui_input_only();
    assert(max_velocity == 127 && applied_voice == CHERRY_PEARLED_ALUMINUM);
    buttons = 1u << B_HOME; ui_input_only();
}

static void check_zone_lights(void)
{
    const unsigned edges[] = {0,5,9,14,18,23,NKEYS};
    CherrySnapshot scene = {0};
    /* Check both extremes of every group through the actual input handler.
     * Stop the wind and let the prior flash fade between taps. */
    cherry_app_init(160);
    if (cherry_params.running) {
        buttons = 1u << B_PLAY;
        ui_input_only();
    }
    for (unsigned c = 0; c < CHIME_COUNT; ++c) {
        for (unsigned endpoint = 0; endpoint < 2; ++endpoint) {
            for (unsigned i = 0; i < 220; ++i) audio_tick();
            keys = 1u << (endpoint ? edges[c + 1] - 1u : edges[c]);
            ui_input_only();
            audio_tick();
            ui_frame();
            for (unsigned k = 0; k < NKEYS; ++k)
                assert((key_lights[k] > 0) == (k >= edges[c] && k < edges[c + 1]));
        }
        for (unsigned i = edges[c]; i < edges[c + 1]; ++i)
            assert(cherry_key_branch(i) == c);
        scene.now_ms = scene.hit_ms[c] = 1000;
        scene.hit_strength[c] = 127;
        cherry_leds(&scene);
        for (unsigned i = 0; i < NKEYS; ++i)
            assert(key_lights[i] == (i >= edges[c] && i < edges[c + 1] ? PLAT_LED_FULL : 0u));
        scene.now_ms += 600u;
        cherry_leds(&scene);
        assert(key_lights[edges[c]] > 0 && key_lights[edges[c]] < PLAT_LED_FULL);
        scene.now_ms += 599u;
        cherry_leds(&scene);
        assert(key_lights[edges[c]] == CHIME_LED_FLOOR);
        scene.hit_ms[c] = scene.now_ms;
        cherry_leds(&scene);
        assert(key_lights[edges[c]] == PLAT_LED_FULL);
        scene.now_ms += 1200u;
        held = 1u << edges[c];
        cherry_leds(&scene);
        for (unsigned i = 0; i < NKEYS; ++i)
            assert(key_lights[i] == (i == edges[c] ? PLAT_LED_FULL : 0));
        held = 0;
        scene.hit_strength[c] = 0;
    }
    /* Two adjacent tubes can touch together. A later soft tap restarts
     * its own zone while the other zone continues fading across wrap. */
    scene.now_ms = scene.hit_ms[2] = scene.hit_ms[3] = UINT32_MAX - 999u;
    scene.hit_strength[2] = 36;
    scene.hit_strength[3] = 127;
    scene.now_ms += 1000u;
    scene.hit_ms[2] = scene.now_ms;
    cherry_leds(&scene);
    assert(key_lights[edges[2]] == 17u && key_lights[edges[3]] == 7u);
    scene.now_ms += 200u;
    cherry_leds(&scene);
    assert(key_lights[edges[2]] > 0u && key_lights[edges[3]] == 0u);
    scene.hit_ms[3] = scene.now_ms;
    unsigned distinct = 0, last = PLAT_LED_FULL + 1u;
    for (unsigned step = 0; step <= 24; ++step) {
        cherry_leds(&scene);
        unsigned level = key_lights[edges[3]];
        assert(level <= last);
        distinct += level != last;
        last = level;
        scene.now_ms += 50;
    }
    assert(last == 0 && distinct >= 18u);
}

static void check_wind_through_panel_edits(void)
{
    enum { blocks = 2400 };
    static CherrySnapshot reference[blocks];
    for (unsigned pass = 0; pass < 2; ++pass) {
        cherry_app_init(701);
        cherry_params.running = 1;
        cherry_audio_set(&cherry_params);
        cherry_audio_set_wind(100, 0, 50);
        for (unsigned i = 0; i < blocks; ++i) {
            if (pass && i % 55u == 54u) {
                if (cherry_page == PAGE_GARDEN) buttons = 1u << B_FX;
                detents[EN_SELECT] = 1;
                detents[EN_K1] = 9;
                detents[EN_K3] = -2;
                detents[EN_PRESET] = 1;
                ui_input_only();
            }
            audio_tick();
            CherrySnapshot current;
            cherry_audio_snapshot(&current);
            if (!pass) reference[i] = current;
            else {
                assert(current.now_ms == reference[i].now_ms);
                assert(!memcmp(current.hit_ms, reference[i].hit_ms, sizeof current.hit_ms));
                assert(!memcmp(current.hit_strength, reference[i].hit_strength, sizeof current.hit_strength));
            }
            cherry_leds(&current);
            for (unsigned k = 0; k < NKEYS; ++k) {
                unsigned c = cherry_key_branch(k);
                assert((key_lights[k] != 0) ==
                       (current.hit_strength[c] && current.now_ms - current.hit_ms[c] < CHIME_KEY_FADE_MS));
            }
        }
    }
    unsigned sounded = 0;
    for (unsigned i = 0; i < CHIME_COUNT; ++i)
        sounded += reference[blocks - 1].hit_strength[i] != 0;
    assert(sounded >= 2);
}

static void check_chord_algorithms(void)
{
    uint8_t v12[] = {'C','H','R','Y',12, 0,0,43,66,64,40,0, 4, 0,45,0,55,41,75,42,75,
                     255,255,100,100, 0,40,18,55,47,0,0, 3,6,8,11,13,16,40,50};
    const char *labels[] = {"Major 6/9", "Minor 9", "Sus2", "Major 9 #11"};
    const uint8_t voiced[4][6] = {{48,55,60,64,69,74}, {48,55,58,63,67,74},
                                   {48,55,60,62,67,72}, {48,55,59,64,66,74}};
    uint8_t edited[4][CHIME_COUNT];
    assert(st_save(OBJ_CHERRY, v12, sizeof v12) == 0);
    cherry_app_init(21);
    buttons = 1u << B_ARP; ui_input_only();
    assert(applied_voice == CHERRY_PEARLED_ALUMINUM && max_velocity == 47 && !cherry_params.running);
    assert(!memcmp(scale_degrees, v12 + 32, CHIME_COUNT));
    CherrySnapshot heard;
    for (unsigned bank = 0; bank < 4; ++bank) {
        detents[EN_ALGO] = bank ? 1 : 4;
        ui_input_only(); ui_frame(); audio_tick();
        cherry_audio_snapshot(&heard);
        assert(!strcmp(hint_value, labels[bank]) && !strcmp(hint_label, "C3"));
        assert(!memcmp(heard.chime_notes, voiced[bank], CHIME_COUNT));
        buttons = 1u << B_GLO;
        detents[EN_SELECT] = (int)bank - (int)selected_chime;
        detents[EN_K1] = 1;
        ui_input_only(); ui_frame(); audio_tick();
        cherry_audio_snapshot(&heard);
        assert(selected_chime == bank && heard.hit_strength[bank] == 100);
        assert(heard.chime_notes[bank] > voiced[bank][bank]);
        for (unsigned i = 0; i < CHIME_COUNT; ++i)
            if (i != bank) assert(heard.chime_notes[i] == voiced[bank][i]);
        memcpy(edited[bank], cherry_active_degrees(), CHIME_COUNT);
        uint8_t edited_notes[CHIME_COUNT];
        memcpy(edited_notes, heard.chime_notes, CHIME_COUNT);
        buttons = 1u << B_HOME; ui_input_only();
        detents[EN_SELECT] = 3; ui_input_only(); audio_tick();
        cherry_audio_snapshot(&heard);
        for (unsigned i = 0; i < CHIME_COUNT; ++i)
            assert(heard.chime_notes[i] == edited_notes[i] + 3);
        assert(!memcmp(edited[bank], cherry_active_degrees(), CHIME_COUNT));
        detents[EN_SELECT] = -3; ui_input_only();
    }
    detents[EN_ALGO] = 1; ui_input_only(); audio_tick();
    assert(cherry_params.scale == 0 && !memcmp(cherry_active_degrees(), v12 + 32, CHIME_COUNT));
    detents[EN_ALGO] = -1; detents[EN_SELECT] = 7;
    ui_input_only();
    assert(cherry_params.scale == 7 && !memcmp(cherry_active_degrees(), edited[3], CHIME_COUNT));
    buttons = 1u << B_SAVE; ui_input_only();
    assert(!strcmp(hint_value, "Chimes saved"));
    CherryPatch saved;
    assert(st_load(OBJ_CHERRY, &saved, sizeof saved) == 64 && saved.version == 18);
    assert(saved.params.scale == 7 && saved.params.key == 55 && saved.chord_root == 55 && saved.max_velocity == 47);
    assert(!memcmp(saved.chords, edited, sizeof edited) && !memcmp(saved.degrees, v12 + 32, CHIME_COUNT));

    /* Change a different chord and return through recall and cold boot. */
    detents[EN_ALGO] = -3; ui_input_only();
    buttons = 1u << B_GLO; detents[EN_K1] = 2; ui_input_only();
    assert(memcmp(chord_degrees, edited, sizeof edited));
    buttons = 1u << B_ARP; ui_input_only();
    assert(cherry_page == PAGE_GLOBAL && cherry_params.scale == 7 && cherry_params.key == 55);
    assert(applied_voice == CHERRY_PEARLED_ALUMINUM && !memcmp(chord_degrees, edited, sizeof edited));
    cherry_app_init(213);
    assert(cherry_params.scale == 7 && cherry_params.key == 55 && applied_voice == CHERRY_PEARLED_ALUMINUM);
    assert(!memcmp(chord_degrees, edited, sizeof edited) && !memcmp(scale_degrees, v12 + 32, CHIME_COUNT));
    buttons = 1u << B_ARP; ui_input_only();
    assert(applied_voice == CHERRY_PEARLED_ALUMINUM);
    /* Malformed records, including an inactive chord bank or a legacy mode
     * outside its original four choices, cannot partially overwrite edits. */
    CherryPatch bad = saved;
    bad.chords[2][3] = CHIME_DEGREE_MAX + 1;
    assert(st_save(OBJ_CHERRY, &bad, sizeof bad) == 0 && !cherry_patch_load(0));
    bad = saved;
    bad.params.scale = 8;
    assert(st_save(OBJ_CHERRY, &bad, sizeof bad) == 0 && !cherry_patch_load(0));
    v12[6] = 4;
    assert(st_save(OBJ_CHERRY, v12, sizeof v12) == 0 && !cherry_patch_load(0));
    assert(cherry_params.scale == 7 && !memcmp(chord_degrees, edited, sizeof edited));
    assert(st_save(OBJ_CHERRY, &saved, sizeof saved) == 0);
    buttons = 1u << B_HOME; ui_input_only();
}

static void check_chord_register(void)
{
    const uint8_t bright[] = {86,90,93,98,100,102};
    CherrySnapshot startup;
    cherry_audio_init(5329);
    cherry_audio_snapshot(&startup);
    assert(!memcmp(startup.chime_notes, bright, CHIME_COUNT));
    memset(flash_pair, 0xff, sizeof flash_pair);
    cherry_app_init(5329);
    audio_tick();
    cherry_audio_snapshot(&startup);
    assert(!memcmp(startup.chime_notes, bright, CHIME_COUNT));
    for (unsigned i = 0; i < CHIME_COUNT; ++i) assert(cherry_branch_pitch(i) == bright[i]);
    buttons = 1u << B_SAVE; ui_input_only();
    CherryPatch prior;
    assert(st_load(OBJ_CHERRY, &prior, sizeof prior) == sizeof prior);
    prior.version = 16;
    prior.chord_root = 50;
    memcpy(prior.degrees, chime_default_degrees, CHIME_COUNT);
    assert(st_save(OBJ_CHERRY, &prior, sizeof prior) == 0);
    cherry_app_init(5329);
    for (unsigned i = 0; i < CHIME_COUNT; ++i) assert(cherry_branch_pitch(i) == bright[i]);
    /* A real instrument can still carry an older save across multiple updates. */
    for (unsigned version=13; version<=16; ++version) {
        prior.version=(uint8_t)version;
        prior.voice=0;
        assert(st_save(OBJ_CHERRY, &prior, sizeof prior) == 0);
        cherry_app_init(5329);
        audio_tick();
        CherrySnapshot heard;
        cherry_audio_snapshot(&heard);
        assert(!memcmp(heard.chime_notes, bright, CHIME_COUNT));
    }
    ++prior.degrees[5]; /* A single edited tube preserves the entire old tuning. */
    assert(st_save(OBJ_CHERRY, &prior, sizeof prior) == 0);
    cherry_app_init(5329);
    assert(!memcmp(scale_degrees, prior.degrees, CHIME_COUNT) && chord_root == 50);
    prior.version = 17;
    --prior.degrees[5]; /* Carried-over early voicing in a newer slot. */
    prior.chord_root = 57; /* Independent of the active pentatonic scale. */
    assert(st_save(OBJ_CHERRY, &prior, sizeof prior) == 0);
    cherry_app_init(5329);
    audio_tick();
    assert(!memcmp(scale_degrees, chime_pearled_degrees, CHIME_COUNT) && chord_root == 57);
    buttons = 1u << B_ARP; ui_input_only();
    assert(!memcmp(scale_degrees, prior.degrees, CHIME_COUNT) && chord_root == 57);
    const uint8_t released_v17[] = {15,17,18,20,21,22};
    prior.chord_root = 62;
    memcpy(prior.degrees, released_v17, CHIME_COUNT);
    assert(st_save(OBJ_CHERRY, &prior, sizeof prior) == 0);
    cherry_app_init(5329);
    assert(chord_root == 74);
    for (unsigned i = 0; i < CHIME_COUNT; ++i) assert(cherry_branch_pitch(i) == bright[i]);
    ++prior.chords[0][0];
    assert(st_save(OBJ_CHERRY, &prior, sizeof prior) == 0);
    cherry_app_init(5329);
    assert(chord_root == 62 && chord_degrees[0][0] == prior.chords[0][0]);
    --prior.chords[0][0];
    --prior.degrees[2];
    assert(st_save(OBJ_CHERRY, &prior, sizeof prior) == 0);
    cherry_app_init(5329);
    assert(chord_root == 62 && !memcmp(scale_degrees, prior.degrees, CHIME_COUNT));
    prior.version = 18;
    memcpy(prior.degrees, released_v17, CHIME_COUNT);
    assert(st_save(OBJ_CHERRY, &prior, sizeof prior) == 0);
    cherry_app_init(5329);
    assert(chord_root == 62 && !memcmp(scale_degrees, prior.degrees, CHIME_COUNT));
    memset(flash_pair, 0xff, sizeof flash_pair);
    cherry_app_init(5329);
    detents[EN_ALGO] = CHIME_MAJOR_9_SHARP_11;
    ui_input_only();
    /* Extended chords spread across more than two octaves, from D5. */
    assert(cherry_params.key == 74);
    detents[EN_SELECT] = -24;
    ui_input_only(); ui_frame();
    assert(cherry_params.key == 50 && !strcmp(hint_label, "D3"));
    char pitch[12];
    cherry_pitch_readout(pitch, 4);
    assert(!strcmp(pitch, "G#4"));
    detents[EN_SELECT] = 4; ui_input_only();
    cherry_pitch_readout(pitch, 4);
    assert(!strcmp(pitch, "B#4") && !strcmp(hint_label, "F#3"));
    detents[EN_SELECT] = 5; ui_input_only(); audio_tick();
    assert(cherry_params.key == 59 && !strcmp(hint_label, "B3"));
    CherrySnapshot low, high;
    cherry_audio_snapshot(&low);
    detents[EN_SELECT] = 1; ui_input_only(); ui_frame(); audio_tick();
    cherry_audio_snapshot(&high);
    assert(cherry_params.key == 60 && !strcmp(hint_label, "C4"));
    for (unsigned i = 0; i < CHIME_COUNT; ++i)
        assert(high.chime_notes[i] == low.chime_notes[i] + 1);
    detents[EN_SELECT] = -1; ui_input_only(); audio_tick();
    cherry_audio_snapshot(&high);
    assert(!memcmp(low.chime_notes, high.chime_notes, CHIME_COUNT) && !strcmp(hint_label, "B3"));
    detents[EN_SELECT] = 27; ui_input_only(); audio_tick();
    cherry_audio_snapshot(&high);
    assert(cherry_params.key == 82 && !strcmp(hint_label, "Bb5") && high.chime_notes[5] == 108);
    for (unsigned i = 0; i < CHIME_COUNT; ++i)
        assert(high.chime_notes[i] == low.chime_notes[i] + 23);
    detents[EN_SELECT] = INT32_MAX; ui_input_only();
    assert(cherry_params.key == 82);
    detents[EN_SELECT] = INT32_MIN; ui_input_only(); audio_tick();
    cherry_audio_snapshot(&high);
    assert(cherry_params.key == 36 && high.chime_notes[0] == 36);
    for (unsigned i = 0; i < CHIME_COUNT; ++i)
        assert(high.chime_notes[i] + 23u == low.chime_notes[i]);
    /* K1 has a true low and high stop at this displaced root. Tune one
     * tube to the ceiling to exercise the extra degree and its whole-voicing limit. */
    buttons = 1u << B_GLO; detents[EN_K1] = -100; ui_input_only();
    assert(cherry_branch_pitch(0) == 36 && selected_chime == 0 && chord_root == 36);
    detents[EN_SELECT] = 1; detents[EN_K1] = 100; ui_input_only(); ui_frame(); audio_tick();
    cherry_audio_snapshot(&high);
    assert(high.chime_notes[1] == 108 && cherry_branch_pitch(1) == 108 && selected_chime == 1 && chord_root == 36);
    buttons = 1u << B_HOME; ui_input_only();
    detents[EN_SELECT] = 1; ui_input_only();
    assert(cherry_params.key == 36);
    buttons = 1u << B_SAVE; ui_input_only();
    CherryPatch saved;
    assert(st_load(OBJ_CHERRY, &saved, sizeof saved) == sizeof saved && saved.version == 18u);
    detents[EN_ALGO] = -1; detents[EN_SELECT] = 24; ui_input_only();
    buttons = 1u << B_ARP; ui_input_only(); audio_tick();
    assert(cherry_params.key == 36 && cherry_branch_pitch(1) == 108);
    cherry_app_init(21);
    assert(cherry_params.key == 36 && cherry_branch_pitch(1) == 108);
    /* Scale Select wraps at B without changing register. Its new key flows
     * into the next chord while the recent chord register is remembered. */
    detents[EN_ALGO] = 1; ui_input_only();
    detents[EN_SELECT] = -1; ui_input_only();
    assert(cherry_params.key == 11 && !strcmp(hint_label, "B"));
    detents[EN_ALGO] = CHIME_MINOR_9; ui_input_only();
    assert(cherry_params.key == 47 && !strcmp(hint_label, "B2"));
    detents[EN_SELECT] = 1; ui_input_only();
    assert(cherry_params.key == 48 && !strcmp(hint_label, "C3"));
    buttons = 1u << B_FX; detents[EN_SELECT] = 1; ui_input_only();
    assert(cherry_fx_effect == EFFECT_REVERB && cherry_params.key == 48);
    buttons = 1u << B_HOME; ui_input_only();
    detents[EN_SELECT] = 13; ui_input_only();
    assert(cherry_params.key == 61 && !strcmp(hint_label, "C#4"));
    detents[EN_ALGO] = -CHIME_MINOR_9; detents[EN_SELECT] = 1; ui_input_only();
    assert(cherry_params.scale == 0 && cherry_params.key == 2 && !strcmp(hint_label, "D"));
    buttons = 1u << B_SAVE; ui_input_only();
    cherry_app_init(8329);
    detents[EN_ALGO] = CHIME_MINOR_9; ui_input_only();
    assert(cherry_params.key == 62 && !strcmp(hint_label, "D4"));
    /* v13 stored a pitch class. Its former reserved byte may contain garbage.
     * If transposing had clipped a tube, the old audible note must survive. */
    CherryPatch old = saved;
    old.version = 13;
    old.voice = 5;
    old.params.key = 11;
    old.params.scale = CHIME_SUS2;
    old.chord_root = 222;
    for (unsigned i = 0; i < CHORD_BANKS; ++i)
        memcpy(old.chords[i], cherry_chime_default_degrees(CHIME_FIRST_CHORD + i), CHIME_COUNT);
    old.chords[2][5] = (uint8_t)cherry_chime_max_degree_at(0, CHIME_SUS2, 96);
    assert(st_save(OBJ_CHERRY, &old, sizeof old) == 0);
    cherry_app_init(33);
    buttons = 1u << B_SEL; ui_input_only();
    assert(cherry_params.key == 59 && !strcmp(hint_label, "B3"));
    assert(cherry_branch_pitch(5) == cherry_chime_note(11, CHIME_SUS2, cherry_chime_max_degree_at(11, CHIME_SUS2, 96)));
    /* Invalid newer records, including a legal pitch class in the wrong
     * octave for this edited six-note span, must leave current state alone. */
    CherryPatch bad = saved;
    bad.chord_root = bad.params.key = 48;
    assert(st_save(OBJ_CHERRY, &bad, sizeof bad) == 0 && !cherry_patch_load(0));
    bad = saved;
    bad.chord_root = bad.params.key = 255;
    assert(st_save(OBJ_CHERRY, &bad, sizeof bad) == 0 && !cherry_patch_load(0));
    bad = saved;
    bad.chords[0][0] = 0;
    bad.chords[0][1] = (uint8_t)cherry_chime_max_degree(36, CHIME_MAJOR_69);
    assert(st_save(OBJ_CHERRY, &bad, sizeof bad) == 0 && !cherry_patch_load(0));
    assert(cherry_params.key == 59 && cherry_params.scale == CHIME_SUS2);
    assert(st_save(OBJ_CHERRY, &saved, sizeof saved) == 0);
    buttons = 1u << B_HOME; ui_input_only();
}

static void expect_octave(const uint8_t original[CHIME_COUNT], int semitones)
{
    CherrySnapshot heard;
    audio_tick();
    cherry_audio_snapshot(&heard);
    for (unsigned i = 0; i < CHIME_COUNT; ++i) {
        if (cherry_branch_pitch(i) != original[i] + semitones)
            fprintf(stderr, "Mode %u tube %u: %u, expected %d (%s)\n", cherry_params.scale, i, cherry_branch_pitch(i), original[i] + semitones, hint_value);
        assert(cherry_branch_pitch(i) == original[i] + semitones);
        assert(heard.chime_notes[i] == original[i] + semitones);
    }
}

static void check_octave_buttons(void)
{
    const uint32_t down = 1u << B_OCTDN, up = 1u << B_OCTUP;
    memset(flash_pair, 0xff, sizeof flash_pair);
    for (unsigned mode = 0; mode < CHIME_MODE_COUNT; ++mode) {
        cherry_app_init(41);
        detents[EN_ALGO] = (int)mode;
        ui_input_only();
        uint8_t notes[CHIME_COUNT];
        for (unsigned i = 0; i < CHIME_COUNT; ++i) notes[i] = cherry_branch_pitch(i);
        const unsigned start_root = chord_root;
        held_buttons = buttons = down; ui_input_only();
        expect_octave(notes, 0);
        held_buttons = 0; ui_input_only();
        expect_octave(notes, -12);
        assert(!strcmp(hint_value, "Octave down"));
        assert(chord_root == (mode >= CHIME_FIRST_CHORD ? start_root - 12 : start_root));
        buttons = up; ui_input_only();
        expect_octave(notes, 0);
        assert(!strcmp(hint_value, "Octave up"));
        assert(chord_root == start_root);
    }
    for (unsigned mode = 0; mode < CHIME_MODE_COUNT; mode += CHIME_FIRST_CHORD) {
        memset(flash_pair, 0xff, sizeof flash_pair);
        cherry_app_init(42);
        detents[EN_ALGO] = (int)mode;
        buttons = 1u << B_GLO; detents[EN_SELECT] = 4;
        detents[EN_K1] = 127; ui_input_only();
        uint8_t notes[CHIME_COUNT];
        for (unsigned i = 0; i < CHIME_COUNT; ++i) notes[i] = cherry_branch_pitch(i);
        assert(cherry_branch_pitch(4) > CHERRY_HIGHEST_NOTE - 12u);
        drawn_pitch_guide = 0; ui_frame();
        assert(drawn_pitch_guide == 1);
        buttons = down; ui_input_only();
        expect_octave(notes, 0);
        buttons = 1u << B_EDIT; ui_input_only();
        drawn_preset_guide = 0; ui_frame();
        assert(drawn_preset_guide == 1);
        buttons = 1u << B_HOME; ui_input_only();
        buttons = up; ui_input_only();
        expect_octave(notes, 0);
        assert(!strcmp(hint_value, "Upper limit"));
        buttons = down; ui_input_only();
        expect_octave(notes, -12);
        /* A staggered two-button hold belongs to the update gesture. */
        held_buttons = buttons = down; ui_input_only();
        held_buttons |= up; buttons = up; ui_input_only();
        held_buttons = up; ui_input_only();
        held_buttons = 0; ui_input_only();
        expect_octave(notes, -12);
        buttons = 1u << B_SAVE; ui_input_only();
        buttons = up; ui_input_only();
        expect_octave(notes, 0);
        buttons = 1u << B_ARP; ui_input_only();
        expect_octave(notes, -12);
        cherry_app_init(43);
        expect_octave(notes, -12);
        /* Move the edited tube to the other end of the available scale.
         * Neither button is allowed to compress or clip the intervals. */
        buttons = 1u << B_GLO; detents[EN_K1] = -127; ui_input_only();
        buttons = 1u << B_HOME; ui_input_only();
        while (cherry_branch_pitch(0) >= CHERRY_LOWEST_NOTE + 12u) {
            for (unsigned i = 0; i < CHIME_COUNT; ++i) notes[i] = cherry_branch_pitch(i);
            buttons = down; ui_input_only();
            expect_octave(notes, -12);
        }
        for (unsigned i = 0; i < CHIME_COUNT; ++i) notes[i] = cherry_branch_pitch(i);
        buttons = down; ui_input_only();
        expect_octave(notes, 0);
        assert(!strcmp(hint_value, "Lower limit"));
    }
}

static void check_saved_instrument(void)
{
    memset(flash_pair, 0xff, sizeof flash_pair);
    cherry_app_init(34);
    assert(applied_voice == CHERRY_PEARLED_ALUMINUM && !strcmp(hint_value, "Pearled Aluminum"));
    ui_frame();
    buttons = 1u << B_PLAY; ui_input_only();
    int32_t heard[2048];
    render_manual_note(heard);
    int audible = 0;
    for (unsigned i = 0; i < sizeof heard / sizeof heard[0]; ++i)
        audible |= heard[i] != 0;
    assert(audible);
    uint8_t v12[] = {'C','H','R','Y',12, 2,0,43,66,64,40,0, 0, 0,45,0,55,41,75,42,75,
                     255,255,100,100, 0,40,18,55,47,0,0, 5,7,9,10,12,14,40,50};
    for (unsigned v = 0; v < 6; ++v) {
        v12[12] = (uint8_t)v;
        assert(st_save(OBJ_CHERRY, v12, sizeof v12) == 0);
        buttons = 1u << B_ARP; ui_input_only();
        assert(applied_voice == CHERRY_PEARLED_ALUMINUM && max_velocity == 47);
    }
    v12[12] = 6;
    assert(st_save(OBJ_CHERRY, v12, sizeof v12) == 0 && !cherry_patch_load(0));
    buttons = 1u << B_SAVE; ui_input_only();
    CherryPatch old;
    assert(st_load(OBJ_CHERRY, &old, sizeof old) == sizeof old && old.version == 18 &&
           old.voice == CHERRY_PEARLED_ALUMINUM);
    /* Every formerly selectable ID loads its saved performance settings with the
     * current instrument. Loading or cold-starting never rewrites the slot. */
    for (unsigned version = 14; version <= 18; ++version) {
        old.version = (uint8_t)version;
        unsigned valid_voices = version >= 16 ? 10 : 9;
        for (unsigned id = 0; id < valid_voices; ++id) {
            old.voice = (uint8_t)id;
            old.max_velocity = (uint8_t)(80 + id);
            assert(st_save(OBJ_CHERRY, &old, sizeof old) == 0);
            unsigned before = erased;
            cherry_app_init(34);
            assert(applied_voice == CHERRY_PEARLED_ALUMINUM && max_velocity == old.max_velocity);
            buttons = 1u << B_ARP; ui_input_only();
            assert(!strcmp(hint_value, "Chimes loaded") && max_velocity == old.max_velocity);
            assert(erased == before);
        }
        old.voice = (uint8_t)valid_voices;
        assert(st_save(OBJ_CHERRY, &old, sizeof old) == 0 && !cherry_patch_load(0));
    }
    /* Tune each sampled chime from the front panel, save, restart and recall. */
    buttons = 1u << B_GLO; ui_input_only();
    uint8_t tuned[CHIME_COUNT];
    memcpy(tuned, cherry_active_degrees(), sizeof tuned);
    for (unsigned i = 0; i < CHIME_COUNT; ++i) {
        detents[EN_SELECT] = (int)i - selected_chime;
        detents[EN_K1] = (i & 1u) ? -1 : 1;
        tuned[i] = (uint8_t)(tuned[i] + detents[EN_K1]);
        ui_input_only();
        assert(selected_chime == i && !memcmp(tuned, cherry_active_degrees(), sizeof tuned));
    }
    buttons = 1u << B_SAVE; ui_input_only();
    cherry_app_init(34);
    assert(applied_voice == CHERRY_PEARLED_ALUMINUM);
    buttons = 1u << B_ARP; ui_input_only();
    assert(applied_voice == CHERRY_PEARLED_ALUMINUM && !memcmp(tuned, cherry_active_degrees(), sizeof tuned));
    old.version = 16; old.voice = 10;
    assert(st_save(OBJ_CHERRY, &old, sizeof old) == 0 && !cherry_patch_load(0));
    assert(applied_voice == CHERRY_PEARLED_ALUMINUM);
    buttons = 1u << B_HOME; ui_input_only();
}

static void check_wind_memory_panel(void)
{
    memset(flash_pair, 0xff, sizeof flash_pair);
    cherry_app_init(211);
    assert(!wind_memory && !applied_wind_memory);
    /* A non-default chord and wind give the migration a realistic
     * payload. Its historic rain memory must survive independently. */
    detents[EN_ALGO] = CHIME_MAJOR_9_SHARP_11;
    detents[EN_SELECT] = 1;
    detents[EN_PRESET] = 3;
    detents[EN_K1] = 5;
    detents[EN_K2] = 7;
    detents[EN_K3] = -10;
    ui_input_only();
    buttons = 1u << B_GLO; detents[EN_SELECT] = 3; detents[EN_K1] = -1; ui_input_only();
    const CherryParams original = cherry_params;
    const uint8_t spacing = gust_spacing, variation = strength_variation;
    uint8_t degrees[CHIME_COUNT];
    memcpy(degrees, cherry_active_degrees(), sizeof degrees);
    assert(applied_voice == CHERRY_PEARLED_ALUMINUM && original.key == 75);
    buttons = 1u << B_EDIT; ui_input_only();
    drawn_fields = 0; drawn_wind_memory = 0; ui_frame();
    assert(drawn_fields == 3 && drawn_wind_memory == 1 && !strcmp(drawn_lower_right, "0%"));
    detents[EN_K3] = 79; detents[EN_K4] = -100; ui_input_only(); ui_frame();
    assert(wind_memory == 79 && applied_wind_memory == 79 && !strcmp(drawn_lower_right, "79%"));
    assert(!memcmp(&cherry_params, &original, sizeof original) && spacing == gust_spacing && variation == strength_variation);
    buttons = 1u << B_SAVE; ui_input_only();
    CherryPatch saved;
    assert(st_load(OBJ_CHERRY, &saved, sizeof saved) == 64 && saved.version == 18 &&
           saved.wind_memory == 79 && ((const uint8_t*)&saved)[31] == 79);
    detents[EN_K3] = 100; ui_input_only(); ui_frame();
    assert(!strcmp(drawn_lower_right, "100%") && applied_wind_memory == 100);
    detents[EN_K3] = -110; ui_input_only();
    assert(!wind_memory && !applied_wind_memory);
    unsigned writes = wind_memory_applies;
    buttons = 1u << B_HOME; ui_input_only();
    /* Ordinary controls and navigation don't restart a memorized phrase. */
    detents[EN_K3] = 1; ui_input_only();
    buttons = 1u << B_FX; detents[EN_K3] = 5; ui_input_only();
    assert(wind_memory_applies == writes && !applied_wind_memory);
    buttons = 1u << B_ARP; ui_input_only();
    assert(cherry_page == PAGE_FX && applied_wind_memory == 79 && wind_memory == 79);
    assert(!memcmp(&cherry_params, &original, sizeof original) && variation == strength_variation);
    assert(!memcmp(cherry_active_degrees(), degrees, sizeof degrees) && applied_voice == CHERRY_PEARLED_ALUMINUM);
    cherry_app_init(21);
    assert(applied_wind_memory == 79 && wind_memory == 79 && applied_voice == CHERRY_PEARLED_ALUMINUM);

    /* v14's padding is not a memory percentage even if it looks like one.
     * Newer saves reject out-of-range data without changing live state. */
    CherryPatch old = saved;
    old.version = 14;
    old.voice = 8;
    old.wind_memory = 79;
    old.params.memory = 97;
    old.params.key = old.chord_root = 63; /* This voicing fit below C7 in v14. */
    assert(st_save(OBJ_CHERRY, &old, sizeof old) == 0);
    buttons = 1u << B_ARP; ui_input_only();
    assert(!wind_memory && !applied_wind_memory && cherry_params.memory == 97 &&
           cherry_params.key == old.params.key && applied_voice == CHERRY_PEARLED_ALUMINUM);
    assert(!memcmp(cherry_active_degrees(), degrees, sizeof degrees));
    old.wind_memory = 255;
    assert(st_save(OBJ_CHERRY, &old, sizeof old) == 0);
    cherry_app_init(21);
    assert(!wind_memory && !applied_wind_memory && cherry_params.memory == 97);
    CherryPatch bad = saved;
    bad.wind_memory = 101;
    assert(st_save(OBJ_CHERRY, &bad, sizeof bad) == 0);
    writes = wind_memory_applies;
    buttons = 1u << B_ARP; ui_input_only();
    assert(!strcmp(hint_value, "No saved chimes") && wind_memory_applies == writes && cherry_params.memory == 97);
    assert(st_save(OBJ_CHERRY, &saved, sizeof saved) == 0);
    buttons = 1u << B_HOME; ui_input_only();
}

int main(void)
{
    memset(flash_pair, 0xff, sizeof flash_pair);
    cherry_app_init(75);
    assert(!strcmp(hint_label, "Chimes") && !strcmp(hint_value, "Pearled Aluminum"));
    buttons = 1u << B_ARP;
    ui_input_only();
    assert(!strcmp(hint_label, "Recall") && !strcmp(hint_value, "No saved chimes"));
    assert(erased == 0u);
    assert(cherry_params.key == 2 && cherry_params.scale == 0 && cherry_params.running);
    assert(applied_voice == CHERRY_PEARLED_ALUMINUM);
    detents[EN_SELECT] = -3;
    detents[EN_ALGO] = 3;
    detents[EN_K1] = -1000;
    detents[EN_K2] = 1000;
    detents[EN_K3] = -3;
    detents[EN_K4] = 4;
    buttons = 1u << B_PLAY;
    ui_input_only();
    assert(cherry_params.key == 11 && cherry_params.scale == 3 && !cherry_params.running);
    assert(cherry_params.rain == 0 && gust_spacing == 100 && strength_variation == PANEL_GUST_VARIATION_DEFAULT - 6 &&
           cherry_params.warmth == 66 && cherry_params.decay == 64 && max_velocity == 127);
    buttons = 1u << B_SEL;
    ui_input_only();
    assert(!strcmp(hint_label, "B") && !strcmp(hint_value, "Natural minor"));
    assert(applied_voice == CHERRY_PEARLED_ALUMINUM);
    CherryParams original = cherry_params;
    buttons = 1u << B_ARP;
    ui_input_only();
    assert(!strcmp(hint_value, "No saved chimes") && !memcmp(&original, &cherry_params, sizeof original));
    assert(applied_voice == CHERRY_PEARLED_ALUMINUM && !erased);
    check_home_preserves_edits();
    /* The front-panel Presets encoder identifies the store and recall buttons.
     * Turning it in either direction never accesses the slot or changes sound. */
    const int turns[] = {1, -1, 29, -60};
    unsigned writes = applied_voice_writes, before_reads = storage_reads, before_erases = erased;
    for (unsigned i = 0; i < sizeof turns / sizeof turns[0]; ++i) {
        detents[EN_PRESET] = turns[i];
        ui_input_only();
        assert(!detents[EN_PRESET] && applied_voice_writes == writes && cherry_page == PAGE_GARDEN);
        assert(!strcmp(hint_label, "SAVE stores") && !strcmp(hint_value, "ARP recalls"));
        assert(storage_reads == before_reads && erased == before_erases);
        assert(!memcmp(&original, &cherry_params, sizeof original));
        ui_frame();
    }
    buttons = 1u << B_FX;
    ui_input_only();
    assert(cherry_page == PAGE_FX && !memcmp(cherry_fx_values, cherry_fx_defaults, FX_CONTROL_COUNT));
    detents[EN_PRESET] = CHERRY_VOICES;
    detents[EN_K1] = 22;
    detents[EN_K2] = -100;
    detents[EN_K3] = 5;
    detents[EN_K4] = -7;
    ui_input_only();
    assert(cherry_fx_effect == 0);
    const uint8_t echo_only[] = {44, 0, 0, 55, 51, 61, 42, 75};
    assert(!memcmp(cherry_fx_values, echo_only, FX_CONTROL_COUNT));
    ui_frame();
    detents[EN_SELECT] = 1;
    detents[EN_K1] = 30;
    detents[EN_K2] = 100;
    detents[EN_K3] = 2;
    detents[EN_K4] = 4;
    ui_input_only();
    assert(cherry_fx_effect == 1);
    const uint8_t desired_fx[] = {44, 0, 60, 100, 51, 61, 46, 83};
    assert(applied_voice == CHERRY_PEARLED_ALUMINUM && !memcmp(cherry_fx_values, desired_fx, FX_CONTROL_COUNT));
    assert(!memcmp(&cherry_params, &original, sizeof original));
    char readout[12];
    cherry_fx_readout(readout, FX_ECHO_TIME);
    assert(!strcmp(readout, "65ms"));
    cherry_fx_readout(readout, FX_REVERB_DECAY);
    assert(!strcmp(readout, "8.0s"));
    cherry_fx_readout(readout, FX_FILTER);
    char expected_filter[12];
    snprintf(expected_filter, sizeof expected_filter, "%uHz", cherry_fx_filter_hz(61));
    assert(!strcmp(readout, expected_filter));
    ui_frame();
    assert(button_lights == 1u << B_FX);
    check_home_preserves_edits();
    buttons = 1u << B_FX;
    ui_input_only();
    assert(cherry_page == PAGE_FX && cherry_fx_effect == EFFECT_REVERB);
    detents[EN_PRESET] = -1;
    ui_input_only();
    assert(applied_voice == CHERRY_PEARLED_ALUMINUM);
    detents[EN_PRESET] = 1;
    buttons = 1u << B_FX;
    ui_input_only();
    assert(cherry_page == PAGE_GARDEN && applied_voice == CHERRY_PEARLED_ALUMINUM);
    buttons = 1u << B_FX;
    ui_input_only();
    assert(cherry_page == PAGE_FX && cherry_fx_effect == 1);
    detents[EN_SELECT] = 1;
    ui_input_only();
    assert(cherry_fx_effect == EFFECT_NOISE && !memcmp(cherry_noise, cherry_noise_defaults, NOISE_CONTROL_COUNT));
    drawn_fields = 0;
    ui_frame();
    assert(drawn_fields == 4 && !strcmp(drawn_gesture,"FX / Select"));
    assert(!strcmp(drawn_lower_left,"4ms") && !strcmp(drawn_lower_right,"144ms"));
    detents[EN_K1] = 17;
    detents[EN_K2] = 21;
    detents[EN_K3] = 8;
    detents[EN_K4] = 9;
    buttons = 1u << B_SEL;
    ui_input_only();
    const uint8_t wanted_noise[] = {34,82,134,172};
    ui_frame();
    char decay_ms[12];
    snprintf(decay_ms, sizeof decay_ms, "%ums", cherry_audio_noise_decay_ms(73));
    assert(!strcmp(drawn_lower_right,decay_ms) && !strcmp(hint_value,"Natural minor"));
    detents[EN_K3] = detents[EN_K4] = 100;
    ui_input_only();
    ui_frame();
    assert(!strcmp(drawn_lower_left,"1.00s") && !strcmp(drawn_lower_right,"4.00s"));
    buttons = 1u << B_SEL;
    detents[EN_K3] = detents[EN_K4] = -100;
    ui_input_only();
    ui_frame();
    assert(!strcmp(drawn_lower_left,"1ms") && !strcmp(drawn_lower_right,"12ms") && !strcmp(hint_value,"Natural minor"));
    detents[EN_K3] = detents[EN_K4] = 50;
    ui_input_only();
    ui_frame();
    assert(!strcmp(drawn_lower_left,"100ms") && !strcmp(drawn_lower_right,"450ms"));
    detents[EN_K3] = detents[EN_K4] = 1;
    ui_input_only();
    ui_frame();
    assert(!strcmp(drawn_lower_left,"104ms") && !strcmp(drawn_lower_right,"469ms"));
    detents[EN_K3] = 16;
    detents[EN_K4] = 35;
    ui_input_only();
    ui_frame();
    assert(!strcmp(drawn_lower_left,"249ms") && !strcmp(drawn_lower_right,"2.47s"));
    assert(!memcmp(cherry_noise, wanted_noise, NOISE_CONTROL_COUNT));
    assert(!memcmp(cherry_fx_values, desired_fx, FX_CONTROL_COUNT));
    assert(!memcmp(cherry_range, cherry_range_defaults, RANGE_CONTROLS));
    assert(!memcmp(&cherry_params, &original, sizeof original));
    detents[EN_SELECT] = 1;
    ui_input_only();
    assert(cherry_fx_effect == 0 && !memcmp(&cherry_params, &original, sizeof original));
    buttons = 1u << B_SEL;
    ui_input_only();
    assert(!strcmp(hint_value, "Natural minor") && cherry_noise[NOISE_DECAY] == 172);
    buttons = 1u << B_FX;
    ui_input_only();
    assert(cherry_page == PAGE_GARDEN);

    /* All keys pressed and released between LCD frames still excite all six chimes. */
    keys = (1u << NKEYS) - 1u;
    ui_input_only();
    audio_tick();
    ui_frame();
    assert(!button_lights);
    CherrySnapshot state;
    cherry_audio_snapshot(&state);
    for (unsigned i = 0; i < CHIME_COUNT; ++i) assert(state.hit_strength[i] == 100);
    for (unsigned i = 0; i < NKEYS; ++i) assert(key_lights[i] > 0);

    uint8_t note = cherry_branch_pitch(4);
    midi = (uint32_t)84 << 24 | (uint32_t)note << 16 | 0x9409u;
    ui_input_only();
    audio_tick();
    cherry_audio_snapshot(&state);
    assert(state.hit_strength[4] == 84);
    uint32_t last_hit = state.hit_ms[4];
    midi = (uint32_t)note << 16 | 0x9409u;
    ui_input_only();
    audio_tick();
    cherry_audio_snapshot(&state);
    assert(state.hit_ms[4] == last_hit);

    /* An erased header cannot authorize erasing foreign data further into
     * either slot. The panel reports the collision without writing. */
    for (unsigned slot = 0; slot < 2; ++slot) {
        unsigned mark = slot * 4096u + 4093u;
        flash_pair[mark] = 0x36;
        buttons = 1u << B_SAVE;
        ui_input_only();
        assert(!erased && !strcmp(hint_label, "Save") && !strcmp(hint_value, "Storage in use") &&
               flash_pair[mark] == 0x36);
        flash_pair[mark] = 0xff;
    }
    buttons = 1u << B_SAVE;
    ui_input_only();
    assert(erased == 1u && !strcmp(hint_label, "Save") && !strcmp(hint_value, "Chimes saved"));
    detents[EN_SELECT] = 2;
    ui_input_only();
    detents[EN_PRESET] = CHERRY_VOICES - 3;
    buttons = (1u << B_PLAY) | (1u << B_FX);
    detents[EN_K1] = 10;
    ui_input_only();
    assert(cherry_params.key == 1 && cherry_params.running && applied_voice == CHERRY_PEARLED_ALUMINUM);
    assert(cherry_fx_values[FX_ECHO_MIX] == 64);
    detents[EN_SELECT] = -1;
    detents[EN_K1] = detents[EN_K2] = -100;
    detents[EN_K3] = detents[EN_K4] = -100;
    buttons = 1u << B_SEL;
    ui_input_only();
    assert(cherry_fx_effect == EFFECT_NOISE && cherry_noise[NOISE_MIX] == 0 && cherry_noise[NOISE_TONE] == 0);
    assert(!cherry_noise[NOISE_ATTACK] && !cherry_noise[NOISE_DECAY] && hint_label[0]);
    check_home_preserves_edits();
    buttons = 1u << B_FX;
    ui_input_only();
    assert(cherry_page == PAGE_FX && cherry_fx_effect == EFFECT_NOISE);
    buttons = 1u << B_ARP;
    ui_input_only();
    assert(cherry_params.key == 11 && !cherry_params.running && applied_voice == CHERRY_PEARLED_ALUMINUM);
    assert(cherry_page == PAGE_FX && !strcmp(hint_label, "Recall") && !strcmp(hint_value, "Chimes loaded"));
    assert(!memcmp(cherry_fx_values, desired_fx, FX_CONTROL_COUNT));
    assert(!memcmp(cherry_noise, wanted_noise, NOISE_CONTROL_COUNT));
    applied_voice = UINT32_MAX;
    cherry_app_init(76);
    assert(cherry_params.key == 11 && !cherry_params.running && applied_voice == CHERRY_PEARLED_ALUMINUM);
    assert(cherry_page == PAGE_GARDEN && !memcmp(cherry_fx_values, desired_fx, FX_CONTROL_COUNT));
    assert(!memcmp(cherry_noise, wanted_noise, NOISE_CONTROL_COUNT));
    int32_t from_boot[2048], expected[2048], changed[2048];
    render_manual_note(from_boot);
    cherry_app_init(76);
    cherry_audio_set_voice(CHERRY_PEARLED_ALUMINUM);
    cherry_audio_set_noise(34, 82);
    cherry_audio_set_noise_shape(134, 172);
    render_manual_note(expected);
    assert(!memcmp(from_boot, expected, sizeof from_boot));
    cherry_app_init(76);
    buttons = 1u << B_FX;
    detents[EN_SELECT] = -1;
    detents[EN_K1] = -100;
    ui_input_only();
    render_manual_note(changed);
    assert(cherry_fx_effect == EFFECT_NOISE && cherry_noise[NOISE_MIX] == 0 &&
           memcmp(from_boot, changed, sizeof from_boot));
    cherry_app_init(76);
    detents[EN_PRESET] = 1;
    ui_input_only();
    render_manual_note(changed);
    assert(applied_voice == CHERRY_PEARLED_ALUMINUM && !memcmp(from_boot, changed, sizeof from_boot));
    cherry_app_init(76);
    detents[EN_PRESET] = 1;
    ui_input_only();
    buttons = 1u << B_ARP;
    ui_input_only();
    render_manual_note(from_boot);
    assert(!memcmp(from_boot, expected, sizeof from_boot));
    check_saved_fx_audio();
    detents[EN_SELECT] = 1;
    fail_header = 1;
    buttons = 1u << B_SAVE;
    ui_input_only();
    assert(!strcmp(hint_value, "Write failed"));
    assert(cherry_patch_load(0) && cherry_params.key == 11);
    fail_header = 0;
    detents[EN_SELECT] = 1;
    buttons = 1u << B_SAVE;
    ui_input_only();
    assert(!strcmp(hint_value, "Chimes saved") && cherry_patch_load(0) && cherry_params.key == 0);
    CherryPatch bad = {.magic = CHERRY_PATCH_MAGIC, .version = 10u, .params = cherry_params,
                       .range = {CHERRY_RANGE_AUTO, CHERRY_RANGE_AUTO, 100, 100}};
    bad.params.key = 13u;
    assert(st_save(OBJ_CHERRY, &bad, CHERRY_PATCH_V7_V10_BYTES) == 0);
    assert(!cherry_patch_load(0) && cherry_params.key == 0);
    bad.params.key = 7;
    bad.voice = CHERRY_VOICES;
    assert(st_save(OBJ_CHERRY, &bad, CHERRY_PATCH_V7_V10_BYTES) == 0);
    assert(!cherry_patch_load(0) && applied_voice == CHERRY_PEARLED_ALUMINUM && cherry_params.key == 0);
    bad.voice = 4;
    bad.fx[FX_REVERB_DECAY] = 101;
    assert(st_save(OBJ_CHERRY, &bad, CHERRY_PATCH_V7_V10_BYTES) == 0);
    assert(!cherry_patch_load(0) && applied_voice == CHERRY_PEARLED_ALUMINUM && cherry_params.key == 0);
    bad.fx[FX_REVERB_DECAY] = 55;
    bad.fx[FX_WIDTH] = 103;
    assert(st_save(OBJ_CHERRY, &bad, CHERRY_PATCH_V7_V10_BYTES) == 0);
    assert(!cherry_patch_load(0) && applied_voice == CHERRY_PEARLED_ALUMINUM && cherry_params.key == 0);

    bad.fx[FX_WIDTH] = 75;
    bad.noise[NOISE_TONE] = 103;
    assert(st_save(OBJ_CHERRY, &bad, CHERRY_PATCH_V7_V10_BYTES) == 0);
    assert(!cherry_patch_load(0) && !memcmp(cherry_noise, wanted_noise, NOISE_CONTROL_COUNT));
    bad.noise[NOISE_TONE] = 17;
    bad.noise[NOISE_DECAY] = 201;
    assert(st_save(OBJ_CHERRY, &bad, CHERRY_PATCH_V7_V10_BYTES) == 0);
    assert(!cherry_patch_load(0) && !memcmp(cherry_noise, wanted_noise, NOISE_CONTROL_COUNT));
    bad.version = 9u;
    bad.noise[NOISE_DECAY] = 101;
    assert(st_save(OBJ_CHERRY, &bad, CHERRY_PATCH_V7_V10_BYTES) == 0);
    assert(!cherry_patch_load(0) && !memcmp(cherry_noise, wanted_noise, NOISE_CONTROL_COUNT));
    /* Every attack/decay position saved by v9, including odd positions. */
    for (unsigned pos = 0; pos <= 100u; ++pos) {
        bad.noise[NOISE_ATTACK] = (uint8_t)pos;
        bad.noise[NOISE_DECAY] = (uint8_t)pos;
        assert(st_save(OBJ_CHERRY, &bad, CHERRY_PATCH_V7_V10_BYTES) == 0);
        assert(cherry_patch_load(0));
        assert(cherry_noise[NOISE_ATTACK] == pos && cherry_noise[NOISE_DECAY] == pos);
        assert(cherry_audio_noise_attack_ms(pos) == 1u + (99u * pos * pos + 5000u) / 10000u);
        assert(cherry_audio_noise_decay_ms(pos) == 12u + (438u * pos * pos + 5000u) / 10000u);
    }
    uint8_t routed_blossom[] = {'C','H','R','Y',8, 9,3,77,61,33,100,1, 4, 21,65,12,32,41,75,42,75, 48,79,24,63, 26,71,39,0,0,0,0};
    const uint8_t routing_migration[] = {26,71,39,CHERRY_NOISE_DECAY_DEFAULT};
    for (unsigned route = 0; route < 2; ++route) {
        routed_blossom[28] = (uint8_t)route;
        assert(st_save(OBJ_CHERRY, routed_blossom, sizeof routed_blossom) == 0);
        cherry_app_init(77);
        buttons = 1u << B_ARP; ui_input_only();
        assert(applied_voice == CHERRY_PEARLED_ALUMINUM && !memcmp(cherry_noise, routing_migration, NOISE_CONTROL_COUNT));
    }
    const uint8_t shaped_blossom[] = {'C','H','R','Y',7, 9,3,77,61,33,100,1, 4, 21,65,12,32,41,75,42,75, 48,79,24,63, 26,71,39,84,1,0,0};
    assert(st_save(OBJ_CHERRY, shaped_blossom, sizeof shaped_blossom) == 0);
    cherry_app_init(77);
    buttons = 1u << B_ARP; ui_input_only();
    const uint8_t migrated_shape[] = {26,71,39,84};
    assert(applied_voice == CHERRY_PEARLED_ALUMINUM && !memcmp(cherry_noise, migrated_shape, NOISE_CONTROL_COUNT));
    const uint8_t noise_blossom[] = {'C','H','R','Y',6, 9,3,77,61,33,100,1, 4, 21,65,12,32,41,75,42,75, 48,79,24,63, 26,71,0};
    assert(st_save(OBJ_CHERRY, noise_blossom, sizeof noise_blossom) == 0);
    cherry_app_init(77);
    assert(applied_voice == CHERRY_PEARLED_ALUMINUM);
    buttons = 1u << B_ARP; ui_input_only();
    const uint8_t migrated_noise[] = {26,71,CHERRY_NOISE_ATTACK_DEFAULT,CHERRY_NOISE_DECAY_DEFAULT};
    assert(applied_voice == CHERRY_PEARLED_ALUMINUM && !memcmp(cherry_noise, migrated_noise, NOISE_CONTROL_COUNT));
    const uint8_t range_blossom[] = {'C','H','R','Y',5, 9,3,77,61,33,100,1, 4, 21,65,12,32,41,75,42,75, 48,79,24,63, 0,0,0};
    assert(st_save(OBJ_CHERRY, range_blossom, sizeof range_blossom) == 0);
    cherry_app_init(77);
    assert(applied_voice == CHERRY_PEARLED_ALUMINUM);
    buttons = 1u << B_ARP; ui_input_only();
    assert(applied_voice == CHERRY_PEARLED_ALUMINUM && cherry_range[RANGE_HIGH] == 79 && cherry_range[RANGE_LOW_WEIGHT] == 24);
    assert(!memcmp(cherry_noise, cherry_noise_defaults, NOISE_CONTROL_COUNT));
    const uint8_t details_garden[] = {'C','H','R','Y',4, 9,3,77,61,33,100,1, 4, 21,65,12,32,41,75,42,75, 0,0,0};
    const uint8_t restored_fx[] = {21,65,12,32,41,75,42,75};
    assert(st_save(OBJ_CHERRY, details_garden, sizeof details_garden) == 0);
    cherry_app_init(77);
    assert(applied_voice == CHERRY_PEARLED_ALUMINUM);
    buttons = 1u << B_ARP; ui_input_only();
    assert(applied_voice == CHERRY_PEARLED_ALUMINUM && !memcmp(cherry_fx_values, restored_fx, FX_CONTROL_COUNT));
    assert(!memcmp(cherry_noise, cherry_noise_defaults, NOISE_CONTROL_COUNT));
    assert(!memcmp(cherry_range, cherry_range_defaults, RANGE_CONTROLS));
    const uint8_t old_fx_garden[] = {'C','H','R','Y',3, 9,3,77,61,33,100,1, 4, 21,65,12,32, 0,0,0};
    assert(st_save(OBJ_CHERRY, old_fx_garden, sizeof old_fx_garden) == 0);
    cherry_app_init(77);
    assert(applied_voice == CHERRY_PEARLED_ALUMINUM);
    buttons = 1u << B_ARP; ui_input_only();
    assert(applied_voice == CHERRY_PEARLED_ALUMINUM && !memcmp(cherry_fx_values, restored_fx, FX_CONTROL_COUNT));
    assert(!memcmp(cherry_noise, cherry_noise_defaults, NOISE_CONTROL_COUNT));
    assert(!memcmp(cherry_range, cherry_range_defaults, RANGE_CONTROLS));
    const uint8_t voice_garden[] = {'C','H','R','Y',2, 9,3,77,61,33,100,1, 4,0,0,0};
    assert(st_save(OBJ_CHERRY, voice_garden, sizeof voice_garden) == 0);
    cherry_app_init(77);
    assert(applied_voice == CHERRY_PEARLED_ALUMINUM);
    buttons = 1u << B_ARP; ui_input_only();
    assert(applied_voice == CHERRY_PEARLED_ALUMINUM && !memcmp(cherry_fx_values, cherry_fx_defaults, FX_CONTROL_COUNT));
    assert(!memcmp(cherry_noise, cherry_noise_defaults, NOISE_CONTROL_COUNT));
    assert(!memcmp(cherry_range, cherry_range_defaults, RANGE_CONTROLS));
    /* This is the exact 12-byte layout shipped with the single-voice firmware. */
    const uint8_t old_garden[] = {'C','H','R','Y',1, 9,3,77,61,33,100,1};
    assert(st_save(OBJ_CHERRY, old_garden, sizeof old_garden) == 0);
    cherry_app_init(77);
    assert(applied_voice == CHERRY_PEARLED_ALUMINUM);
    buttons = 1u << B_ARP; ui_input_only();
    const CherryParams restored = {9,3,77,61,33,100,1};
    assert(!memcmp(&cherry_params, &restored, sizeof restored) && applied_voice == CHERRY_PEARLED_ALUMINUM && !wind_memory);
    assert(!memcmp(cherry_noise, cherry_noise_defaults, NOISE_CONTROL_COUNT));
    assert(!memcmp(cherry_fx_values, cherry_fx_defaults, FX_CONTROL_COUNT));
    assert(!memcmp(cherry_range, cherry_range_defaults, RANGE_CONTROLS));
    check_zone_lights();
    check_wind_through_panel_edits();
    check_global_page();
    check_velocity_ceiling();
    check_chord_algorithms();
    check_chord_register();
    check_octave_buttons();
    check_saved_instrument();
    check_wind_memory_panel();

    /* An old hint stays expired through the millisecond clock wrap. */
    wall_ms = UINT32_MAX - 400u;
    cherry_show_tuning();
    ui_frame();
    int count = overlays;
    wall_ms += 1600u;
    ui_frame();
    assert(overlays == count);
    wall_ms = UINT32_MAX - 390u;
    ui_frame();
    assert(overlays == count);
    keys = buttons = 1u;
    detents[EN_SELECT] = 3;
    midi = 0x7f369009u;
    ui_discard_input();
    assert(!keys && !buttons && !detents[EN_SELECT] && !midi);
    puts("Panel controls, saved patch, manual strikes, status and LEDs passed.");
}
