/* SPDX-License-Identifier: GPL-3.0-only
 * Boot, audio ISR and main loop adapted from Felucca's main.c / audio.c, Copyright (C) 2026
 * Leo Kuroshita (@kurogedelic), Hugelton Instruments. */
/* FM-1 boot, LCD, USB and stereo audio. The main loop polls input between
 * display updates. TIMER5 handles key scanning and USB. */
extern uint32_t _data_start[], _data_end[], _data_load[], _bss_start[], _bss_end[];
extern uint32_t _pool_start[], _pool_end[], _rt_start[], _rt_end[], _rt_load[];

/* --------------------------------------------------------------- audio --- */
/* The FM-1 renders 256-frame halves at 44.1 kHz. */
#define HALF_FRAMES 256u                    /* I2S half buffer: 5.8 ms at 44.1 kHz */
#define HALF_WORDS (HALF_FRAMES * 2u)
#define FS CHERRY_SAMPLE_RATE
#if FELUCCA_UAC
_Static_assert(HALF_FRAMES == UA_HALF, "USB and I2S render blocks must match");
#endif
static int32_t abuf[2u * HALF_WORDS] __attribute__((aligned(4)));

#define DBG_MAGIC 0x44424731u                       /* "DBG1": read with `fm1t memr` */
struct om_dbg {
    uint32_t magic, halves, max_us, nested, in_audio, late, timer_irqs, ui_frames;
    uint32_t last_us, cpu_q8, boots, stage;
    uint32_t crash_seen;                            /* the crash count already reported at a boot */
} om_dbg __attribute__((section(".noinit")));
static uint8_t safe_mode;                           /* two failed boots: no audio, USB on (safe_main) */

/* Read-only audio timing snapshot for a hardware playback test. */
static void loom_reply_audio_timing(void)
{
    const volatile struct om_dbg *timing = &om_dbg;
    uint8_t reply[20];
    ota_wr32(reply, timing->halves);
    ota_wr32(reply + 4, timing->max_us);
    ota_wr32(reply + 8, timing->late);
    ota_wr32(reply + 12, timing->ui_frames);
    ota_wr32(reply + 16, fm1_ms);
    ota_send_msg(0x75, reply, sizeof reply);
}

/* Read only when asked over USB. Do the peak scan in the foreground so audio
 * rendering has no extra per-sample metering cost. */
static void chime_reply_levels(void)
{
    CherrySnapshot s;
    uint8_t reply[32];
    uint32_t peaks[2] = {0, 0}, age = 0xffffffffu;
    const volatile int32_t *dma = abuf;
    cherry_audio_snapshot(&s);
    for (unsigned ch = 0; ch < CHIME_COUNT; ++ch) {
        uint32_t elapsed = s.now_ms - s.hit_ms[ch];
        if (s.hit_strength[ch] && elapsed < age) age = elapsed;
    }
    for (unsigned i = 0; i < HALF_WORDS; ++i) {
        int32_t v = dma[i] >> 8;
        unsigned magnitude = (unsigned)(v < 0 ? -v : v);
        if (magnitude > peaks[i & 1u]) peaks[i & 1u] = magnitude;
    }
    ota_wr32(reply, master_q12);
    ota_wr32(reply + 4, (uint32_t)(int32_t)s.pre_master_sample[0]);
    ota_wr32(reply + 8, (uint32_t)(int32_t)s.pre_master_sample[1]);
    ota_wr32(reply + 12, peaks[0]);
    ota_wr32(reply + 16, peaks[1]);
    ota_wr32(reply + 20, age);
#if FELUCCA_UAC
    ota_wr32(reply + 24, uac.pkts);
    ota_wr32(reply + 28, uac.go);
#else
    ota_wr32(reply + 24, 0);
    ota_wr32(reply + 28, 0);
#endif
    ota_send_msg(0x76, reply, sizeof reply);
}

/* Report what the audio engine actually loaded, including a saved custom
 * tuning. Reading this has no effect on the six ringing notes. */
static void chime_reply_tuning(void)
{
    CherrySnapshot current;
    cherry_audio_snapshot(&current);
    ota_send_msg(0x77, current.chime_notes, CHIME_COUNT);
}

/* Read the tuning fields for troubleshooting an older saved instrument. */
static void chime_reply_preset(void)
{
    CherryPatch stored = {0};
    int bytes = plat_store_load(OBJ_CHERRY, &stored, sizeof stored);
    uint8_t reply[19] = {0};
    if (bytes >= CHERRY_PATCH_V1_BYTES && stored.magic == CHERRY_PATCH_MAGIC) {
        reply[0] = stored.version;
        reply[1] = stored.params.scale;
        reply[2] = stored.params.key;
        reply[3] = stored.chord_root;
        if (bytes >= CHERRY_PATCH_V11_V12_BYTES)
            for (unsigned i = 0; i < CHIME_COUNT; ++i) reply[4+i] = stored.degrees[i];
    }
    reply[10] = cherry_params.scale;
    reply[11] = cherry_params.key;
    reply[12] = chord_root;
    for (unsigned i=0; i<CHIME_COUNT; ++i) reply[13+i] = cherry_branch_pitch(i);
    ota_send_msg(0x78, reply, sizeof reply);
}

static void render_block(int32_t *o)                /* ALNK0: one half, measured */
{
    uint32_t t0 = fm1_ticks(), us, budget = HALF_FRAMES * 1000000u / FS;
    om_dbg.in_audio = 1;
#if FELUCCA_UAC
    uac_render_start();
#endif
    cherry_audio_render(o, HALF_FRAMES, master_q12);
#if FELUCCA_UAC
    uac_tap(o, HALF_FRAMES);
#endif
    us = (fm1_ticks() - t0) / FM1_TICKS_PER_US;
    om_dbg.cpu_q8 = (om_dbg.cpu_q8 * 15u + (us * 256u) / budget) / 16u;
    audio_cpu_pct = (om_dbg.cpu_q8 * 100u) >> 8;
    om_dbg.halves++;
    om_dbg.last_us = us;
    if (us > om_dbg.max_us)
        om_dbg.max_us = us;
    om_dbg.in_audio = 0;
}

void fm1_alnk0_irq(void)                            /* via isr_alnk0 (hal/fm1_isr.S) */
{
    uint8_t p = fm1_audio_pending();
    fm1_audio_ack_aux(p);
    if (p & FM1_AUDIO_HALF) {
        uint32_t half = fm1_audio_free_half();
        render_block(&abuf[half * HALF_WORDS]);
        fm1_audio_ack_half();
        if (fm1_audio_free_half() != half) {
            om_dbg.late++;                         /* the DMA moved on while we rendered */
            audio_xruns++;
        }
    }
}
extern void isr_alnk0(void);

static void audio_init(void)
{
    uint32_t i;
    for (i = 0; i < 2u * HALF_WORDS; i++)
        abuf[i] = 0;
    fm1_audio_init(abuf, HALF_WORDS, isr_alnk0, 3);
}

static void audio_silence(void)                     /* IRQs off (flash erase): the DMA would loop stale audio */
{
    uint32_t i;
    for (i = 0; i < sizeof abuf / sizeof abuf[0]; i++)
        abuf[i] = 0;
}

/* ------------------------------------------------------------ timer --- */
static uint8_t usb_due;
void fm1_timer5_irq(void)
{
    static uint32_t sub;
    fm1_timer5_ack();
    om_dbg.timer_irqs++;
    if (om_dbg.in_audio)
        om_dbg.nested++;
    fm1_input_tick();
    /* 2 kHz: all USB SIE traffic lives here. This ISR now nests into the audio render (so the key
     * matrix keeps its rhythm, below); USB shares the MIDI queues with the audio ISR, so a poll that
     * falls inside the render waits for the first tick outside it, as it did before the nesting. */
    if (sub % 5u == 0u) {
        usb_due = 1;
#if FELUCCA_UAC
        /* the USB audio stream cannot wait for the render (one packet per 1 ms frame, a render takes
         * up to ~11.6 ms): it runs nested too. It touches only EP4 (INDEX is set on every access) and
         * the consumer side of its ring, and usb_poll never runs nested, so the two never interleave */
        if (om_dbg.in_audio)
            uac_service();
#endif
    }
    if (usb_due && !om_dbg.in_audio) {
        usb_due = 0;
        usb_poll();
#if OM_TRS
        uart_midi_poll();                           /* the TRS jack: same context, same queue */
#endif
    }
    if (++sub == 10u)
        sub = 0;
    {
        static uint32_t last, acc;
        uint32_t now = fm1_ticks();
        acc += now - last;
        last = now;
        while (acc >= 1000u * FM1_TICKS_PER_US) {
            acc -= 1000u * FM1_TICKS_PER_US;
            fm1_ms++;
        }
    }
}
extern void isr_timer5(void);

/* ------------------------------------------------------------- boot --- */
#define BOOTGUARD_MAGIC 0x42475244u
struct bootguard_s bootguard __attribute__((section(".noinit")));   /* declared in main.c (ota_commit) */

static void hexs(char *b, uint32_t v)
{
    uint32_t i;
    for (i = 0; i < 8u; i++)
        b[i] = "0123456789ABCDEF"[(v >> (28u - 4u * i)) & 15u];
    b[8] = 0;
}

static void fm1_fault(const fm1_crash_t *c)
{
    char b[12];
    uint32_t t0;
    fm1_audio_stop();
    lcd_fill(0, 0, 240, 240, RGB(160, 0, 0));
    draw_text_box(0, 8, 240, &FONT_S, "CHIMES CRASH", C_WHITE, 1);
    hexs(b, c->vec);
    draw_text_box(10, 40, 220, &FONT_S, b, C_WHITE, 0);
    hexs(b, c->pc);
    draw_text_box(10, 60, 220, &FONT_S, b, C_WHITE, 0);
    hexs(b, c->emu);
    draw_text_box(10, 84, 220, &FONT_S, b, C_WHITE, 0);
    hexs(b, c->dbg);
    draw_text_box(10, 102, 220, &FONT_S, b, C_WHITE, 0);
    hexs(b, c->rets);
    draw_text_box(10, 120, 220, &FONT_S, b, C_WHITE, 0);
    t0 = fm1_ticks();
    while ((uint32_t)(fm1_ticks() - t0) < 4000u * 1000u * FM1_TICKS_PER_US)
        ;
    fm1_reboot();
}

static void enter_uboot(const char *why)
{
    fm1_audio_stop();
    lcd_fill(0, 0, 240, 240, C_BLACK);
    draw_text_box(0, 110, 240, &FONT_S, why, C_WHITE, 1);
    fm1_delay_ms(20);
    usb_detach();
    fm1_delay_ms(30);
    bootguard.pending = 0;                          /* intentional reset: not a failed boot */
    fm1_enter_uboot();
}

/* Keep the normal MIDI updater reachable if the instrument twice fails to boot. */
static void safe_main(void)
{
    char b[24];
    uint32_t t0, play;
    lcd_fill(0, 0, 240, 240, C_BLACK);
    draw_text_box(0, 18, 240, &FONT_B, "CHIMES SAFE MODE", C_HI, 1);
    draw_text_box(0, 52, 240, &FONT_S, "IT CRASHED TWICE", C_WHITE, 1);
    draw_text_box(0, 72, 240, &FONT_S, "WHILE STARTING.", C_WHITE, 1);
    draw_text_box(0, 102, 240, &FONT_S, "NO SOUND. USB IS ON:", C_WHITE, 1);
    draw_text_box(0, 122, 240, &FONT_S, "REINSTALL FROM THE", C_WHITE, 1);
    draw_text_box(0, 142, 240, &FONT_S, "WEB INSTALLER.", C_WHITE, 1);
    draw_text_box(0, 172, 240, &FONT_S, "PLAY: TRY AGAIN", C_HI, 1);
    if (fm1_crash.magic == FM1_CRASH_MAGIC) {
        b[0] = 'P';
        b[1] = 'C';
        b[2] = ' ';
        hexs(b + 3, fm1_crash.pc);
        draw_text_box(0, 208, 240, &FONT_S, b, C_GRAY, 1);
    }
    fm1_input_init();
    panel_init();
    usb_start();
    fm1_timer5_start(isr_timer5, 1);
    fm1_guard_lock_top();
    fm1_irq_enable_all();
    play = 1u << panel.btn[B_PLAY];
    t0 = fm1_ms;
    for (;;) {
        fm1_wdt_feed();
        usb_retry(fm1_ms);
        if (bootguard.pending && fm1_ms - t0 > 10000u)
            bootguard.pending = 0;                  /* safe mode itself is up: not another failed boot */
        if ((fm1_in.buttons & play) && fm1_ms - t0 > 500u) {
            bootguard.failed = 0;
            bootguard.pending = 0;
            draw_text_box(0, 172, 240, &FONT_S, "STARTING CHIMES", C_HI, 1);
            usb_detach();
            fm1_delay_ms(30);
            fm1_reboot();
        }
        ota_service();
        if (usb.ota_req) {
            usb.ota_req = 0;
            if (flash_ok)
                ota_session();                      /* an install commits and resets; else back here */
        }
        if (usb.uboot_req)
            enter_uboot("UBOOT (USB)");
    }
}

static void splash(void)
{
    lcd_fill(0, 0, 240, 240, C_BLACK);
    draw_text_box(0, (240u-FONT_L.h)/2u, 240, &FONT_L, "CHIMES", RGB(238, 220, 179), 1);
    lcd_sync();
}

static void fm1_main(void)
{
    int32_t knob;
    uint32_t last_frame = 0;
    {
        uint32_t f = irq_save();
        const uint32_t flash_id = FL_FAR(fl_jedec_ram)();
        /* Puya P25Q80 and UC25HQ80 are supported 1 MiB SPI NOR parts. */
        flash_ok = flash_id == 0x856014u || flash_id == 0xB36014u;
        irq_restore(f);
        if (flash_ok)
            ota_boot_cleanup();
    }
    lcd_init();
    palette_set(1);
    splash();
    if (om_dbg.magic != DBG_MAGIC) {
        memset(&om_dbg, 0, sizeof om_dbg);
        om_dbg.magic = DBG_MAGIC;
    }
    om_dbg.in_audio = 0;  /* safe mode never starts audio; a stale flag would defer USB forever */
    if (safe_mode)
        safe_main();                                /* never returns */
    if (fm1_crash.magic == FM1_CRASH_MAGIC && fm1_crash.count != om_dbg.crash_seen) {
        char b[16];                                 /* a crash since the last boot: say so, a moment */
        om_dbg.crash_seen = fm1_crash.count;
        b[0] = 'P';
        b[1] = 'C';
        b[2] = ' ';
        hexs(b + 3, fm1_crash.pc);
        draw_text_box(0, 176, 240, &FONT_S, "RESTARTED AFTER A CRASH", RGB(255, 80, 60), 1);
        draw_text_box(0, 196, 240, &FONT_S, b, C_GRAY, 1);
        fm1_wdt_feed();
        fm1_delay_ms(2500);
        fm1_wdt_feed();
    }
    om_dbg.boots++;
    om_dbg.halves = om_dbg.late = om_dbg.max_us = om_dbg.cpu_q8 = 0;
    fm1_input_init();
    fm1_adc_init();
    panel_init();
    led_pos_init();
    knob = fm1_adc_read(FM1_ADC_MASTER);
    if (knob < 0) knob = 0;
    master_q12 = (uint32_t)(knob * knob) >> 8;
    knob *= 16;
    cherry_app_init(fm1_ticks());
    audio_init();
    usb_start();
#if OM_TRS
    uart_midi_init();                               /* before TIMER5: it read-modify-writes port H too */
#endif
    /* above ALNK0 (3): the key / encoder / LED matrix is scanned one column per tick and must keep
     * its rhythm through a render (X0X's finding: below the audio, turns lost steps and LEDs flickered) */
    fm1_timer5_start(isr_timer5, 4);
    fm1_guard_lock_top();
    fm1_irq_enable_all();
    fm1_delay_ms(30);
    if ((fm1_in.buttons & 3u) == 3u)
        panel_setup();                              /* OCT- + OCT+ held at power-on */
    ui_discard_input();
    ui_say("Chimes", "Pearled Aluminum");
    last_frame = fm1_ms - 34u;

    for (;;) {
        fm1_wdt_feed();
        usb_retry(fm1_ms);
        if (fm1_ms > 30000u && bootguard.pending) {     /* a crash or hang in the first 30 s counts */
            bootguard.pending = 0;
            bootguard.failed = 0;
        }
        {
            int32_t a = fm1_adc_read(FM1_ADC_MASTER);
            if (a >= 0) {
                uint32_t k10;
                knob += (a * 16 - knob) / 8;
                k10 = (uint32_t)(knob / 16);
                master_q12 = (k10 * k10) >> 8;           /* 0 .. ~4096 */
            }
        }
        {   /* OCT- + OCT+ held 5 s: update mode (Felucca's, unchanged) */
            static uint32_t t0, shown;
            uint32_t both = (1u << panel.btn[B_OCTDN]) | (1u << panel.btn[B_OCTUP]);
            if ((fm1_in.buttons & both) != both) {
                if (shown)
                    ui_say("UPDATE MODE", "CANCELLED");
                shown = 0;
                t0 = fm1_ms;
            } else if (fm1_ms - t0 > 2000u && fm1_ms - t0 <= 5000u) {
                uint32_t left = (5000u - (fm1_ms - t0) + 999u) / 1000u;
                if (left != shown) {
                    char d[4] = {(char)('0' + left), '.', '.', 0};
                    ui_say("UPDATE MODE IN", d);
                    shown = left;
                }
            } else if (fm1_ms - t0 > 5000u) {
                enter_uboot("UBOOT");
            }
        }
        ota_service();                              /* M-UPGRADE handshake (other SysEx is dropped) */
        if (usb.ota_req) {
            usb.ota_req = 0;
            if (flash_ok) {
                CherryParams quiet = cherry_params;
                quiet.running = 0;
                cherry_audio_set(&quiet);
                master_q12 = 0;
                ota_session();                      /* returns only if nothing was committed */
                cherry_audio_set(&cherry_params);
            }
            ui_discard_input();
            last_frame = fm1_ms - 34u;
        }
        if (usb.uboot_req)
            enter_uboot("UBOOT (USB)");
#if OM_CDC
        cdc_task();
#endif
        ui_input_only();
        if (fm1_ms - last_frame >= 34u) {
            last_frame = fm1_ms;
            om_dbg.ui_frames++;
            ui_frame();
        }
    }
}

void fm1_cstart(void)
{
    uint32_t *s, *d, p3, src, wdt;
    fm1_time_init();
    fm1_reset_reason();
    p3 = fm1_boot.p3_rst;
    src = fm1_boot.rst_src;
    wdt = fm1_boot.wdt_con;
    fm1_wdt_arm(0x0D);
    if (bootguard.magic != BOOTGUARD_MAGIC) {
        bootguard.magic = BOOTGUARD_MAGIC;
        bootguard.failed = 0;
        bootguard.pending = 0;
    }
    if (bootguard.pending)
        bootguard.failed++;
    bootguard.pending = 1;
    if (bootguard.failed >= 4u) {                   /* safe mode failed too: the chip's own update mode */
        bootguard.failed = 0;
        bootguard.pending = 0;
        fm1_enter_uboot();
    }
    p3 |= (bootguard.failed >= 2u) << 8;            /* two failed boots: safe mode (kept past the .bss clear) */
    fm1_irq_init();
    for (d = _bss_start; d < _bss_end; d++)
        *d = 0;
    for (d = _pool_start; d < _pool_end; d++)
        *d = 0;
    for (s = _data_load, d = _data_start; d < _data_end; s++, d++)
        *d = *s;
    for (s = _rt_load, d = _rt_start; d < _rt_end; s++, d++)
        *d = *s;
    fm1_mailbox_clear();
    fm1_guard_enable(FM1_GUARD_STACK | FM1_GUARD_WRITE | FM1_GUARD_BUS | FM1_GUARD_PC);
    safe_mode = (uint8_t)(p3 >> 8);
    fm1_boot.p3_rst = (uint8_t)p3;
    fm1_boot.rst_src = src;
    fm1_boot.wdt_con = (uint8_t)wdt;
    fm1_main();
    for (;;)
        ;
}
