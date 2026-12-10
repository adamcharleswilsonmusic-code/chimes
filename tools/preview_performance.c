/* SPDX-License-Identifier: GPL-3.0-only */
/* Render synchronized screen frames and stereo audio from the instrument code.
 * The display consumes one snapshot per frame, like the screen on the FM-1. */
#include "../firmware/src/app/cherry_scene.h"
#include "../firmware/src/dsp/cherry_audio.h"
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

enum { FRAMES_PER_SECOND = 25, SAMPLES_PER_FRAME = CHERRY_SAMPLE_RATE / FRAMES_PER_SECOND };
static uint16_t screen[240 * 240];
static int32_t stereo[256 * 2];
static int16_t pcm[256 * 2];

int main(int argc, char **argv)
{
    if (argc < 3 || argc > 6) return 2;
    FILE *audio = fopen(argv[1], "wb");
    const int seconds = atoi(argv[2]);
    if (!audio || seconds < 1 || seconds > 600) return 2;
    CherryParams patch = CHERRY_DEFAULT_PARAMS;
    unsigned voice = argc > 3 ? (unsigned)atoi(argv[3]) : CHERRY_PEARLED_ALUMINUM;
    if (voice >= CHERRY_VOICES) return 2;
    if (argc > 4) {
        int amount = atoi(argv[4]);
        if (amount < 0 || amount > 100) return 2;
        patch.rain = (uint8_t)amount;
    }
    cherry_audio_init(736913u);
    cherry_audio_set_chimes(voice == CHERRY_PEARLED_ALUMINUM ? chime_pearled_degrees : chime_default_degrees);
    cherry_audio_set(&patch);
    cherry_audio_set_voice(voice);
    cherry_audio_set_wind(patch.rain, 40, 50);
    cherry_scene_init();
    /* A preview excerpt starts with the real motion and ringing tails at
     * that point in the deterministic performance. */
    if (argc>5) {
        int start_ms=atoi(argv[5]);
        if (start_ms<0 || start_ms>600000) return 2;
        uint32_t remain=(uint32_t)((uint64_t)start_ms*CHERRY_SAMPLE_RATE/1000u);
        while (remain) {
            unsigned n=remain>256u?256u:remain;
            cherry_audio_render(stereo,n,4096);
            remain-=n;
        }
    }
    for (int frame = 0; frame < seconds * FRAMES_PER_SECOND; ++frame) {
        CherrySnapshot s;
        cherry_audio_snapshot(&s);
        cherry_scene_draw(screen, &s, voice);
        if (fwrite(screen, sizeof(*screen), 240 * 240, stdout) != 240 * 240) return 1;
        for (int remain = SAMPLES_PER_FRAME; remain > 0;) {
            const int block = remain > 256 ? 256 : remain;
            cherry_audio_render(stereo, block, 4096);
            for (int i = 0; i < block * 2; ++i) pcm[i] = (int16_t)(stereo[i] >> 8);
            if (fwrite(pcm, sizeof(*pcm), block * 2, audio) != (size_t)block * 2) return 1;
            remain -= block;
        }
    }
    return fclose(audio) != 0 || fflush(stdout) != 0;
}
