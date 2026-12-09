/**
 * games.cpp - game table, input edge detection, switching and the global
 * "hold both buttons to return to the menu" gesture.
 */
#include "engine.h"

#include <stdio.h>

#include <chrono>

static const GameDef* const GAMES[GAME_COUNT] = {
    &GAME_DEF_MENU, &GAME_DEF_SUMO, &GAME_DEF_TANKS, &GAME_DEF_HOCKEY, &GAME_DEF_DRONE,
    &GAME_DEF_REACTOR,
};

static game_id_t s_current = GAME_MENU;
static bool      s_prev_down[2] = {false, false};
static float     s_exit_hold = 0.0f;
static bool      s_switch_pending = false;
static game_id_t s_switch_id = GAME_MENU;
static bool      s_switch_cpu = false;
static bool      s_ready = false;
static DrawStats s_last_stats = {0, 0, 0, 0};

static int      s_workers = 1;
static int      s_stripe = 8; // GAMES_SPLIT_AUTO (0): one balanced block per worker
static uint32_t s_worker_px[GAMES_MAX_WORKERS];
static float    s_worker_ms[GAMES_MAX_WORKERS];
static float    s_bound[GAMES_MAX_WORKERS + 1]; // auto split: worker k owns [bound[k], bound[k+1])
static int      s_last_error = 0;

static constexpr int MIN_BLOCK_ROWS = 8;

static int bound_row(int k) { return (int)(s_bound[k] + 0.5f); }

static void reset_split(void) {
    for (int k = 0; k <= s_workers; ++k) s_bound[k] = (float)(GAME_H * k) / (float)s_workers;
}

/**
 * Move the block boundaries so the workers take equally long: a slower
 * worker gives rows to its faster neighbour. Proportional step, damped.
 */
static void balance_split(void) {
    for (int k = 1; k < s_workers; ++k) {
        const float a = s_worker_ms[k - 1], b = s_worker_ms[k];
        if (a + b <= 0.0f) continue;
        const float span = s_bound[k + 1] - s_bound[k - 1];
        float x = s_bound[k] + 0.35f * (b - a) / (a + b) * span;
        const float lo = s_bound[k - 1] + MIN_BLOCK_ROWS, hi = s_bound[k + 1] - MIN_BLOCK_ROWS;
        s_bound[k] = x < lo ? lo : (x > hi ? hi : x);
    }
}

static constexpr float EXIT_HOLD_SECONDS = 1.2f;

static void enter(game_id_t id, bool vs_cpu) {
    s_current = id;
    mesh_pool_reset();
    fx_reset();
    rng_seed(0xC0FFEEu + (uint32_t)id * 7919u);
    s_exit_hold = 0.0f;
    GAMES[id]->enter(vs_cpu);
    printf("[games] -> %s%s\n", GAMES[id]->name,
           (GAMES[id]->two_player && vs_cpu) ? " (vs CPU)" : "");
}

extern "C" bool games_init(uint8_t* color_buffer, esr_pixel_format_t format) {
    hud_set_target(color_buffer, format == ESR_FORMAT_RGB565);
    if (!mesh_pool_init()) return false;
    s_ready = true;
    enter(GAME_MENU, false);
    return true;
}

extern "C" void games_start(game_id_t id, bool vs_cpu) {
    if (!s_ready || id < 0 || id >= GAME_COUNT) return;
    enter(id, vs_cpu);
}

void games_switch(game_id_t id, bool vs_cpu) {
    s_switch_pending = true;
    s_switch_id = id;
    s_switch_cpu = vs_cpu;
}

extern "C" void games_status(game_status_t* out) {
    if (!out) return;
    *out = game_status_t{};
    out->id = s_current;
    out->winner = -1;
    if (s_ready && GAMES[s_current]->status) GAMES[s_current]->status(out);
    out->triangles = s_last_stats.triangles;
    out->pixels = s_last_stats.pixels;
    out->draw_calls = s_last_stats.calls;
    out->workers = s_workers;
    out->esr_error = s_last_error;
    out->split_row = s_workers > 1 && s_stripe == GAMES_SPLIT_AUTO ? bound_row(1) : 0;
}

extern "C" bool games_set_workers(int workers, int stripe_rows, const esr_config_t* cfg,
                                  esr_pixel_format_t format) {
    if (workers < 1 || workers > GAMES_MAX_WORKERS || workers > ESR_MAX_CONTEXTS) return false;
    if (workers > 1 && (stripe_rows < 0 || !cfg)) return false;
    for (int k = 1; k < workers; ++k) {
        esr_make_current(k);
        const esr_result_t r = esr_init_ex(cfg, format);
        esr_make_current(0);
        if (r != ESR_OK) return false;
    }
    s_workers = workers;
    s_stripe = workers > 1 ? stripe_rows : GAME_H;
    reset_split();
    // Context 0 also draws single-core frames: drop any rows limit left from a
    // previous multi-core setting (games_frame_render sets it per frame).
    esr_make_current(0);
    esr_set_row_bands(0, 1, 0);
    esr_set_row_range(0, GAME_H);
    return true;
}

extern "C" game_id_t games_current(void) { return s_current; }

extern "C" const char* games_name(game_id_t id) {
    return (id >= 0 && id < GAME_COUNT) ? GAMES[id]->name : "?";
}

extern "C" void games_frame_begin(const game_input_t* raw, float dt) {
    if (!s_ready) return;
    dt = clampf(dt, 0.0f, 0.05f); // avoid physics explosions after a hiccup

    Input in;
    for (int k = 0; k < 2; ++k) {
        const game_stick_t& s = raw->p[k];
        in.p[k].x = clampf(s.x, -1.0f, 1.0f);
        in.p[k].y = clampf(s.y, -1.0f, 1.0f);
        in.p[k].down = s.down;
        in.p[k].pressed = s.down && !s_prev_down[k];
        s_prev_down[k] = s.down;
    }

    // Hold both buttons to leave any game.
    if (s_current != GAME_MENU && in.p[0].down && in.p[1].down) {
        s_exit_hold += dt;
        if (s_exit_hold >= EXIT_HOLD_SECONDS) games_switch(GAME_MENU, false);
    } else {
        s_exit_hold = 0.0f;
    }

    const GameDef* g = GAMES[s_current];
    g->update(in, dt);
    if (s_switch_pending) {
        s_switch_pending = false;
        enter(s_switch_id, s_switch_cpu);
        g = GAMES[s_current];
    }
    g_draw_stats = DrawStats{0, 0, 0, 0};
    for (int k = 0; k < GAMES_MAX_WORKERS; ++k) s_worker_px[k] = 0;
    const bool multi = s_workers > 1;
    if (multi) rec_begin(); // record now, the workers draw it in games_frame_render()
    g->render();

    if (s_exit_hold > 0.15f) {
        hud_shade(20, 140, 120, 16, 80);
        hud_text_center(GAME_W / 2, 142, "MENU", C_WHITE, 1);
        hud_bar(24, 151, 112, 4, s_exit_hold / EXIT_HOLD_SECONDS, C_YELLOW);
    }
    if (multi) rec_end();
    s_last_stats = g_draw_stats;
}

extern "C" void games_frame_render(int worker) {
    if (!s_ready || s_workers <= 1 || worker < 0 || worker >= s_workers) return;
    const auto t0 = std::chrono::steady_clock::now();
    esr_make_current(worker);
    if (s_stripe == GAMES_SPLIT_AUTO) {
        const int lo = bound_row(worker), hi = bound_row(worker + 1);
        esr_set_row_bands(0, 1, 0);
        esr_set_row_range(lo, hi);
        s_worker_px[worker] = rec_replay(lo, hi, 0, 1, 0);
    } else {
        esr_set_row_range(0, GAME_H);
        esr_set_row_bands(s_stripe, s_workers, worker);
        s_worker_px[worker] = rec_replay(0, GAME_H, s_stripe, s_workers, worker);
    }
    esr_make_current(0);
    s_worker_ms[worker] = std::chrono::duration<float, std::milli>(
                              std::chrono::steady_clock::now() - t0).count();
}

extern "C" void games_frame_end(void) {
    if (!s_ready) return;
    // Context 0 keeps its error for the caller's esr_get_error(); the other
    // workers replay the same commands, so their errors are reported here.
    s_last_error = 0;
    for (int k = s_workers - 1; k >= 1; --k) {
        esr_make_current(k);
        const esr_result_t e = esr_get_error();
        if (e != ESR_OK) s_last_error = (int)e;
    }
    esr_make_current(0);
    if (s_workers > 1) {
        s_last_stats.pixels = 0;
        for (int k = 0; k < s_workers; ++k) s_last_stats.pixels += s_worker_px[k];
        if (rec_dropped() != 0 && s_last_error == 0) s_last_error = (int)ESR_ERROR_INVALID_STATE;
        if (s_stripe == GAMES_SPLIT_AUTO) balance_split();
    }
}

extern "C" void games_frame(const game_input_t* in, float dt) {
    games_frame_begin(in, dt);
    for (int k = 0; k < s_workers; ++k) games_frame_render(k);
    games_frame_end();
}
