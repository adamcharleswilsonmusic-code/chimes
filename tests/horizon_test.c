/* SPDX-License-Identifier: GPL-3.0-only
 * cc -O2 tests/horizon_test.c -o /tmp/horizon_test && /tmp/horizon_test
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../firmware/src/app/cherry_scene.c"

_Static_assert(WIDTH == 240 && HEIGHT == 240, "Test the native LCD surface");
enum { STEP_MS = 1000, LAYERS = 4 };
static uint16_t frame[WIDTH * HEIGHT];
static int drift[WIDTH];

static void draw_background(uint32_t time)
{
    CherrySnapshot scene = {.now_ms = time};
    cherry_scene_draw(frame, &scene, 0);
    background(); /* Inspect the landscape behind the instrument. */
}

/* Project two points on one fixed horizontal world bearing using the scene's
 * actual camera, then extrapolate its vanishing point in quarter pixels. */
static int far_x(int screen_column)
{
    int x = (screen_column - 119) * 40000 / 550;
    int sine = wave(START_BEARING), cosine = wave(START_BEARING + 16384u);
    int world_x = (x*cosine - 40000*sine) / 16384;
    int world_z = (-x*sine - 40000*cosine) / 16384;
    return 2 * project(2*world_x, 316, 2*world_z).x - project(world_x, 316, world_z).x;
}

static void measure_reference(void)
{
    int before[WIDTH];
    draw_background(0);
    for (int x = 0; x < WIDTH; ++x) before[x] = far_x(x);
    draw_background(STEP_MS);
    for (int x = 0; x < WIDTH; ++x)
        drift[x] = (far_x(x) - before[x] + 2) / 4;
}

static void mark_layers(void)
{
    /* Label the production palettes to read four silhouettes independently,
     * preserving the actual ridge data, sampling and LCD rasterization. */
    for (int y = 0; y < HEIGHT; ++y) {
        for (int d = 0; d < 4; ++d) {
            for (int k = 0; k < LAYERS; ++k) sky[k][y][d] = (uint16_t)k;
            soil[y][d] = LAYERS;
        }
    }
}

static void read_profiles(int height[LAYERS][WIDTH])
{
    for (int x = 0; x < WIDTH; ++x) {
        int y = 75; /* Below the disk, above the highest ridge. */
        for (int k = 0; k < LAYERS; ++k) {
            while (y < HEIGHT && frame[y*WIDTH+x] == k) ++y;
            height[k][x] = y;
        }
    }
}

static void test_ridges(void)
{
    int before[LAYERS][WIDTH], after[LAYERS][WIDTH];
    for (unsigned quadrant = 0; quadrant < 4; ++quadrant) {
        int error[LAYERS] = {0}, stationary[LAYERS] = {0}, samples = 0;
        for (unsigned j = 0; j < 8; ++j) {
            /* The first pair straddles the orbit seam. */
            unsigned t = ORBIT_MS + (8 * quadrant + j) * ORBIT_MS / 32 - STEP_MS / 2;
            draw_background(t);
            read_profiles(before);
            draw_background(t + STEP_MS);
            read_profiles(after);
            for (int x = 0; x < WIDTH; ++x) {
                int next = x + drift[x];
                if ((unsigned)next >= WIDTH) continue;
                for (int k = 0; k < LAYERS; ++k) {
                    error[k] += abs(after[k][next] - before[k][x]);
                    stationary[k] += abs(after[k][x] - before[k][x]);
                }
                ++samples;
            }
        }
        for (int k = 0; k < LAYERS; ++k) {
            /* Subpixel rounding can move the sampled profile by one row. */
            if (error[k] * 6 >= samples || error[k] * 6 >= stationary[k]) {
                fprintf(stderr, "Ridge %d quadrant %u: projected error %d, stationary error %d, samples %d\n",
                        k, quadrant, error[k], stationary[k], samples);
                exit(1);
            }
        }
    }
}

static int disk_center(void)
{
    int first = 0, last = WIDTH-1;
    while (first < WIDTH && frame[42*WIDTH+first] == 0) ++first;
    while (last >= 0 && frame[42*WIDTH+last] == 0) --last;
    if (first == 0 || last == WIDTH-1 || first > last) return -1;
    return (first + last) / 2;
}

static void test_moon(void)
{
    enum { FRAMES = ORBIT_MS / (STEP_MS/2) };
    int center[FRAMES], pairs = 0, entrances = 0;
    int min_center = WIDTH, max_center = -1;
    for (int i = 0; i < FRAMES; ++i) {
        draw_background(i * (STEP_MS/2));
        center[i] = disk_center();
    }
    for (int i = 0; i < FRAMES; ++i) {
        int x = center[i], next = center[(i+2) % FRAMES];
        if (x < 0) continue;
        if (center[(i+FRAMES-1) % FRAMES] < 0) ++entrances;
        if (x < min_center) min_center = x;
        if (x > max_center) max_center = x;
        if (next < 0) continue;
        if (abs((next - x) - drift[x]) > 2) {
            fprintf(stderr, "Moon at %d ms: moved %d px, fixed world bearing moved %d px\n",
                    i * (STEP_MS/2), next-x, drift[x]);
            exit(1);
        }
        ++pairs;
    }
    if (entrances != 1 || pairs < 8 || min_center >= 40 || max_center <= 200) {
        fputs("Moon must cross the full panel once per orbit.\n", stderr);
        exit(1);
    }
}

int main(void)
{
    static uint16_t opening[WIDTH * HEIGHT];
    cherry_scene_init();
    mark_layers();
    measure_reference();
    test_ridges();
    test_moon();
    draw_background(0);
    memcpy(opening, frame, sizeof opening);
    draw_background(ORBIT_MS-1);
    int changed = 0;
    for (int i = 75*WIDTH; i < WIDTH*HEIGHT; ++i) changed += frame[i] != opening[i];
    if (changed > WIDTH/3) {
        fprintf(stderr, "Landscape jumps at the seam (%d pixels in one millisecond).\n", changed);
        return 1;
    }
    draw_background(ORBIT_MS);
    if (memcmp(opening, frame, sizeof opening)) {
        fputs("Background differs after a full orbit.\n", stderr);
        return 1;
    }
    printf("All four landscape layers and the moon follow the projected world bearing (%d px/s at center) through a full orbit.\n", drift[119]);
    return 0;
}
