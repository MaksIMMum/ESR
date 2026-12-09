/**
 * hockey.cpp - HOVER HOCKEY (2 players or vs CPU).
 *
 * Air hockey seen from the side of the table. Player 1 defends the left
 * goal, player 2 the right one. First to 5 goals wins.
 *
 *   Stick  : move your mallet inside your half
 *   Button : power strike (mallet hits harder for a moment, 1 s cooldown)
 */
#include "engine.h"

#include <stdio.h>

namespace {

constexpr int   WIN_SCORE = 5;
constexpr float HX = 5.0f, HZ = 3.0f;      // table half size
constexpr float GOAL_HALF = 1.2f;          // goal mouth half width (z)
constexpr float MALLET_R = 0.5f, PUCK_R = 0.32f;
constexpr float MALLET_SPEED = 7.5f, PUCK_MAX = 15.0f, PUCK_FRICTION = 0.25f;
constexpr float STRIKE_TIME = 0.25f, STRIKE_COOLDOWN = 1.0f;

enum class Phase { Countdown, Play, Goal, MatchOver };

struct Mallet { float x, z, vx, vz, strike_t, strike_cd; };

struct State {
    bool   vs_cpu;
    Mallet m[2];
    float  px, pz, pvx, pvz; // puck
    int    score[2];
    Phase  phase;
    float  timer;
    int    last_scorer, serve_to;
    float  flash;
    Pad    cpu_pad;
    Mesh   table, rails, mallet_mesh[2], puck_mesh, spark;
};

State S;

void place(int serve_to) {
    S.m[0] = Mallet{-HX + 1.2f, 0, 0, 0, 0, 0};
    S.m[1] = Mallet{HX - 1.2f, 0, 0, 0, 0, 0};
    // Puck starts on the side of whoever conceded the last goal.
    S.px = (serve_to == 0) ? -1.6f : (serve_to == 1 ? 1.6f : 0.0f);
    S.pz = 0;
    S.pvx = S.pvz = 0;
}

void reset_match() {
    S.score[0] = S.score[1] = 0;
    S.phase = Phase::Countdown;
    S.timer = 3.0f;
    S.last_scorer = -1;
    place(-1);
    S.pvz = 1.2f; // small nudge so the opening isn't static
    S.pvx = (rng_u32() & 1) ? 1.0f : -1.0f;
}

} // namespace

Mesh build_mallet_mesh(Rgb body) {
    MeshBuilder b;
    const Rgb dark = {body.r * 0.55f, body.g * 0.55f, body.b * 0.55f};
    b.cylinder(0, 0, MALLET_R, 0.0f, 0.2f, 16, dark, body);
    b.cylinder(0, 0, 0.2f, 0.2f, 0.55f, 10, dark, Rgb{0.95f, 0.95f, 0.95f});
    return b.finish();
}

namespace {

void hockey_enter(bool vs_cpu) {
    S = State{};
    S.vs_cpu = vs_cpu;

    MeshBuilder b;
    const Rgb ice_a = {0.86f, 0.92f, 0.98f}, ice_b = {0.80f, 0.88f, 0.96f};
    b.checker(-HX, -HZ, 1.0f, 10, 6, 0.0f, ice_a, ice_b);
    // Decals: centre line, centre circle, goal creases.
    const float y = 0.02f;
    b.quad(v3(-0.05f, y, -HZ), v3(0.05f, y, -HZ), v3(0.05f, y, HZ), v3(-0.05f, y, HZ),
           Rgb{0.85f, 0.25f, 0.25f}, v3(0, 1, 0));
    for (int k = 0; k < 20; ++k) {
        const float a0 = TAU * (float)k / 20.0f, a1 = TAU * (float)(k + 1) / 20.0f;
        const float ri = 1.0f, ro = 1.1f;
        b.quad(v3(ri * cosf(a0), y, ri * sinf(a0)), v3(ro * cosf(a0), y, ro * sinf(a0)),
               v3(ro * cosf(a1), y, ro * sinf(a1)), v3(ri * cosf(a1), y, ri * sinf(a1)),
               Rgb{0.85f, 0.25f, 0.25f}, v3(0, 1, 0));
    }
    for (int side = 0; side < 2; ++side) {
        const float sx = side == 0 ? -1.0f : 1.0f;
        const Rgb c = side == 0 ? Rgb{0.95f, 0.6f, 0.6f} : Rgb{0.6f, 0.75f, 0.98f};
        b.quad(v3(sx * HX, y, -GOAL_HALF), v3(sx * (HX - 0.9f), y, -GOAL_HALF),
               v3(sx * (HX - 0.9f), y, GOAL_HALF), v3(sx * HX, y, GOAL_HALF), c, v3(0, 1, 0));
    }
    // Table body below the surface.
    b.box(v3(0, -0.4f, 0), v3(2 * HX + 0.8f, 0.7f, 2 * HZ + 0.8f), Rgb{0.2f, 0.22f, 0.3f});
    S.table = b.finish();

    const Rgb rail = {0.30f, 0.32f, 0.42f}, rail_top = {0.55f, 0.58f, 0.70f};
    const float rh = 0.35f, rt = 0.4f;
    b.box2(v3(0, rh * 0.5f, -HZ - rt * 0.5f), v3(2 * HX + 2 * rt, rh, rt), rail, rail_top);
    b.box2(v3(0, rh * 0.5f, HZ + rt * 0.5f), v3(2 * HX + 2 * rt, rh, rt), rail, rail_top);
    const float seg = HZ - GOAL_HALF;
    for (int side = 0; side < 2; ++side) {
        const float sx = side == 0 ? -1.0f : 1.0f;
        const float cx = sx * (HX + rt * 0.5f);
        b.box2(v3(cx, rh * 0.5f, -GOAL_HALF - seg * 0.5f), v3(rt, rh, seg), rail, rail_top);
        b.box2(v3(cx, rh * 0.5f, GOAL_HALF + seg * 0.5f), v3(rt, rh, seg), rail, rail_top);
        // Goal box (dark slot behind the mouth), colored by owner.
        const Rgb gc = side == 0 ? Rgb{0.5f, 0.12f, 0.12f} : Rgb{0.12f, 0.2f, 0.5f};
        b.box(v3(sx * (HX + rt + 0.15f), rh * 0.5f, 0), v3(0.3f, rh, 2 * GOAL_HALF + 2 * rt), gc);
    }
    S.rails = b.finish();

    S.mallet_mesh[0] = build_mallet_mesh(P1_RGB);
    S.mallet_mesh[1] = build_mallet_mesh(P2_RGB);
    b.cylinder(0, 0, PUCK_R, 0.0f, 0.12f, 14, Rgb{0.1f, 0.1f, 0.12f}, Rgb{1.0f, 0.82f, 0.15f});
    S.puck_mesh = b.finish();
    b.box(v3(0, 0, 0), v3(1, 1, 1), Rgb{1.0f, 0.85f, 0.3f});
    S.spark = b.finish();

    reset_match();
}

void cpu_control() {
    // The CPU is player 2: defends the +X goal, attacks towards -X.
    Pad& p = S.cpu_pad;
    p = Pad{};
    const Mallet& me = S.m[1];
    float tx, tz;
    const bool puck_mine = S.px > -0.2f;
    if (puck_mine && S.px < me.x - 0.2f) {
        // Puck in front of me: strike it towards the left goal.
        const float gx = -HX - S.px, gz = -S.pz * 0.5f;
        const float gl = sqrtf(gx * gx + gz * gz) + 1e-3f;
        tx = S.px - gx / gl * 0.35f;
        tz = S.pz - gz / gl * 0.35f;
        const float dx = S.px - me.x, dz = S.pz - me.z;
        if (dx * dx + dz * dz < 1.3f * 1.3f && me.strike_cd <= 0.0f) p.pressed = true;
    } else if (puck_mine) {
        // Puck got behind me: get back around it on the goal side.
        tx = minf(S.px + 0.9f, HX - MALLET_R);
        tz = S.pz + (me.z > S.pz ? 0.9f : -0.9f);
    } else {
        // Defend: stay in front of the goal, tracking the puck.
        tx = HX - 1.3f;
        tz = clampf(S.pz * 0.6f, -GOAL_HALF, GOAL_HALF);
    }
    const float dx = tx - me.x, dz = tz - me.z;
    const float d = sqrtf(dx * dx + dz * dz);
    stick_towards(p, dx, dz, clampf(d * 2.0f, 0.0f, 0.85f));
}

void move_mallet(int k, const Pad& p, float dt) {
    Mallet& m = S.m[k];
    m.strike_t = maxf(0.0f, m.strike_t - dt);
    m.strike_cd = maxf(0.0f, m.strike_cd - dt);
    if (p.pressed && m.strike_cd <= 0.0f) {
        m.strike_t = STRIKE_TIME;
        m.strike_cd = STRIKE_COOLDOWN;
    }
    const float sp = MALLET_SPEED * (m.strike_t > 0.0f ? 1.5f : 1.0f);
    m.vx = p.x * sp;
    m.vz = -p.y * sp;
    const float ox = m.x, oz = m.z;
    m.x += m.vx * dt;
    m.z += m.vz * dt;
    const float lo = (k == 0) ? -HX + MALLET_R : MALLET_R * 0.2f;
    const float hi = (k == 0) ? -MALLET_R * 0.2f : HX - MALLET_R;
    m.x = clampf(m.x, lo, hi);
    m.z = clampf(m.z, -HZ + MALLET_R, HZ - MALLET_R);
    if (dt > 0.0f) { // real velocity after clamping (used for the hit)
        m.vx = (m.x - ox) / dt;
        m.vz = (m.z - oz) / dt;
    }
}

void puck_step(float h) {
    S.px += S.pvx * h;
    S.pz += S.pvz * h;
    // Side rails.
    if (S.pz < -HZ + PUCK_R) { S.pz = -HZ + PUCK_R; S.pvz = fabsf(S.pvz) * 0.9f; }
    if (S.pz > HZ - PUCK_R)  { S.pz = HZ - PUCK_R;  S.pvz = -fabsf(S.pvz) * 0.9f; }
    // End rails, except the goal mouth.
    const bool in_mouth = fabsf(S.pz) < GOAL_HALF - PUCK_R * 0.3f;
    if (!in_mouth) {
        if (S.px < -HX + PUCK_R) { S.px = -HX + PUCK_R; S.pvx = fabsf(S.pvx) * 0.9f; }
        if (S.px > HX - PUCK_R)  { S.px = HX - PUCK_R;  S.pvx = -fabsf(S.pvx) * 0.9f; }
    }
    // Mallets.
    for (int k = 0; k < 2; ++k) {
        const Mallet& m = S.m[k];
        const float dx = S.px - m.x, dz = S.pz - m.z;
        const float d = sqrtf(dx * dx + dz * dz);
        if (d >= MALLET_R + PUCK_R || d < 1e-4f) continue;
        const float nx = dx / d, nz = dz / d;
        S.px = m.x + nx * (MALLET_R + PUCK_R);
        S.pz = m.z + nz * (MALLET_R + PUCK_R);
        const float rvx = S.pvx - m.vx, rvz = S.pvz - m.vz;
        const float vn = rvx * nx + rvz * nz;
        if (vn < 0.0f) {
            const float e = (m.strike_t > 0.0f) ? 1.6f : 0.9f;
            S.pvx -= (1.0f + e) * vn * nx;
            S.pvz -= (1.0f + e) * vn * nz;
            if (-vn > 6.0f) fx_burst(v3(S.px - nx * PUCK_R, 0.2f, S.pz - nz * PUCK_R), &S.spark, 5,
                                     2.5f, 0.3f, 0.08f);
        }
    }
    const float sp = sqrtf(S.pvx * S.pvx + S.pvz * S.pvz);
    if (sp > PUCK_MAX) { S.pvx *= PUCK_MAX / sp; S.pvz *= PUCK_MAX / sp; }
}

void hockey_update(const Input& in, float dt) {
    fx_update(dt);
    S.flash = maxf(0.0f, S.flash - dt);
    switch (S.phase) {
        case Phase::Countdown:
            S.timer -= dt;
            if (S.timer <= 0.0f) S.phase = Phase::Play;
            break;
        case Phase::Goal:
            S.timer -= dt;
            if (S.timer <= 0.0f) {
                if (S.score[S.last_scorer] >= WIN_SCORE) {
                    S.phase = Phase::MatchOver;
                } else {
                    place(S.serve_to);
                    S.phase = Phase::Countdown;
                    S.timer = 1.5f;
                }
            }
            return;
        case Phase::MatchOver:
            if (in.p[0].pressed || in.p[1].pressed) reset_match();
            return;
        case Phase::Play:
            S.timer -= dt;
            break;
    }

    Pad pads[2] = {in.p[0], in.p[1]};
    if (S.vs_cpu) {
        cpu_control();
        pads[1] = S.cpu_pad;
    }
    // Players can position themselves during the countdown; the puck waits.
    for (int k = 0; k < 2; ++k) move_mallet(k, pads[k], dt);
    if (S.phase != Phase::Play) return;

    const float fr = 1.0f - PUCK_FRICTION * dt;
    S.pvx *= fr;
    S.pvz *= fr;
    for (int sub = 0; sub < 4; ++sub) puck_step(dt * 0.25f);

    if (S.px < -HX - PUCK_R || S.px > HX + PUCK_R) {
        const int scorer = (S.px > 0.0f) ? 0 : 1;
        S.score[scorer]++;
        S.last_scorer = scorer;
        S.serve_to = 1 - scorer;
        S.phase = Phase::Goal;
        S.timer = 1.6f;
        S.flash = 0.6f;
        fx_burst(v3(clampf(S.px, -HX, HX), 0.3f, S.pz), &S.spark, 16, 5.0f, 0.8f, 0.12f);
    }
}

void hockey_render(void) {
    SceneStyle st = {};
    st.sky = Rgb{0.08f, 0.08f, 0.12f};
    st.sun_x = 0.3f; st.sun_y = 1.0f; st.sun_z = 0.6f;
    st.diffuse = 0.7f; st.ambient = 0.35f;
    st.interp = ESR_INTERP_FLAT;
    scene_begin(st);
    cam_set(v3(0, 10.5f, 7.0f), v3(0, -0.3f, 0.6f), 54.0f, 2.0f, 40.0f);

    draw(S.table, esr_mat4_identity());
    draw(S.rails, esr_mat4_identity());
    for (int k = 0; k < 2; ++k) {
        const float lift = S.m[k].strike_t > 0.0f ? 0.08f : 0.0f;
        draw(S.mallet_mesh[k], xform_y(v3(S.m[k].x, lift, S.m[k].z), 0, 1.0f));
    }
    if (S.phase != Phase::Goal || S.timer > 1.3f)
        draw(S.puck_mesh, xform_y(v3(S.px, 0.0f, S.pz), 0, 1.0f));
    fx_draw();

    char buf[24];
    hud_shade(0, 0, GAME_W, 20, 150);
    snprintf(buf, sizeof(buf), "%d", S.score[0]);
    hud_text_center(GAME_W / 2 - 16, 3, buf, C_P1, 2);
    hud_text_center(GAME_W / 2, 3, "-", C_WHITE, 2);
    snprintf(buf, sizeof(buf), "%d", S.score[1]);
    hud_text_center(GAME_W / 2 + 16, 3, buf, C_P2, 2);
    hud_text(4, 6, "P1", C_P1, 1);
    const char* n2 = S.vs_cpu ? "CPU" : "P2";
    hud_text(GAME_W - 4 - hud_text_width(n2, 1), 6, n2, C_P2, 1);
    for (int k = 0; k < 2; ++k) {
        const float f = 1.0f - S.m[k].strike_cd / STRIKE_COOLDOWN;
        hud_bar(k == 0 ? 4 : GAME_W - 44, GAME_H - 7, 40, 4, f, f >= 1.0f ? C_YELLOW : C_GRAY);
    }

    if (S.phase == Phase::Countdown || S.phase == Phase::Play) hud_countdown(S.timer);
    if (S.phase == Phase::Goal) {
        if (S.flash > 0.0f && fmodf(S.flash, 0.2f) < 0.1f) hud_shade(0, 20, GAME_W, GAME_H - 20, 380);
        snprintf(buf, sizeof(buf), "%s GOAL!", S.last_scorer == 0 ? "P1" : (S.vs_cpu ? "CPU" : "P2"));
        hud_banner(buf, S.last_scorer == 0 ? C_P1 : C_P2, nullptr);
    }
    if (S.phase == Phase::MatchOver) {
        snprintf(buf, sizeof(buf), "%s WINS!", S.last_scorer == 0 ? "P1" : (S.vs_cpu ? "CPU" : "P2"));
        hud_banner(buf, S.last_scorer == 0 ? C_P1 : C_P2, "BUTTON: REMATCH");
    }
}

void hockey_status(game_status_t* out) {
    out->score[0] = S.score[0];
    out->score[1] = S.score[1];
    out->match_over = (S.phase == Phase::MatchOver);
    out->winner = out->match_over ? S.last_scorer : -1;
}

} // namespace

const GameDef GAME_DEF_HOCKEY = {"HOVER HOCKEY", true, hockey_enter, hockey_update, hockey_render,
    hockey_status};
