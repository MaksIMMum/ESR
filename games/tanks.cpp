/**
 * tanks.cpp - TANK DUEL (2 players or vs CPU).
 *
 * Top-down arena with cover blocks. Shells bounce off walls twice, so bank
 * shots work (and you can hit yourself). First to 5 hits wins.
 *
 *   Stick  : drive in that direction (screen relative), turret faces travel
 *   Button : fire (max 2 shells in flight per tank)
 */
#include "engine.h"

#include <stdio.h>

namespace {

constexpr int   WIN_SCORE = 5;
constexpr float HALF_W = 7.0f, HALF_D = 6.0f; // inner arena half size (x, z)
constexpr float TANK_R = 0.6f, TANK_SPEED = 3.6f, TANK_TURN = 6.0f;
constexpr float SHELL_SPEED = 9.0f, SHELL_R = 0.12f, FIRE_COOLDOWN = 0.45f;
constexpr int   MAX_SHELLS = 6, SHELL_BOUNCES = 2;
constexpr float RESPAWN_TIME = 1.4f, INVULN_TIME = 1.2f;

struct Block { float x, z, hx, hz; };

// Symmetric cover layout (centre + four L-ish blocks).
const Block BLOCKS[] = {
    {0.0f, 0.0f, 0.6f, 1.6f},
    {-3.6f, -3.0f, 1.2f, 0.4f}, {3.6f, 3.0f, 1.2f, 0.4f},
    {-3.6f, 3.0f, 1.2f, 0.4f},  {3.6f, -3.0f, 1.2f, 0.4f},
};
constexpr int BLOCK_COUNT = (int)(sizeof(BLOCKS) / sizeof(BLOCKS[0]));

enum class Phase { Countdown, Play, MatchOver };

struct Tank {
    float x, z, yaw;
    float fire_cd, dead_t, invuln;
    bool  alive;
};

struct Shell {
    float x, z, vx, vz;
    int   owner, bounces;
    bool  active;
};

struct State {
    bool  vs_cpu;
    Tank  tank[2];
    Shell shell[MAX_SHELLS];
    int   score[2];
    Phase phase;
    float timer;
    int   winner;
    Pad   cpu_pad;
    float cpu_think, cpu_wander_t, cpu_wander_dir;
    Mesh  floor, walls, tank_mesh[2], shell_mesh, debris, smoke;
};

State S;

void spawn(int k) {
    Tank& t = S.tank[k];
    t.x = (k == 0) ? -HALF_W + 1.2f : HALF_W - 1.2f;
    t.z = (k == 0) ? HALF_D - 1.2f : -HALF_D + 1.2f;
    t.yaw = (k == 0) ? PI * 0.75f : -PI * 0.25f;
    t.fire_cd = 0.3f;
    t.dead_t = 0.0f;
    t.invuln = INVULN_TIME;
    t.alive = true;
}

void reset_match() {
    spawn(0);
    spawn(1);
    for (Shell& s : S.shell) s.active = false;
    S.score[0] = S.score[1] = 0;
    S.phase = Phase::Countdown;
    S.timer = 3.0f;
    S.winner = -1;
}

} // namespace

Mesh build_tank_mesh(Rgb body) {
    MeshBuilder b;
    const Rgb dark = {body.r * 0.45f, body.g * 0.45f, body.b * 0.45f};
    const Rgb tread = {0.18f, 0.18f, 0.2f};
    b.box(v3(-0.42f, 0.17f, 0), v3(0.26f, 0.34f, 1.15f), tread);
    b.box(v3(0.42f, 0.17f, 0), v3(0.26f, 0.34f, 1.15f), tread);
    b.box2(v3(0, 0.3f, 0), v3(0.62f, 0.32f, 1.0f), dark, body);
    b.box2(v3(0, 0.56f, -0.05f), v3(0.5f, 0.22f, 0.5f), dark, body);
    b.box(v3(0, 0.56f, 0.45f), v3(0.12f, 0.12f, 0.6f), Rgb{0.25f, 0.25f, 0.28f});
    return b.finish();
}

namespace {

void tanks_enter(bool vs_cpu) {
    S = State{};
    S.vs_cpu = vs_cpu;

    MeshBuilder b;
    b.checker(-HALF_W, -HALF_D, 2.0f, 7, 6, 0.0f, Rgb{0.55f, 0.52f, 0.42f}, Rgb{0.50f, 0.47f, 0.38f});
    S.floor = b.finish();

    const Rgb wall = {0.45f, 0.47f, 0.55f}, wall_top = {0.65f, 0.68f, 0.78f};
    const float h = 0.7f, t = 0.5f;
    b.box2(v3(0, h * 0.5f, -HALF_D - t * 0.5f), v3(2 * HALF_W + 2 * t, h, t), wall, wall_top);
    b.box2(v3(0, h * 0.5f, HALF_D + t * 0.5f), v3(2 * HALF_W + 2 * t, h, t), wall, wall_top);
    b.box2(v3(-HALF_W - t * 0.5f, h * 0.5f, 0), v3(t, h, 2 * HALF_D), wall, wall_top);
    b.box2(v3(HALF_W + t * 0.5f, h * 0.5f, 0), v3(t, h, 2 * HALF_D), wall, wall_top);
    for (const Block& k : BLOCKS)
        b.box2(v3(k.x, h * 0.5f, k.z), v3(k.hx * 2, h, k.hz * 2), Rgb{0.50f, 0.36f, 0.26f},
               Rgb{0.72f, 0.54f, 0.38f});
    S.walls = b.finish();

    S.tank_mesh[0] = build_tank_mesh(P1_RGB);
    S.tank_mesh[1] = build_tank_mesh(P2_RGB);
    b.box(v3(0, 0, 0), v3(0.22f, 0.22f, 0.22f), Rgb{1.0f, 0.9f, 0.35f});
    S.shell_mesh = b.finish();
    b.box(v3(0, 0, 0), v3(1, 1, 1), Rgb{1.0f, 0.55f, 0.15f});
    S.debris = b.finish();
    b.box(v3(0, 0, 0), v3(1, 1, 1), Rgb{0.35f, 0.35f, 0.38f});
    S.smoke = b.finish();

    reset_match();
}

/** True if the point (with radius r) overlaps a wall or block. */
bool blocked(float x, float z, float r) {
    if (x < -HALF_W + r || x > HALF_W - r || z < -HALF_D + r || z > HALF_D - r) return true;
    for (const Block& k : BLOCKS)
        if (fabsf(x - k.x) < k.hx + r && fabsf(z - k.z) < k.hz + r) return true;
    return false;
}

/** Line of sight between two points (sampled). */
bool clear_line(float x0, float z0, float x1, float z1) {
    const float dx = x1 - x0, dz = z1 - z0;
    const int steps = (int)(sqrtf(dx * dx + dz * dz) / 0.25f) + 1;
    for (int i = 1; i < steps; ++i) {
        const float t = (float)i / (float)steps;
        if (blocked(x0 + dx * t, z0 + dz * t, SHELL_R)) return false;
    }
    return true;
}

void fire(int k) {
    Tank& t = S.tank[k];
    int mine = 0;
    for (const Shell& s : S.shell) mine += (s.active && s.owner == k);
    if (t.fire_cd > 0.0f || mine >= 2) return;
    for (Shell& s : S.shell) {
        if (s.active) continue;
        const float fx = sinf(t.yaw), fz = cosf(t.yaw);
        s.x = t.x + fx * 0.85f;
        s.z = t.z + fz * 0.85f;
        if (blocked(s.x, s.z, SHELL_R)) return; // muzzle inside a wall
        s.vx = fx * SHELL_SPEED;
        s.vz = fz * SHELL_SPEED;
        s.owner = k;
        s.bounces = 0;
        s.active = true;
        t.fire_cd = FIRE_COOLDOWN;
        fx_burst(v3(s.x, 0.55f, s.z), &S.smoke, 3, 1.5f, 0.3f, 0.12f);
        return;
    }
}

void drive(Tank& t, const Pad& p, float dt) {
    const float mag = pad_mag(p);
    if (mag < 0.15f) return;
    const float dir = atan2f(p.x, -p.y);
    t.yaw = turn_towards(t.yaw, dir, TANK_TURN * dt);
    // Drive slower until the hull roughly faces the stick direction.
    const float align = clampf(cosf(wrap_pi(dir - t.yaw)), 0.0f, 1.0f);
    const float sp = TANK_SPEED * mag * (0.25f + 0.75f * align) * dt;
    const float nx = t.x + sinf(t.yaw) * sp, nz = t.z + cosf(t.yaw) * sp;
    // Slide along walls: try both axes separately.
    if (!blocked(nx, t.z, TANK_R)) t.x = nx;
    if (!blocked(t.x, nz, TANK_R)) t.z = nz;
}

void cpu_control(float dt) {
    Pad& p = S.cpu_pad;
    p.pressed = false;
    const Tank& me = S.tank[1];
    const Tank& op = S.tank[0];
    S.cpu_think -= dt;
    S.cpu_wander_t -= dt;
    if (S.cpu_think > 0.0f) return;
    S.cpu_think = 0.1f;
    if (!me.alive) return;

    const float dx = op.x - me.x, dz = op.z - me.z;
    const float dist = sqrtf(dx * dx + dz * dz) + 1e-3f;
    const bool sight = op.alive && clear_line(me.x, me.z, op.x, op.z);

    float gx, gz;
    if (S.cpu_wander_t > 0.0f) {
        gx = sinf(S.cpu_wander_dir);
        gz = cosf(S.cpu_wander_dir);
    } else if (sight) {
        // Keep a medium range and circle-strafe a little.
        const float want = (dist > 5.5f) ? 1.0f : (dist < 3.0f ? -1.0f : 0.0f);
        gx = dx / dist * want + (-dz / dist) * 0.6f;
        gz = dz / dist * want + (dx / dist) * 0.6f;
        if (want == 0.0f) { gx = dx / dist * 0.3f; gz = dz / dist * 0.3f; } // turn to aim
    } else {
        gx = dx / dist;
        gz = dz / dist;
    }
    stick_towards(p, gx, gz, 1.0f);

    // Stuck against cover? Wander for a moment.
    const float ahead_x = me.x + sinf(me.yaw) * 0.5f, ahead_z = me.z + cosf(me.yaw) * 0.5f;
    if (S.cpu_wander_t <= 0.0f && blocked(ahead_x, ahead_z, TANK_R)) {
        S.cpu_wander_t = 0.7f;
        S.cpu_wander_dir = me.yaw + PI * (rng_float(0.0f, 1.0f) < 0.5f ? 0.5f : -0.5f);
    }

    const float aim = (dx * sinf(me.yaw) + dz * cosf(me.yaw)) / dist;
    if (sight && aim > 0.96f && (rng_u32() % 4) == 0) p.pressed = true;
}

void hit(int victim, int shooter) {
    Tank& t = S.tank[victim];
    t.alive = false;
    t.dead_t = RESPAWN_TIME;
    const int scorer = (shooter == victim) ? 1 - victim : shooter; // self-hit gives a point away
    S.score[scorer]++;
    fx_burst(v3(t.x, 0.5f, t.z), &S.debris, 14, 6.0f, 0.8f, 0.2f);
    fx_burst(v3(t.x, 0.5f, t.z), &S.smoke, 8, 3.0f, 1.0f, 0.3f);
    if (S.score[scorer] >= WIN_SCORE) {
        S.phase = Phase::MatchOver;
        S.winner = scorer;
    }
}

void update_shells(float dt) {
    for (Shell& s : S.shell) {
        if (!s.active) continue;
        // Two sub-steps so fast shells don't tunnel through thin walls.
        for (int sub = 0; sub < 2 && s.active; ++sub) {
            const float h = dt * 0.5f;
            const float nx = s.x + s.vx * h, nz = s.z + s.vz * h;
            bool bx = blocked(nx, s.z, SHELL_R), bz = blocked(s.x, nz, SHELL_R);
            if (!bx && !bz && blocked(nx, nz, SHELL_R)) bx = bz = true; // corner
            if (bx || bz) {
                if (++s.bounces > SHELL_BOUNCES) {
                    s.active = false;
                    fx_burst(v3(s.x, 0.4f, s.z), &S.smoke, 4, 2.0f, 0.4f, 0.12f);
                    break;
                }
                if (bx) s.vx = -s.vx;
                if (bz) s.vz = -s.vz;
            } else {
                s.x = nx;
                s.z = nz;
            }
            for (int k = 0; k < 2; ++k) {
                Tank& t = S.tank[k];
                if (!t.alive || t.invuln > 0.0f) continue;
                if (k == s.owner && s.bounces == 0) continue; // can't hit yourself point blank
                const float dx = t.x - s.x, dz = t.z - s.z;
                if (dx * dx + dz * dz < (TANK_R + SHELL_R) * (TANK_R + SHELL_R)) {
                    s.active = false;
                    hit(k, s.owner);
                    break;
                }
            }
        }
    }
    // Shells cancel each other out.
    for (int i = 0; i < MAX_SHELLS; ++i) {
        for (int j = i + 1; j < MAX_SHELLS; ++j) {
            Shell& a = S.shell[i];
            Shell& b = S.shell[j];
            if (!a.active || !b.active) continue;
            const float dx = a.x - b.x, dz = a.z - b.z;
            if (dx * dx + dz * dz < 0.3f * 0.3f) {
                a.active = b.active = false;
                fx_burst(v3(a.x, 0.4f, a.z), &S.debris, 5, 3.0f, 0.4f, 0.1f);
            }
        }
    }
}

void tanks_update(const Input& in, float dt) {
    fx_update(dt);
    if (S.phase == Phase::Countdown) {
        S.timer -= dt;
        if (S.timer <= 0.0f) S.phase = Phase::Play;
        return;
    }
    if (S.phase == Phase::MatchOver) {
        update_shells(dt);
        if (in.p[0].pressed || in.p[1].pressed) reset_match();
        return;
    }
    S.timer -= dt;

    Pad pads[2] = {in.p[0], in.p[1]};
    if (S.vs_cpu) {
        cpu_control(dt);
        pads[1] = S.cpu_pad;
    }
    for (int k = 0; k < 2; ++k) {
        Tank& t = S.tank[k];
        t.fire_cd = maxf(0.0f, t.fire_cd - dt);
        t.invuln = maxf(0.0f, t.invuln - dt);
        if (!t.alive) {
            t.dead_t -= dt;
            if (t.dead_t <= 0.0f) spawn(k);
            continue;
        }
        drive(t, pads[k], dt);
        if (pads[k].pressed) fire(k);
    }
    // Tanks push each other apart.
    Tank& a = S.tank[0];
    Tank& b = S.tank[1];
    if (a.alive && b.alive) {
        const float dx = b.x - a.x, dz = b.z - a.z, d = sqrtf(dx * dx + dz * dz);
        if (d < 2 * TANK_R && d > 1e-4f) {
            const float push = (2 * TANK_R - d) * 0.5f;
            const float ax = a.x - dx / d * push, az = a.z - dz / d * push;
            const float bx = b.x + dx / d * push, bz = b.z + dz / d * push;
            if (!blocked(ax, az, TANK_R)) { a.x = ax; a.z = az; }
            if (!blocked(bx, bz, TANK_R)) { b.x = bx; b.z = bz; }
        }
    }
    update_shells(dt);
}

void tanks_render(void) {
    SceneStyle st = {};
    st.sky = Rgb{0.12f, 0.13f, 0.16f};
    st.sun_x = -0.5f; st.sun_y = 0.9f; st.sun_z = 0.35f;
    st.diffuse = 0.75f; st.ambient = 0.35f;
    st.interp = ESR_INTERP_FLAT;
    scene_begin(st);
    cam_set(v3(0, 15.5f, 7.5f), v3(0, 0, 0.9f), 50.0f, 2.0f, 40.0f);

    draw(S.floor, esr_mat4_identity());
    draw(S.walls, esr_mat4_identity());
    for (int k = 0; k < 2; ++k) {
        const Tank& t = S.tank[k];
        if (!t.alive) continue;
        if (S.phase == Phase::Play && t.invuln > 0.0f && fmodf(t.invuln, 0.2f) < 0.1f)
            continue; // blink while spawn-protected
        draw(S.tank_mesh[k], xform_y(v3(t.x, 0, t.z), t.yaw, 1.15f));
    }
    for (const Shell& s : S.shell)
        if (s.active) draw(S.shell_mesh, xform_y(v3(s.x, 0.5f, s.z), 0, 1.0f));
    fx_draw();

    char buf[24];
    hud_shade(0, 0, GAME_W, 12, 140);
    snprintf(buf, sizeof(buf), "P1 %d", S.score[0]);
    hud_text(4, 3, buf, C_P1, 1);
    snprintf(buf, sizeof(buf), "%d %s", S.score[1], S.vs_cpu ? "CPU" : "P2");
    hud_text(GAME_W - 4 - hud_text_width(buf, 1), 3, buf, C_P2, 1);
    hud_text_center(GAME_W / 2, 3, "FIRST TO 5", C_GRAY, 1);

    if (S.phase == Phase::Countdown || S.phase == Phase::Play) hud_countdown(S.timer);
    if (S.phase == Phase::MatchOver) {
        snprintf(buf, sizeof(buf), "%s WINS!", S.winner == 0 ? "P1" : (S.vs_cpu ? "CPU" : "P2"));
        hud_banner(buf, S.winner == 0 ? C_P1 : C_P2, "BUTTON: REMATCH");
    }
}

void tanks_status(game_status_t* out) {
    out->score[0] = S.score[0];
    out->score[1] = S.score[1];
    out->match_over = (S.phase == Phase::MatchOver);
    out->winner = out->match_over ? S.winner : -1;
}

} // namespace

const GameDef GAME_DEF_TANKS = {"TANK DUEL", true, tanks_enter, tanks_update, tanks_render,
    tanks_status};
