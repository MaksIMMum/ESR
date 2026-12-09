/**
 * menu.cpp - game selection screen with a rotating 3D preview of each game.
 *
 *   Either stick up/down : choose a game
 *   Either stick left/right : 2 PLAYERS <-> VS CPU (two-player games)
 *   Either button : play
 */
#include "engine.h"

#include <stdio.h>

static const game_id_t ITEMS[] = {GAME_SUMO, GAME_TANKS, GAME_HOCKEY, GAME_DRONE, GAME_REACTOR};
static constexpr int ITEM_COUNT = (int)(sizeof(ITEMS) / sizeof(ITEMS[0]));

static const char* const TAGLINES[] = {
    "PUSH THE RIVAL OFF THE RING",
    "BOUNCE SHELLS, FIRST TO 5",
    "AIR HOCKEY, FIRST TO 5",
    "FLY THROUGH ALL 8 GATES",
    "FIND THE KEY AND GET OUT",
};

/** One-player games have no 2P / VS CPU choice. */
static bool solo(game_id_t id) { return id == GAME_DRONE || id == GAME_REACTOR; }

static int   s_sel = 0;
static bool  s_cpu[ITEM_COUNT] = {};
static float s_nav_timer = 0.0f;
static float s_mode_timer = 0.0f;
static float s_spin = 0.0f;
static float s_time = 0.0f;

static Mesh s_turntable, s_tank, s_mallet_a, s_mallet_b, s_puck, s_sentry, s_gun;
static DroneMeshes s_drone;

static void menu_enter(bool) {
    MeshBuilder b;
    b.cylinder(0, 0, 1.8f, -0.25f, 0.0f, 20, Rgb{0.25f, 0.27f, 0.35f}, Rgb{0.32f, 0.35f, 0.45f});
    s_turntable = b.finish();
    s_tank = build_tank_mesh(P2_RGB);
    s_mallet_a = build_mallet_mesh(P1_RGB);
    s_mallet_b = build_mallet_mesh(P2_RGB);
    b.cylinder(0, 0, 0.32f, 0.0f, 0.12f, 14, Rgb{0.1f, 0.1f, 0.1f}, Rgb{1.0f, 0.85f, 0.2f});
    s_puck = b.finish();
    s_drone = build_drone_meshes();
    s_sentry = build_sentry_mesh(Rgb{0.90f, 0.45f, 0.10f});
    s_gun = build_bolt_gun_mesh();
    s_nav_timer = 0.3f; // ignore the stick for a moment after returning
    s_spin = 0.0f;      // (selection and 2P / CPU choices are remembered)
    s_time = 0.0f;
}

static void menu_update(const Input& in, float dt) {
    s_time += dt;
    s_spin = wrap_pi(s_spin + dt * 0.9f);
    s_nav_timer -= dt;
    s_mode_timer -= dt;

    float sy = in.p[0].y, sx = in.p[0].x;
    if (fabsf(in.p[1].y) > fabsf(sy)) sy = in.p[1].y;
    if (fabsf(in.p[1].x) > fabsf(sx)) sx = in.p[1].x;

    if (fabsf(sy) > 0.5f) {
        if (s_nav_timer <= 0.0f) {
            s_sel = (s_sel + (sy < 0.0f ? 1 : ITEM_COUNT - 1)) % ITEM_COUNT;
            s_nav_timer = 0.22f;
        }
    } else if (s_nav_timer > 0.0f && s_nav_timer < 0.25f) {
        s_nav_timer = 0.0f; // released: next push moves immediately
    }

    const bool two_p = !solo(ITEMS[s_sel]);
    if (two_p && fabsf(sx) > 0.6f) {
        if (s_mode_timer <= 0.0f) {
            s_cpu[s_sel] = !s_cpu[s_sel];
            s_mode_timer = 0.35f;
        }
    } else {
        s_mode_timer = 0.0f;
    }

    if (in.p[0].pressed || in.p[1].pressed) games_switch(ITEMS[s_sel], s_cpu[s_sel]);
}

static void menu_render(void) {
    SceneStyle st = {};
    st.sky = Rgb{0.06f, 0.07f, 0.13f};
    st.sun_x = -0.5f; st.sun_y = 0.9f; st.sun_z = 0.6f;
    st.diffuse = 0.8f; st.ambient = 0.3f;
    st.interp = ESR_INTERP_FLAT;
    scene_begin(st);
    cam_set(v3(0, 2.6f, 5.2f), v3(0, -0.6f, 0), 50.0f, 0.5f, 30.0f);

    draw(s_turntable, xform_y(v3(0, 0, 0), s_spin, 1.0f));
    const float bob = 0.05f * sinf(s_time * 3.0f);
    switch (ITEMS[s_sel]) {
        case GAME_SUMO:
            draw(ASSET_CAR, xform_y(v3(0, 0.3f + bob, 0), s_spin, 1.15f));
            break;
        case GAME_TANKS:
            draw(s_tank, xform_y(v3(0, bob, 0), s_spin, 1.2f));
            break;
        case GAME_HOCKEY:
            draw(s_mallet_a, xform_y(v3(-0.9f, 0, 0), 0, 1.0f));
            draw(s_mallet_b, xform_y(v3(0.9f, 0, 0), 0, 1.0f));
            draw(s_puck, xform_y(v3(0.6f * sinf(s_time * 2.5f), 0, 0.3f), 0, 1.0f));
            break;
        case GAME_REACTOR:
            draw(s_sentry, xform_y(v3(-0.45f, 0.75f + 2.0f * bob, 0), s_spin, 1.5f));
            draw(s_gun, xform(v3(0.85f, 0.5f, 0.3f), s_spin + 0.8f, -0.2f, 0, v3(4.0f, 4.0f, 4.0f)));
            break;
        default:
            draw_drone(s_drone, xform(v3(0, 0.6f + 2.0f * bob, 0), s_spin, 0.0f, 0.15f * sinf(s_time),
                                      v3(1.4f, 1.4f, 1.4f)), s_time * 20.0f);
            break;
    }

    hud_text_center(GAME_W / 2, 4, "ESR ARCADE", C_YELLOW, 2);
    hud_text_center(GAME_W / 2, 22, TAGLINES[s_sel], C_GRAY, 1);

    const int y0 = 82, row_h = 12;
    hud_shade(0, y0 - 3, GAME_W, ITEM_COUNT * row_h + 4, 120);
    for (int k = 0; k < ITEM_COUNT; ++k) {
        const int y = y0 + k * row_h;
        const bool sel = (k == s_sel);
        if (sel) hud_rect(0, y - 2, GAME_W, row_h - 1, Rgb8{40, 60, 110});
        hud_text(6, y, sel ? ">" : " ", C_YELLOW, 1);
        hud_text(14, y, games_name(ITEMS[k]), sel ? C_WHITE : C_GRAY, 1);
        const char* tag = solo(ITEMS[k]) ? "1P" : (s_cpu[k] ? "VS CPU" : "2P");
        const Rgb8 tc = solo(ITEMS[k]) ? C_GREEN : (s_cpu[k] ? C_P2 : C_YELLOW);
        hud_text(GAME_W - 6 - hud_text_width(tag, 1), y, tag, tc, 1);
    }

    const bool two_p = !solo(ITEMS[s_sel]);
    hud_text_center(GAME_W / 2, 148, two_p ? "<> MODE   BUTTON: PLAY" : "BUTTON: PLAY", C_GRAY, 1);
}

const GameDef GAME_DEF_MENU = {"MENU", false, menu_enter, menu_update, menu_render, nullptr};
