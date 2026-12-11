/**
 * sumo.cpp - BUMPER SUMO (2 players or vs CPU).
 *
 * Two cars on a floating ring that slowly shrinks. Push the rival into the
 * water. First to win 3 rounds takes the match.
 *
 *   Stick  : drive in that direction (screen relative)
 *   Button : dash (short heavy boost, 1.6 s cooldown)
 */
#include "engine.h"

#include <stdio.h>

namespace {

constexpr int   WIN_ROUNDS = 3;
constexpr float R_START = 5.0f, R_MIN = 2.7f, SHRINK_DELAY = 12.0f, SHRINK_RATE = 0.09f;
constexpr float CAR_SCALE = 1.0f, CAR_RADIUS = 0.85f;
constexpr float ACCEL = 10.0f, DRAG = 1.7f, TURN_RATE = 7.0f;
constexpr float DASH_IMPULSE = 7.5f, DASH_TIME = 0.35f, DASH_COOLDOWN = 1.6f;

enum class Phase { Countdown, Play, RoundOver, MatchOver };

struct Car {
    esr_vec3_t pos, vel;
    float      yaw, dash_cd, dash_t, tilt;
    bool       falling;
};

struct State {
    bool  vs_cpu;
    Car   car[2];
    int   score[2];
    Phase phase;
    float timer;      // countdown / round-over timer
    float play_time;  // seconds since GO (drives the shrinking)
    float radius;
    int   round_winner; // -1 = draw
    float cpu_think;
    Pad   cpu_pad;
    Mesh  platform, pillar, car_mesh[2], spark, splash;
};

State S;

void reset_round() {
    for (int k = 0; k < 2; ++k) {
        Car& c = S.car[k];
        c.pos = v3(k == 0 ? -2.2f : 2.2f, 0, 0.0f);
        c.vel = v3(0, 0, 0);
        c.yaw = (k == 0) ? PI * 0.5f : -PI * 0.5f; // face each other
        c.dash_cd = 0.5f;
        c.dash_t = 0.0f;
        c.tilt = 0.0f;
        c.falling = false;
    }
    S.phase = Phase::Countdown;
    S.timer = 3.0f;
    S.play_time = 0.0f;
    S.radius = R_START;
    S.cpu_think = 0.0f;
    S.cpu_pad = Pad{};
}

void sumo_enter(bool vs_cpu) {
    S = State{};
    S.vs_cpu = vs_cpu;

    MeshBuilder b;
    // Unit-radius platform, scaled by the current ring radius each frame.
    b.cylinder(0, 0, 1.0f, -0.45f, 0.0f, 28, Rgb{0.42f, 0.36f, 0.30f}, Rgb{0.86f, 0.80f, 0.66f});
    for (int k = 0; k < 28; ++k) { // red / white rim tiles
        const float a0 = TAU * (float)k / 28.0f, a1 = TAU * (float)(k + 1) / 28.0f;
        const float ri = 0.9f, ro = 1.0f, y = 0.01f;
        b.quad(v3(ri * cosf(a0), y, ri * sinf(a0)), v3(ro * cosf(a0), y, ro * sinf(a0)),
               v3(ro * cosf(a1), y, ro * sinf(a1)), v3(ri * cosf(a1), y, ri * sinf(a1)),
               (k & 1) ? Rgb{0.95f, 0.95f, 0.95f} : Rgb{0.85f, 0.15f, 0.12f}, v3(0, 1, 0));
    }
    b.box(v3(-0.44f, 0.01f, 0), v3(0.06f, 0.01f, 0.5f), P1_RGB); // start lines
    b.box(v3(0.44f, 0.01f, 0), v3(0.06f, 0.01f, 0.5f), P2_RGB);
    S.platform = b.finish();

    b.cylinder(0, 0, 1.2f, -9.0f, -0.4f, 10, Rgb{0.30f, 0.27f, 0.25f}, Rgb{0.3f, 0.27f, 0.25f});
    S.pillar = b.finish();

    S.car_mesh[0] = ASSET_CAR; // the asset is already red
    S.car_mesh[1] = mesh_repaint_red(ASSET_CAR, P2_RGB);

    b.box(v3(0, 0, 0), v3(1, 1, 1), Rgb{1.0f, 0.85f, 0.3f});
    S.spark = b.finish();
    b.box(v3(0, 0, 0), v3(1, 1, 1), Rgb{0.75f, 0.9f, 1.0f});
    S.splash = b.finish();

    reset_round();
}

void cpu_control(float dt) {
    S.cpu_think -= dt;
    if (S.cpu_think > 0.0f) return; // reaction time
    S.cpu_think = 0.12f;

    const Car& me = S.car[1];
    const Car& op = S.car[0];
    Pad& p = S.cpu_pad;

    // Aim for the spot between the rival and the centre, then charge through.
    const float od = sqrtf(op.pos.x * op.pos.x + op.pos.z * op.pos.z) + 1e-3f;
    float tx = op.pos.x - op.pos.x / od * 1.3f;
    float tz = op.pos.z - op.pos.z / od * 1.3f;
    const float dx_op = op.pos.x - me.pos.x, dz_op = op.pos.z - me.pos.z;
    const float dist = sqrtf(dx_op * dx_op + dz_op * dz_op);
    if (dist < 2.6f) { tx = op.pos.x; tz = op.pos.z; }

    float dx = tx - me.pos.x, dz = tz - me.pos.z;
    const float l = sqrtf(dx * dx + dz * dz) + 1e-3f;
    dx /= l; dz /= l;

    // Stay away from the edge.
    const float md = sqrtf(me.pos.x * me.pos.x + me.pos.z * me.pos.z);
    const float danger = clampf((md - S.radius * 0.62f) / (S.radius * 0.38f), 0.0f, 1.0f);
    if (md > 1e-3f) {
        dx -= me.pos.x / md * danger * 2.2f;
        dz -= me.pos.z / md * danger * 2.2f;
    }
    stick_towards(p, dx, dz, 1.0f);

    const float fx = sinf(me.yaw), fz = cosf(me.yaw);
    const float facing = (dx_op * fx + dz_op * fz) / (dist + 1e-3f);
    p.pressed = (dist < 3.0f && facing > 0.85f && me.dash_cd <= 0.0f && danger < 0.6f &&
                 (rng_u32() % 3) == 0);
}

void drive(Car& c, const Pad& p, float dt) {
    const float mag = pad_mag(p);
    if (mag > 0.1f) {
        const float dir = atan2f(p.x, -p.y); // stick up = away from camera = -Z
        c.yaw = turn_towards(c.yaw, dir, TURN_RATE * dt);
        c.vel.x += sinf(dir) * ACCEL * mag * dt;
        c.vel.z += cosf(dir) * ACCEL * mag * dt;
    }
    if (p.pressed && c.dash_cd <= 0.0f) {
        c.vel.x += sinf(c.yaw) * DASH_IMPULSE;
        c.vel.z += cosf(c.yaw) * DASH_IMPULSE;
        c.dash_t = DASH_TIME;
        c.dash_cd = DASH_COOLDOWN;
    }
}

void integrate(Car& c, float dt) {
    c.dash_cd = maxf(0.0f, c.dash_cd - dt);
    c.dash_t = maxf(0.0f, c.dash_t - dt);
    const float drag = c.falling ? 0.2f : DRAG;
    c.vel.x -= c.vel.x * drag * dt;
    c.vel.z -= c.vel.z * drag * dt;
    if (c.falling) {
        c.vel.y -= 20.0f * dt;
        c.tilt += dt * 3.0f;
    }
    c.pos = v3_add(c.pos, v3_scale(c.vel, dt));
    if (!c.falling) {
        const float d = sqrtf(c.pos.x * c.pos.x + c.pos.z * c.pos.z);
        if (d > S.radius + 0.15f) {
            c.falling = true;
            c.vel.y = 1.5f;
        }
    }
}

void collide(float dt) {
    Car& a = S.car[0];
    Car& b = S.car[1];
    if (a.falling != b.falling) return;
    const float dx = b.pos.x - a.pos.x, dz = b.pos.z - a.pos.z;
    const float d = sqrtf(dx * dx + dz * dz);
    if (d >= 2.0f * CAR_RADIUS || d < 1e-4f) return;
    const float nx = dx / d, nz = dz / d;
    const float ma = a.dash_t > 0.0f ? 2.5f : 1.0f;
    const float mb = b.dash_t > 0.0f ? 2.5f : 1.0f;
    // Separate.
    const float push = (2.0f * CAR_RADIUS - d);
    a.pos.x -= nx * push * mb / (ma + mb);
    a.pos.z -= nz * push * mb / (ma + mb);
    b.pos.x += nx * push * ma / (ma + mb);
    b.pos.z += nz * push * ma / (ma + mb);
    // Bouncy impulse.
    const float vrel = (b.vel.x - a.vel.x) * nx + (b.vel.z - a.vel.z) * nz;
    if (vrel >= 0.0f) return;
    const float j = -(1.0f + 1.15f) * vrel / (1.0f / ma + 1.0f / mb);
    a.vel.x -= j / ma * nx;
    a.vel.z -= j / ma * nz;
    b.vel.x += j / mb * nx;
    b.vel.z += j / mb * nz;
    if (-vrel > 3.0f) {
        fx_burst(v3(a.pos.x + nx * CAR_RADIUS, 0.5f, a.pos.z + nz * CAR_RADIUS), &S.spark,
                 (int)clampf(-vrel * 1.5f, 4, 12), 4.0f, 0.5f, 0.12f);
    }
    (void)dt;
}

void sumo_update(const Input& in, float dt) {
    fx_update(dt);
    switch (S.phase) {
        case Phase::Countdown:
            S.timer -= dt;
            if (S.timer <= 0.0f) S.phase = Phase::Play;
            return;
        case Phase::RoundOver:
            S.timer -= dt;
            for (int k = 0; k < 2; ++k) integrate(S.car[k], dt);
            if (S.timer <= 0.0f) {
                if (S.round_winner >= 0 && S.score[S.round_winner] >= WIN_ROUNDS) {
                    S.phase = Phase::MatchOver;
                } else {
                    reset_round();
                }
            }
            return;
        case Phase::MatchOver:
            if (in.p[0].pressed || in.p[1].pressed) {
                S.score[0] = S.score[1] = 0;
                reset_round();
            }
            return;
        case Phase::Play:
            break;
    }

    S.timer -= dt; // keeps the "GO!" label visible for a moment
    S.play_time += dt;
    if (S.play_time > SHRINK_DELAY) S.radius = maxf(R_MIN, S.radius - SHRINK_RATE * dt);

    Pad p2 = in.p[1];
    if (S.vs_cpu) {
        cpu_control(dt);
        p2 = S.cpu_pad;
        S.cpu_pad.pressed = false;
    }
    if (!S.car[0].falling) drive(S.car[0], in.p[0], dt);
    if (!S.car[1].falling) drive(S.car[1], p2, dt);
    for (int k = 0; k < 2; ++k) integrate(S.car[k], dt);
    collide(dt);

    const bool f0 = S.car[0].falling, f1 = S.car[1].falling;
    if (f0 || f1) {
        S.round_winner = (f0 && f1) ? -1 : (f0 ? 1 : 0);
        if (S.round_winner >= 0) S.score[S.round_winner]++;
        S.phase = Phase::RoundOver;
        S.timer = 2.2f;
        for (int k = 0; k < 2; ++k)
            if (S.car[k].falling)
                fx_burst(v3(S.car[k].pos.x, -0.6f, S.car[k].pos.z), &S.splash, 14, 5.0f, 0.9f,
                         0.18f);
    }
}

void draw_pips(int x, int score, Rgb8 c, int dir) {
    for (int k = 0; k < WIN_ROUNDS; ++k) {
        const int px = x + dir * k * 8;
        hud_rect(px, 14, 6, 6, Rgb8{20, 22, 30});
        if (k < score) hud_rect(px + 1, 15, 4, 4, c);
    }
}

void sumo_render(void) {
    SceneStyle st = {};
    st.sky = Rgb{0.10f, 0.32f, 0.52f}; // the sea below the ring
    st.sun_x = -0.4f; st.sun_y = 0.9f; st.sun_z = 0.5f;
    st.diffuse = 0.8f; st.ambient = 0.3f;
    st.interp = ESR_INTERP_FLAT;
    scene_begin(st);
    cam_set(v3(0, 10.0f, 8.2f), v3(0, -0.4f, 0.5f), 52.0f, 1.0f, 40.0f);

    draw(S.pillar, xform_y(v3(0, 0, 0), 0, 1.0f));
    draw(S.platform, xform(v3(0, 0, 0), 0, 0, 0, v3(S.radius, 1.0f, S.radius)));
    for (int k = 0; k < 2; ++k) {
        const Car& c = S.car[k];
        const float lift = (c.dash_t > 0.0f) ? 0.06f : 0.0f;
        draw(S.car_mesh[k], xform(v3(c.pos.x, 0.26f * CAR_SCALE + c.pos.y + lift, c.pos.z), c.yaw,
                                  c.tilt, c.tilt * 0.6f, v3(CAR_SCALE, CAR_SCALE, CAR_SCALE)));
    }
    fx_draw();

    // Name tags above the cars.
    for (int k = 0; k < 2; ++k) {
        int sx, sy;
        const Car& c = S.car[k];
        if (!c.falling && cam_project(v3(c.pos.x, 1.2f, c.pos.z), &sx, &sy)) {
            const char* tag = k == 0 ? "P1" : (S.vs_cpu ? "CPU" : "P2");
            hud_text_center(sx, sy - 8, tag, k == 0 ? C_P1 : C_P2, 1);
        }
    }

    // Scores + dash meters.
    hud_text(4, 4, "P1", C_P1, 1);
    draw_pips(4, S.score[0], C_P1, 1);
    const char* n2 = S.vs_cpu ? "CPU" : "P2";
    hud_text(GAME_W - 4 - hud_text_width(n2, 1), 4, n2, C_P2, 1);
    draw_pips(GAME_W - 10, S.score[1], C_P2, -1);
    hud_text_center(GAME_W / 2, 4, "SUMO", C_WHITE, 1);
    for (int k = 0; k < 2; ++k) {
        const float f = 1.0f - S.car[k].dash_cd / DASH_COOLDOWN;
        const int x = (k == 0) ? 4 : GAME_W - 44;
        hud_bar(x, GAME_H - 8, 40, 5, f, f >= 1.0f ? C_YELLOW : C_GRAY);
    }

    char buf[24];
    switch (S.phase) {
        case Phase::Countdown:
            hud_countdown(S.timer);
            break;
        case Phase::Play:
            hud_countdown(S.timer);
            if (S.play_time > SHRINK_DELAY && S.radius > R_MIN && fmodf(S.play_time, 1.0f) < 0.6f)
                hud_text_center(GAME_W / 2, GAME_H - 10, "RING SHRINKING", C_YELLOW, 1);
            break;
        case Phase::RoundOver:
            if (S.round_winner < 0) {
                hud_banner("DRAW!", C_WHITE, nullptr);
            } else {
                snprintf(buf, sizeof(buf), "%s SCORES",
                         S.round_winner == 0 ? "P1" : (S.vs_cpu ? "CPU" : "P2"));
                hud_banner(buf, S.round_winner == 0 ? C_P1 : C_P2, nullptr);
            }
            break;
        case Phase::MatchOver:
            snprintf(buf, sizeof(buf), "%s WINS!",
                     S.round_winner == 0 ? "P1" : (S.vs_cpu ? "CPU" : "P2"));
            hud_banner(buf, S.round_winner == 0 ? C_P1 : C_P2, "BUTTON: REMATCH");
            break;
    }
}

void sumo_status(game_status_t* out) {
    out->score[0] = S.score[0];
    out->score[1] = S.score[1];
    out->match_over = (S.phase == Phase::MatchOver);
    out->winner = out->match_over ? S.round_winner : -1;
}

} // namespace

const GameDef GAME_DEF_SUMO = {"BUMPER SUMO", true, sumo_enter, sumo_update, sumo_render,
    sumo_status};
