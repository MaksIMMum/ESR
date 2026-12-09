/**
 * games.cpp - game table, input edge detection, switching and the global
 * "hold both buttons to return to the menu" gesture.
 */
#include "engine.h"

#include <stdio.h>

static const GameDef* const GAMES[GAME_COUNT] = {
    &GAME_DEF_MENU, &GAME_DEF_SUMO, &GAME_DEF_TANKS, &GAME_DEF_HOCKEY, &GAME_DEF_DRONE,
};

static game_id_t s_current = GAME_MENU;
static bool      s_prev_down[2] = {false, false};
static float     s_exit_hold = 0.0f;
static bool      s_switch_pending = false;
static game_id_t s_switch_id = GAME_MENU;
static bool      s_switch_cpu = false;
static bool      s_ready = false;
static DrawStats s_last_stats = {0, 0, 0};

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

extern "C" bool games_init(uint8_t* color_buffer) {
    hud_set_target(color_buffer);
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
}

extern "C" game_id_t games_current(void) { return s_current; }

extern "C" const char* games_name(game_id_t id) {
    return (id >= 0 && id < GAME_COUNT) ? GAMES[id]->name : "?";
}

extern "C" void games_frame(const game_input_t* raw, float dt) {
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
    g_draw_stats = DrawStats{0, 0, 0};
    g->render();
    s_last_stats = g_draw_stats;

    if (s_exit_hold > 0.15f) {
        hud_shade(20, 140, 120, 16, 80);
        hud_text_center(GAME_W / 2, 142, "MENU", C_WHITE, 1);
        hud_bar(24, 151, 112, 4, s_exit_hold / EXIT_HOLD_SECONDS, C_YELLOW);
    }
}
