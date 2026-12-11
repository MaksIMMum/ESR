/**
 * games_main.cpp - ESR Arcade on the ESP32-S3 (ST7789 240x320 + two joysticks).
 *
 * Build & flash:   pio run -e games -t upload -t monitor
 *
 * Renders every game at 160x160 through esr.h and upscales it to 240x240
 * (nearest neighbour, done inside the async SPI DMA present), centered on the
 * panel. The panel is used in landscape (320x240) by default; see GAME_ROTATION. Left stick + button = player 1, right stick + button =
 * player 2 (the single-player drone game uses both sticks).
 * Hold both buttons for ~1 s to return to the menu.
 */
#include <math.h>
#include <stdio.h>
#include <string.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_heap_caps.h"
#include "esp_timer.h"

#include "esr/esr.h"
#include "game.h"
#include "joystick.h"
#include "st7789.h"

// Screen orientation, in clockwise quarter turns of the image:
//   0 = portrait 240x320, 1 = landscape 320x240 (90 deg),
//   2 = portrait upside down, 3 = landscape the other way (270 deg).
// The joysticks are rotated by the same amount, so "push right" always moves
// right on screen. If the picture is upside down for how you hold the board,
// use 3 instead of 1.
#ifndef GAME_ROTATION
#define GAME_ROTATION 1
#endif

// Upscaled frame size; it is centered on the panel at startup (s_out_x/s_out_y).
#define OUT_W 240
#define OUT_H 240
static int s_out_x = 0;
static int s_out_y = 0;

// The ADC reports +Y when a stick is pushed down (towards the player); the
// games expect +Y = up. Flip here if your sticks are mounted differently.
#ifndef GAME_INVERT_Y
#define GAME_INVERT_Y 1
#endif

// 1 = run the on-device benchmark at boot (pio run -e games_bench).
#ifndef GAMES_BENCHMARK
#define GAMES_BENCHMARK 0
#endif

static void* alloc_fast(size_t bytes, const char** where) {
    void* p = heap_caps_malloc(bytes, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    *where = "SRAM";
    if (!p) {
        p = heap_caps_malloc(bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        *where = "PSRAM";
    }
    return p;
}

static void read_input(game_input_t* in) {
    joystick_state_t js;
    memset(&js, 0, sizeof(js));
    joystick_poll(&js);
    const float ys = GAME_INVERT_Y ? -1.0f : 1.0f;
    in->p[0].x = js.lx;
    in->p[0].y = js.ly * ys;
    in->p[0].down = js.l_down;
    in->p[1].x = js.rx;
    in->p[1].y = js.ry * ys;
    in->p[1].down = js.r_down;
}

/** Async: converts + scales into a DMA buffer and returns; the SPI transfer
 *  overlaps the next frame. Blocks only while the previous frame is still
 *  on the wire (240x240 RGB565 at 80 MHz SPI = ~11.5 ms -> ~85 FPS ceiling). */
static void present(const uint8_t* fb) {
    st7789_draw_rgb888_scaled(s_out_x, s_out_y, OUT_W, OUT_H, GAME_W, GAME_H, fb);
}

#if GAMES_BENCHMARK
/* On-device benchmark: plays every game with a scripted "bot" for a few
 * seconds and prints real FPS / timings, then continues as normal.
 *   pio run -e games_bench -t upload -t monitor                          */
static uint32_t s_rng = 0x1234567u;
static float frand(void) {
    s_rng ^= s_rng << 13;
    s_rng ^= s_rng >> 17;
    s_rng ^= s_rng << 5;
    return (float)(s_rng & 0xFFFF) / 65535.0f;
}

static void bot_input(game_id_t id, game_input_t* in, float* hold, float dt) {
    for (int k = 0; k < 2; ++k) {
        hold[k] -= dt;
        if (hold[k] <= 0.0f) {
            hold[k] = 0.2f + 0.6f * frand();
            const float a = frand() * 6.2831853f;
            in->p[k].x = cosf(a);
            in->p[k].y = sinf(a);
        }
        in->p[k].down = (k == 0) && frand() < 0.06f;
    }
    if (id == GAME_MENU) { // only scroll the menu; a button would start a game
        in->p[0].down = false;
        in->p[0].x = in->p[1].x = 0.0f;
    }
    if (id == GAME_DRONE) in->p[1].y = 0.9f; // keep flying forward
}

static void run_benchmark(const uint8_t* fb) {
    const game_id_t ids[] = {GAME_MENU, GAME_SUMO, GAME_TANKS, GAME_HOCKEY, GAME_DRONE};
    const float seconds = 10.0f;
    printf("\n=== ESR Arcade benchmark: %.0f s per game, %dx%d -> %dx%d ===\n", (double)seconds,
           GAME_W, GAME_H, OUT_W, OUT_H);
    printf("%-13s | %6s | %15s | %10s | %9s\n", "game", "FPS", "game ms avg/max", "present ms",
           "tris avg");
    for (game_id_t id : ids) {
        games_start(id, true);
        game_input_t in = {};
        float hold[2] = {0, 0};
        int64_t game_us = 0, present_us = 0, worst_us = 0;
        double tris = 0;
        int frames = 0;
        const int64_t begin = esp_timer_get_time();
        int64_t last = begin, yield_us = begin;
        while (esp_timer_get_time() - begin < (int64_t)(seconds * 1e6f)) {
            const int64_t now = esp_timer_get_time();
            const float dt = (float)(now - last) * 1e-6f;
            last = now;
            bot_input(id, &in, hold, dt);
            const int64_t t0 = esp_timer_get_time();
            games_frame(&in, dt);
            const int64_t t1 = esp_timer_get_time();
            present(fb);
            const int64_t t2 = esp_timer_get_time();
            if (frames > 10) { // skip warm-up (first frames build meshes, fill caches)
                game_us += t1 - t0;
                present_us += t2 - t1;
                if (t1 - t0 > worst_us) worst_us = t1 - t0;
                game_status_t st;
                games_status(&st);
                tris += st.triangles;
            }
            ++frames;
            if (now - yield_us >= 250000) {
                vTaskDelay(1);
                yield_us = now;
            }
        }
        const int n = frames > 11 ? frames - 11 : 1;
        const float secs = (float)(esp_timer_get_time() - begin) * 1e-6f;
        printf("%-13s | %6.1f | %6.1f / %6.1f | %10.1f | %9.0f\n", games_name(id),
               (double)(frames / secs), (double)(game_us / 1000.0 / n),
               (double)(worst_us / 1000.0), (double)(present_us / 1000.0 / n), tris / n);
        if (esr_get_error() != ESR_OK) printf("  (ESR error during %s)\n", games_name(id));
    }
    printf("present ms ~= time blocked on the SPI link (%d MHz).\n\n", ST7789_SPI_CLOCK_HZ / 1000000);
    games_start(GAME_MENU, false);
}
#endif

// The default main task stack (3.5 KB) is too small for comfort, so the game
// loop runs in its own task with a larger stack.
#define GAME_TASK_STACK (16 * 1024)

static void game_task(void*);

extern "C" void app_main(void) {
    printf("\n=== ESR Arcade (ESP32-S3) ===\n");
    xTaskCreatePinnedToCore(game_task, "esr_games", GAME_TASK_STACK, NULL, 5, NULL, 1);
}

static void game_task(void*) {

    if (st7789_init() != ESP_OK) printf("WARNING: ST7789 init failed\n");
    st7789_set_rotation(GAME_ROTATION);
    // Center the frame on the panel in the chosen orientation
    // (landscape 320x240: x = 40, y = 0; portrait 240x320: x = 0, y = 40).
    s_out_x = (st7789_width() - OUT_W) / 2;
    s_out_y = (st7789_height() - OUT_H) / 2;
    st7789_fill_color(0x0000); // clear the side bars once; frames only cover the center

    // Keep the sticks untouched at power-on: their resting centers are sampled here.
    if (joystick_init() != ESP_OK) printf("WARNING: joystick init failed (check wiring)\n");
    joystick_set_rotation(GAME_ROTATION);

    // Color + depth buffers first, so they get the fast internal SRAM.
    const char *fb_where, *db_where;
    uint8_t* fb = (uint8_t*)alloc_fast((size_t)GAME_W * GAME_H * 3, &fb_where);
    uint16_t* db = (uint16_t*)alloc_fast((size_t)GAME_W * GAME_H * sizeof(uint16_t), &db_where);
    if (!fb || !db) {
        printf("FATAL: out of memory for %dx%d buffers\n", GAME_W, GAME_H);
        vTaskDelete(NULL);
    }
    printf("Render %dx%d -> %dx%d at (%d,%d) on %dx%d panel, rotation %d deg | color: %s, depth: %s\n",
           GAME_W, GAME_H, OUT_W, OUT_H, s_out_x, s_out_y, st7789_width(), st7789_height(),
           GAME_ROTATION * 90, fb_where, db_where);

    const esr_config_t cfg = {fb, db, GAME_W, GAME_H};
    if (esr_init(&cfg) != ESR_OK || !games_init(fb)) {
        printf("FATAL: ESR / games init failed\n");
        vTaskDelete(NULL);
    }
    printf("Free internal heap: %u KB, PSRAM: %u KB\n",
           (unsigned)(heap_caps_get_free_size(MALLOC_CAP_INTERNAL) / 1024),
           (unsigned)(heap_caps_get_free_size(MALLOC_CAP_SPIRAM) / 1024));

#if GAMES_BENCHMARK
    run_benchmark(fb);
#endif

    int64_t last_us = esp_timer_get_time();
    int64_t stats_us = last_us, yield_us = last_us;
    uint32_t frames = 0;
    int64_t game_us_acc = 0, present_us_acc = 0;

    while (true) {
        const int64_t now = esp_timer_get_time();
        const float dt = (float)(now - last_us) * 1e-6f;
        last_us = now;

        game_input_t in;
        read_input(&in);

        const int64_t t0 = esp_timer_get_time();
        games_frame(&in, dt);
        const int64_t t1 = esp_timer_get_time();
        const esr_result_t err = esr_get_error();
        if (err != ESR_OK) printf("ESR error: %s\n", esr_result_string(err));
        present(fb);
        const int64_t t2 = esp_timer_get_time();
        game_us_acc += t1 - t0;
        present_us_acc += t2 - t1;

        ++frames;
        if (now - stats_us >= 2000000) {
            const float secs = (float)(now - stats_us) * 1e-6f;
            game_status_t st;
            games_status(&st);
            printf("[%s] %.1f FPS | game %.1f ms | present %.1f ms | %u tris, %u px\n",
                   games_name(st.id), (double)(frames / secs),
                   (double)(game_us_acc / 1000.0f / frames),
                   (double)(present_us_acc / 1000.0f / frames), (unsigned)st.triangles,
                   (unsigned)st.pixels);
            frames = 0;
            game_us_acc = present_us_acc = 0;
            stats_us = now;
        }
        // Let the idle task run now and then (task watchdog). Not every frame:
        // with the default 100 Hz tick vTaskDelay(1) can sleep up to 10 ms.
        // The present call also blocks on the SPI DMA, which yields as well.
        if (now - yield_us >= 250000) {
            vTaskDelay(1);
            yield_us = now;
        }
    }
}
