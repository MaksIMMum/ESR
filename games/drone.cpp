/**
 * drone.cpp - DRONE GATES (1 player, both sticks).
 *
 * Fly a quad-copter through 8 gates around a foggy forest as fast as you can.
 *
 *   Left stick   : up/down = climb/descend, left/right = turn
 *   Right stick  : up/down = forward/back,  left/right = strafe
 *   Right button : hold to boost
 *   Left button  : respawn at the last gate (after finishing: restart)
 */
#include "engine.h"

#include <stdio.h>

// Arm tips (motor positions) of the procedural quad-copter, X layout.
static const float DRONE_ARM = 0.62f;

DroneMeshes build_drone_meshes(void) {
    MeshBuilder b;
    const Rgb shell = {0.95f, 0.55f, 0.12f}, shell_dark = {0.55f, 0.30f, 0.08f};
    const Rgb frame = {0.18f, 0.19f, 0.22f}, motor = {0.35f, 0.36f, 0.40f};
    b.box2(v3(0, 0.0f, 0), v3(0.42f, 0.14f, 0.62f), shell_dark, shell);  // body
    b.box2(v3(0, 0.11f, -0.02f), v3(0.28f, 0.08f, 0.36f), frame, frame); // battery
    b.box(v3(0, 0.02f, 0.33f), v3(0.16f, 0.1f, 0.06f), Rgb{0.1f, 0.1f, 0.12f}); // camera
    b.box(v3(0.12f, 0.0f, 0.32f), v3(0.05f, 0.05f, 0.03f), Rgb{1.0f, 0.2f, 0.15f}); // nav LEDs
    b.box(v3(-0.12f, 0.0f, 0.32f), v3(0.05f, 0.05f, 0.03f), Rgb{1.0f, 0.2f, 0.15f});
    b.box(v3(0, 0.0f, -0.32f), v3(0.1f, 0.05f, 0.03f), Rgb{0.2f, 1.0f, 0.35f});
    for (int k = 0; k < 4; ++k) {
        const float sx = (k & 1) ? 1.0f : -1.0f, sz = (k & 2) ? 1.0f : -1.0f;
        const float tx = sx * DRONE_ARM, tz = sz * DRONE_ARM;
        // Diagonal arm: a thin flat quad strip from the body to the motor (top + two sides).
        const float px = -sz * 0.05f, pz = sx * 0.05f; // perpendicular half-width
        const esr_vec3_t a0 = v3(sx * 0.12f + px, 0.03f, sz * 0.12f + pz);
        const esr_vec3_t a1 = v3(sx * 0.12f - px, 0.03f, sz * 0.12f - pz);
        const esr_vec3_t b0 = v3(tx + px, 0.03f, tz + pz), b1 = v3(tx - px, 0.03f, tz - pz);
        b.quad(a0, b0, b1, a1, frame, v3(0, 1, 0));
        b.quad(a0, b0, v3(b0.x, -0.03f, b0.z), v3(a0.x, -0.03f, a0.z), frame, v3(px, 0, pz));
        b.quad(a1, b1, v3(b1.x, -0.03f, b1.z), v3(a1.x, -0.03f, a1.z), frame, v3(-px, 0, -pz));
        b.cylinder(tx, tz, 0.07f, -0.04f, 0.09f, 6, motor, frame);
    }
    DroneMeshes m;
    m.body = b.finish();
    b.box2(v3(0, 0, 0), v3(0.5f, 0.015f, 0.07f), Rgb{0.15f, 0.15f, 0.17f}, Rgb{0.85f, 0.88f, 0.92f});
    m.prop = b.finish();
    return m;
}

void draw_drone(const DroneMeshes& m, const esr_mat4_t& world, float spin) {
    draw(m.body, world);
    for (int k = 0; k < 4; ++k) {
        const float sx = (k & 1) ? 1.0f : -1.0f, sz = (k & 2) ? 1.0f : -1.0f;
        const float dir = ((k == 0 || k == 3) ? 1.0f : -1.0f); // neighbours counter-rotate
        const esr_mat4_t local =
            xform(v3(sx * DRONE_ARM, 0.11f, sz * DRONE_ARM), spin * dir + (float)k, 0, 0, v3(1, 1, 1));
        draw(m.prop, esr_mat4_mul(&world, &local));
    }
}

namespace {

constexpr int   GATES = 8;
constexpr float GATE_R = 1.6f, GATE_T = 0.28f;
constexpr float SPEED = 8.0f, BOOST = 13.0f, ACCEL = 5.0f, CLIMB = 4.0f, YAW_RATE = 2.4f;
constexpr float TILE = 2.5f;
constexpr int   TILES = 14;            // ground patch is TILES x TILES around the drone
constexpr float TREE_CELL = 6.0f, VIEW_DIST = 26.0f;

struct Gate { float x, y, z, yaw; };

enum class Phase { Countdown, Fly, Finished };

struct State {
    Gate       gate[GATES];
    esr_vec3_t pos, vel;
    float      yaw, pitch, roll;
    esr_vec3_t cam_eye;
    int        next;      // index of the next gate to pass
    float      prev_local_z;
    Phase      phase;
    float      timer, run_time, best_time, bump_t;
    Mesh       ground, gate_next, gate_idle, gate_done, pole, tree, spark;
    DroneMeshes drone;
    float      prop_spin;
};

State S;
float s_best = 0.0f; // survives restarts and re-entering the game

uint32_t hash2(int x, int z) {
    uint32_t h = (uint32_t)x * 73856093u ^ (uint32_t)z * 19349663u;
    h ^= h >> 13;
    h *= 0x5bd1e995u;
    h ^= h >> 15;
    return h;
}

void build_course() {
    rng_seed(0xD20E5u);
    for (int k = 0; k < GATES; ++k) {
        const float a = TAU * (float)k / (float)GATES;
        const float r = 22.0f + rng_float(-5.0f, 5.0f);
        S.gate[k] = Gate{cosf(a) * r, rng_float(2.2f, 5.0f), sinf(a) * r, 0.0f};
    }
    for (int k = 0; k < GATES; ++k) { // face from the previous gate towards the next one
        const Gate& p = S.gate[(k + GATES - 1) % GATES];
        const Gate& n = S.gate[(k + 1) % GATES];
        S.gate[k].yaw = atan2f(n.x - p.x, n.z - p.z);
    }
}

void spawn_at(int gate_index) {
    const Gate& g = S.gate[(gate_index + GATES - 1) % GATES];
    const Gate& n = S.gate[gate_index];
    // Start a few metres behind the target gate, on the line from the previous one.
    const float dx = n.x - g.x, dz = n.z - g.z, l = sqrtf(dx * dx + dz * dz);
    S.pos = v3(n.x - dx / l * 7.0f, n.y, n.z - dz / l * 7.0f);
    S.vel = v3(0, 0, 0);
    S.yaw = atan2f(dx, dz);
    S.pitch = S.roll = 0.0f;
    S.cam_eye = v3(S.pos.x - sinf(S.yaw) * 4.0f, S.pos.y + 1.6f, S.pos.z - cosf(S.yaw) * 4.0f);
    S.next = gate_index;
    S.prev_local_z = -1.0f;
}

void restart() {
    spawn_at(0);
    S.phase = Phase::Countdown;
    S.timer = 3.0f;
    S.run_time = 0.0f;
}

bool near_gate(float x, float z, float r) {
    for (const Gate& g : S.gate) {
        const float dx = x - g.x, dz = z - g.z;
        if (dx * dx + dz * dz < r * r) return true;
    }
    return false;
}

/** Tree at a grid cell, if any. */
bool tree_at(int cx, int cz, float* x, float* z, float* s) {
    const uint32_t h = hash2(cx, cz);
    if (h % 3 != 0) return false;
    *x = ((float)cx + 0.2f + 0.6f * (float)((h >> 8) & 255) / 255.0f) * TREE_CELL;
    *z = ((float)cz + 0.2f + 0.6f * (float)((h >> 16) & 255) / 255.0f) * TREE_CELL;
    *s = 0.8f + 0.5f * (float)((h >> 24) & 255) / 255.0f;
    return !near_gate(*x, *z, 5.0f);
}

void drone_enter(bool) {
    S = State{};
    build_course();

    MeshBuilder b;
    b.checker(-TILE * TILES * 0.5f, -TILE * TILES * 0.5f, TILE, TILES, TILES, 0.0f,
              Rgb{0.34f, 0.62f, 0.30f}, Rgb{0.30f, 0.55f, 0.27f});
    S.ground = b.finish();
    b.ring(GATE_R, GATE_T, 12, Rgb{1.0f, 0.75f, 0.1f}, Rgb{1.0f, 0.45f, 0.1f});
    S.gate_next = b.finish();
    b.ring(GATE_R, GATE_T, 12, Rgb{0.85f, 0.85f, 0.9f}, Rgb{0.55f, 0.58f, 0.65f});
    S.gate_idle = b.finish();
    b.ring(GATE_R, GATE_T, 12, Rgb{0.3f, 0.75f, 0.35f}, Rgb{0.2f, 0.55f, 0.25f});
    S.gate_done = b.finish();
    b.box(v3(0, 0.5f, 0), v3(0.2f, 1.0f, 0.2f), Rgb{0.4f, 0.4f, 0.45f}); // unit-height pole
    S.pole = b.finish();
    b.box(v3(0, 0.6f, 0), v3(0.35f, 1.2f, 0.35f), Rgb{0.45f, 0.30f, 0.18f});
    b.pyramid(v3(0, 1.0f, 0), 1.1f, 1.8f, Rgb{0.16f, 0.45f, 0.20f});
    b.pyramid(v3(0, 2.0f, 0), 0.8f, 1.5f, Rgb{0.20f, 0.52f, 0.24f});
    S.tree = b.finish();
    b.box(v3(0, 0, 0), v3(1, 1, 1), Rgb{1.0f, 0.85f, 0.25f});
    S.spark = b.finish();
    S.drone = build_drone_meshes();

    S.best_time = s_best;
    restart();
}

void collide_world() {
    if (S.pos.y < 0.45f) { S.pos.y = 0.45f; if (S.vel.y < 0) S.vel.y = 0; }
    if (S.pos.y > 14.0f) { S.pos.y = 14.0f; if (S.vel.y > 0) S.vel.y = 0; }

    // Trees: push out of the trunk / crown cylinder.
    const int cx0 = (int)floorf(S.pos.x / TREE_CELL), cz0 = (int)floorf(S.pos.z / TREE_CELL);
    for (int cz = cz0 - 1; cz <= cz0 + 1; ++cz) {
        for (int cx = cx0 - 1; cx <= cx0 + 1; ++cx) {
            float tx, tz, ts;
            if (!tree_at(cx, cz, &tx, &tz, &ts)) continue;
            if (S.pos.y > 3.4f * ts) continue; // flying over it
            const float dx = S.pos.x - tx, dz = S.pos.z - tz, d = sqrtf(dx * dx + dz * dz);
            const float r = 0.9f * ts + 0.5f;
            if (d < r && d > 1e-4f) {
                S.pos.x = tx + dx / d * r;
                S.pos.z = tz + dz / d * r;
                const float vn = S.vel.x * dx / d + S.vel.z * dz / d;
                if (vn < 0) { S.vel.x -= 1.5f * vn * dx / d; S.vel.z -= 1.5f * vn * dz / d; }
                S.bump_t = 0.3f;
            }
        }
    }

    // Gate frames: bounce off the ring itself.
    for (const Gate& g : S.gate) {
        const float nx = sinf(g.yaw), nz = cosf(g.yaw);
        const float rx = S.pos.x - g.x, ry = S.pos.y - g.y, rz = S.pos.z - g.z;
        const float lz = rx * nx + rz * nz;
        if (fabsf(lz) > 0.45f) continue;
        const float lx = rx * nz - rz * nx; // in-plane horizontal
        const float rr = sqrtf(lx * lx + ry * ry);
        if (fabsf(rr - GATE_R) < 0.4f) {
            const float sgn = lz >= 0 ? 1.0f : -1.0f;
            S.pos.x += nx * sgn * 0.1f;
            S.pos.z += nz * sgn * 0.1f;
            S.vel = v3_scale(S.vel, -0.4f);
            S.bump_t = 0.3f;
        }
    }
}

void check_gate() {
    const Gate& g = S.gate[S.next];
    const float nx = sinf(g.yaw), nz = cosf(g.yaw);
    const float rx = S.pos.x - g.x, ry = S.pos.y - g.y, rz = S.pos.z - g.z;
    const float lz = rx * nx + rz * nz;
    const float lx = rx * nz - rz * nx;
    if (S.prev_local_z < 0.0f && lz >= 0.0f && sqrtf(lx * lx + ry * ry) < GATE_R - 0.15f) {
        fx_burst(v3(g.x, g.y, g.z), &S.spark, 10, 4.0f, 0.6f, 0.15f);
        S.next++;
        if (S.next >= GATES) {
            S.phase = Phase::Finished;
            if (s_best <= 0.0f || S.run_time < s_best) s_best = S.run_time;
            S.best_time = s_best;
            S.next = GATES - 1;
            return;
        }
        const Gate& n = S.gate[S.next];
        const float nnx = sinf(n.yaw), nnz = cosf(n.yaw);
        S.prev_local_z = (S.pos.x - n.x) * nnx + (S.pos.z - n.z) * nnz;
        return;
    }
    S.prev_local_z = lz;
}

void drone_update(const Input& in, float dt) {
    fx_update(dt);
    S.bump_t = maxf(0.0f, S.bump_t - dt);
    S.prop_spin = wrap_pi(S.prop_spin + dt * (S.phase == Phase::Fly ? 31.0f : 12.0f));
    const Pad& L = in.p[0];
    const Pad& R = in.p[1];

    if (S.phase == Phase::Countdown) {
        S.timer -= dt;
        if (S.timer <= 0.0f) S.phase = Phase::Fly;
    } else if (S.phase == Phase::Fly) {
        S.timer -= dt;
        S.run_time += dt;
        if (L.pressed) spawn_at(S.next);
    } else if (L.pressed || R.pressed) {
        restart();
        return;
    }

    const bool can_fly = (S.phase == Phase::Fly);
    const float yaw_in = can_fly ? L.x : 0.0f;
    const float climb_in = can_fly ? L.y : 0.0f;
    const float fwd_in = can_fly ? R.y : 0.0f;
    const float side_in = can_fly ? R.x : 0.0f;
    const float top = (can_fly && R.down) ? BOOST : SPEED;

    S.yaw = wrap_pi(S.yaw - yaw_in * YAW_RATE * dt); // stick right = turn right
    const float fx = sinf(S.yaw), fz = cosf(S.yaw);
    const float rx = -fz, rz = fx; // right vector (camera looks along +forward)
    const float tvx = (fx * fwd_in + rx * side_in) * top;
    const float tvz = (fz * fwd_in + rz * side_in) * top;
    const float k = smooth_k(ACCEL * 0.5f, dt);
    S.vel.x = lerpf(S.vel.x, tvx, k);
    S.vel.z = lerpf(S.vel.z, tvz, k);
    S.vel.y = lerpf(S.vel.y, climb_in * CLIMB, smooth_k(4.0f, dt));
    S.pos = v3_add(S.pos, v3_scale(S.vel, dt));
    collide_world();
    if (S.phase == Phase::Fly) check_gate();

    // Visual tilt follows the local velocity.
    const float vf = S.vel.x * fx + S.vel.z * fz, vs = S.vel.x * rx + S.vel.z * rz;
    S.pitch = lerpf(S.pitch, clampf(vf / BOOST, -1, 1) * 0.35f, smooth_k(6.0f, dt));
    S.roll = lerpf(S.roll, clampf(vs / BOOST, -1, 1) * 0.4f, smooth_k(6.0f, dt));

    // Chase camera.
    const esr_vec3_t want = v3(S.pos.x - fx * 3.6f, S.pos.y + 1.4f, S.pos.z - fz * 3.6f);
    S.cam_eye = v3_lerp(S.cam_eye, want, smooth_k(5.0f, dt));
    if (S.cam_eye.y < 0.6f) S.cam_eye.y = 0.6f;
}

void drone_render(void) {
    SceneStyle st = {};
    st.sky = Rgb{0.62f, 0.76f, 0.92f};
    st.sun_x = -0.4f; st.sun_y = 0.85f; st.sun_z = 0.5f;
    st.diffuse = 0.75f; st.ambient = 0.35f;
    st.fog = true; st.fog_start = 10.0f; st.fog_end = VIEW_DIST;
    st.interp = ESR_INTERP_SCREEN_SPACE;
    scene_begin(st);
    const float fx = sinf(S.yaw), fz = cosf(S.yaw);
    cam_set(S.cam_eye, v3(S.pos.x + fx * 3.0f, S.pos.y + 0.3f, S.pos.z + fz * 3.0f), 65.0f, 0.3f,
            VIEW_DIST + 4.0f);

    // Ground patch snapped to a 2-tile grid so the checker never swims.
    const float snap = TILE * 2.0f;
    const float gx = floorf(S.pos.x / snap) * snap, gz = floorf(S.pos.z / snap) * snap;
    draw(S.ground, esr_mat4_translate(gx, 0, gz));

    // Trees near the drone, in front of the camera.
    const int cr = (int)(VIEW_DIST / TREE_CELL) + 1;
    const int cx0 = (int)floorf(S.pos.x / TREE_CELL), cz0 = (int)floorf(S.pos.z / TREE_CELL);
    for (int cz = cz0 - cr; cz <= cz0 + cr; ++cz) {
        for (int cx = cx0 - cr; cx <= cx0 + cr; ++cx) {
            float tx, tz, ts;
            if (!tree_at(cx, cz, &tx, &tz, &ts)) continue;
            const float dx = tx - S.pos.x, dz = tz - S.pos.z;
            const float d2 = dx * dx + dz * dz;
            if (d2 > VIEW_DIST * VIEW_DIST) continue;
            if (dx * fx + dz * fz < -4.0f) continue; // behind the camera
            draw(S.tree, xform_y(v3(tx, 0, tz), 0, ts));
        }
    }

    // Gates.
    for (int k = 0; k < GATES; ++k) {
        const Gate& g = S.gate[k];
        const float dx = g.x - S.pos.x, dz = g.z - S.pos.z;
        if (dx * dx + dz * dz > (VIEW_DIST + 2) * (VIEW_DIST + 2)) continue;
        if (dx * fx + dz * fz < -5.0f) continue;
        const bool done = (S.phase == Phase::Finished) || k < S.next;
        const Mesh& m = done ? S.gate_done : (k == S.next ? S.gate_next : S.gate_idle);
        draw(m, xform_y(v3(g.x, g.y, g.z), g.yaw, 1.0f));
        const float pole_h = g.y - GATE_R;
        if (pole_h > 0.05f)
            draw(S.pole, xform(v3(g.x, 0, g.z), g.yaw, 0, 0, v3(1, pole_h, 1)));
    }

    draw_drone(S.drone, xform(S.pos, S.yaw, S.pitch, -S.roll, v3(1, 1, 1)), S.prop_spin);
    fx_draw();

    // HUD.
    char buf[32];
    hud_shade(0, 0, GAME_W, 12, 150);
    snprintf(buf, sizeof(buf), "GATE %d/%d", S.phase == Phase::Finished ? GATES : S.next + 1, GATES);
    hud_text(4, 3, buf, C_YELLOW, 1);
    snprintf(buf, sizeof(buf), "%.1f", (double)S.run_time);
    hud_text(GAME_W - 4 - hud_text_width(buf, 1), 3, buf, C_WHITE, 1);
    if (S.best_time > 0.0f) {
        snprintf(buf, sizeof(buf), "BEST %.1f", (double)S.best_time);
        hud_text(4, GAME_H - 10, buf, C_GREEN, 1);
    }

    if (S.phase == Phase::Fly) {
        // Direction hint towards the next gate.
        const Gate& g = S.gate[S.next];
        const float ang = wrap_pi(atan2f(g.x - S.pos.x, g.z - S.pos.z) - S.yaw);
        if (ang > 0.6f) hud_text(4, GAME_H / 2 - 7, "<", C_YELLOW, 2);
        if (ang < -0.6f) hud_text(GAME_W - 14, GAME_H / 2 - 7, ">", C_YELLOW, 2);
        if (g.y - S.pos.y > 1.2f) hud_text_center(GAME_W / 2, 16, "UP", C_YELLOW, 1);
        if (g.y - S.pos.y < -1.2f) hud_text_center(GAME_W / 2, 16, "DOWN", C_YELLOW, 1);
        if (S.bump_t > 0.0f) hud_text_center(GAME_W / 2, GAME_H - 22, "BUMP!", C_P1, 1);
    }
    if (S.phase != Phase::Finished) hud_countdown(S.timer);
    if (S.phase == Phase::Countdown && S.timer > 1.0f)
        hud_text_center(GAME_W / 2, 104, "L:CLIMB/TURN R:FLY", C_WHITE, 1);
    if (S.phase == Phase::Finished) {
        snprintf(buf, sizeof(buf), "TIME %.2f", (double)S.run_time);
        hud_banner("FINISH!", C_GREEN, buf);
        hud_text_center(GAME_W / 2, 110, "BUTTON: FLY AGAIN", C_WHITE, 1);
    }
}

void drone_status(game_status_t* out) {
    out->match_over = (S.phase == Phase::Finished);
    out->score[0] = out->match_over ? GATES : S.next;
    out->winner = out->match_over ? 0 : -1;
}

} // namespace

const GameDef GAME_DEF_DRONE = {"DRONE GATES", false, drone_enter, drone_update, drone_render,
                                drone_status};
