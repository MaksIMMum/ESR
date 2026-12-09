/**
 * games_main.cpp - ESR Arcade on the ESP32-S3 (ST7789 240x320 + two joysticks).
 *
 * Build & flash:   pio run -e games -t upload -t monitor
 *
 * Renders every game at 160x160 through esr.h and upscales it to 240x240
 * (nearest neighbour, done inside the async SPI DMA present), centered on the
 * portrait panel. Left stick + button = player 1, right stick + button =
 * player 2 (the single-player drone game uses both sticks).
 * Hold both buttons for ~1 s to return to the menu.
 *
 * Two-core rendering: the game task (core 1) runs the game logic and records
 * the frame, then both cores draw it at once, each its own block of rows
 * (the split moves every frame so both finish together). Output is identical
 * to single-core rendering. Set GAMES_CORES=1 to use one core.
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

// Panel placement of the upscaled frame (240x240, vertically centered).
#define OUT_W 240
#define OUT_H 240
#define OUT_X 0
#define OUT_Y ((320 - OUT_H) / 2)

// The ADC reports +Y when a stick is pushed down (towards the player); the
// games expect +Y = up. Flip here if your sticks are mounted differently.
#ifndef GAME_INVERT_Y
#define GAME_INVERT_Y 1
#endif

// Cores used for rendering (1 or 2) and the row layout (GAMES_SPLIT_AUTO =
// one balanced block per core; or a stripe height in rows).
#ifndef GAMES_CORES
#define GAMES_CORES 2
#endif
#ifndef GAMES_STRIPE
#define GAMES_STRIPE GAMES_SPLIT_AUTO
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
 *  on the wire (240x240 RGB565 at 40 MHz SPI = ~23 ms -> ~43 FPS ceiling). */
// The games render straight into RGB565 (the panel's format): 51 KB instead of
// 77 KB for the color buffer, and presenting is a byte swap, not a conversion.
static void present(const uint16_t* fb) {
    st7789_draw_rgb565_scaled(OUT_X, OUT_Y, OUT_W, OUT_H, GAME_W, GAME_H, fb);
}

/* ------------------------------------------------------------------ */
/* Two-core rendering                                                   */
/* ------------------------------------------------------------------ */

static TaskHandle_t s_game_task = NULL;
static TaskHandle_t s_render_task = NULL;
static int          s_cores = 1;

// Core 0: waits for a recorded frame, draws worker 1's rows, reports back.
static void render_task(void*) {
    for (;;) {
        ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
        games_frame_render(1);
        xTaskNotifyGive(s_game_task);
    }
}

#define RENDER_TASK_STACK (12 * 1024)

/** Use 1 or 2 cores from the next frame on. */
static bool set_cores(int cores, const esr_config_t* cfg) {
    if (cores > 1 && !s_render_task) {
        if (xTaskCreatePinnedToCore(render_task, "esr_render", RENDER_TASK_STACK, NULL, 5,
                                    &s_render_task, 0) != pdPASS) {
            printf("WARNING: no render task, using one core\n");
            cores = 1;
        }
    }
    if (!games_set_workers(cores, GAMES_STRIPE, cfg, ESR_FORMAT_RGB565)) {
        printf("WARNING: games_set_workers(%d) failed, using one core\n", cores);
        games_set_workers(1, 0, cfg, ESR_FORMAT_RGB565);
        cores = 1;
    }
    s_cores = cores;
    return cores > 1;
}

/** Game logic + record on this core, then both cores draw their rows. */
static void frame(const game_input_t* in, float dt) {
    if (s_cores <= 1) {
        games_frame(in, dt);
        return;
    }
    games_frame_begin(in, dt);
    xTaskNotifyGive(s_render_task);         // core 0: worker 1
    games_frame_render(0);                  // core 1: worker 0
    ulTaskNotifyTake(pdTRUE, portMAX_DELAY); // wait for core 0
    games_frame_end();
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
    if (id == GAME_REACTOR) {                // walk around and keep firing
        in->p[0].y = fabsf(in->p[0].y);
        in->p[1].down = frand() < 0.5f;
    }
}

static void run_benchmark(const uint16_t* fb, const esr_config_t* cfg) {
    const game_id_t ids[] = {GAME_MENU, GAME_SUMO, GAME_TANKS, GAME_HOCKEY, GAME_DRONE, GAME_REACTOR};
    const float seconds = 8.0f;
    printf("\n=== ESR Arcade benchmark: %.0f s per game and core count, %dx%d -> %dx%d ===\n",
           (double)seconds, GAME_W, GAME_H, OUT_W, OUT_H);
    printf("%-13s %5s | %6s | %15s | %10s | %9s | %5s\n", "game", "cores", "FPS", "game ms avg/max",
           "present ms", "tris avg", "split");
    for (game_id_t id : ids)
    for (int cores = 1; cores <= GAMES_CORES; ++cores) {
        set_cores(cores, cfg);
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
            frame(&in, dt);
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
        game_status_t st;
        games_status(&st);
        printf("%-13s %5d | %6.1f | %6.1f / %6.1f | %10.1f | %9.0f | %5d\n", games_name(id), cores,
               (double)(frames / secs), (double)(game_us / 1000.0 / n),
               (double)(worst_us / 1000.0), (double)(present_us / 1000.0 / n), tris / n,
               st.split_row);
        if (esr_get_error() != ESR_OK || st.esr_error != 0)
            printf("  (ESR error during %s)\n", games_name(id));
    }
    printf("game ms = logic + rendering; present ms ~= time blocked on the SPI link\n"
           "(FPS is capped near 1000/23 ms). split = first row drawn by core 0.\n\n");
    set_cores(GAMES_CORES, cfg);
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
    s_game_task = xTaskGetCurrentTaskHandle();

    if (st7789_init() != ESP_OK) printf("WARNING: ST7789 init failed\n");
    st7789_fill_color(0x0000);
    if (joystick_init() != ESP_OK) printf("WARNING: joystick init failed (check wiring)\n");

    // Color + depth buffers first, so they get the fast internal SRAM.
    const char *fb_where, *db_where;
    uint16_t* fb = (uint16_t*)alloc_fast((size_t)GAME_W * GAME_H * sizeof(uint16_t), &fb_where);
    uint16_t* db = (uint16_t*)alloc_fast((size_t)GAME_W * GAME_H * sizeof(uint16_t), &db_where);
    if (!fb || !db) {
        printf("FATAL: out of memory for %dx%d buffers\n", GAME_W, GAME_H);
        vTaskDelete(NULL);
    }
    printf("Render %dx%d -> %dx%d | color: %s, depth: %s\n", GAME_W, GAME_H, OUT_W, OUT_H, fb_where,
           db_where);

    const esr_config_t cfg = {(uint8_t*)fb, db, GAME_W, GAME_H};
    if (esr_init_ex(&cfg, ESR_FORMAT_RGB565) != ESR_OK || !games_init((uint8_t*)fb, ESR_FORMAT_RGB565)) {
        printf("FATAL: ESR / games init failed\n");
        vTaskDelete(NULL);
    }
    printf("Free internal heap: %u KB, PSRAM: %u KB\n",
           (unsigned)(heap_caps_get_free_size(MALLOC_CAP_INTERNAL) / 1024),
           (unsigned)(heap_caps_get_free_size(MALLOC_CAP_SPIRAM) / 1024));

    if (set_cores(GAMES_CORES, &cfg)) printf("Rendering on 2 cores\n");

#if GAMES_BENCHMARK
    run_benchmark(fb, &cfg);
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
        frame(&in, dt);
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
