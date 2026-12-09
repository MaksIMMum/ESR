/**
 * reactor.cpp - REACTOR RUN (1 player, first person, both sticks).
 *
 * You are a technician trapped in a failing underground power station overrun
 * by malfunctioning sentry robots. Find the yellow keycard, open the yellow
 * door and reach the green exit pad.
 *
 *   Left stick   : up/down = walk forward/back, left/right = strafe
 *   Right stick  : left/right = turn
 *   Right button : fire (hold for automatic fire)
 *   Left button  : quick 180 degree turn
 *   After the end: any button = play again
 *
 * The level is a 16 x 16 grid of 2 x 2 m cells, built once into 4 x 4-cell
 * chunks (each a mesh with its own bounding sphere, so the engine's frustum
 * culling drops the chunks that are not in view). Black distance fog makes the
 * corridors fade into darkness and hides the short draw distance.
 */
#include "engine.h"

#include <stdio.h>
#include <string.h>

namespace {

/* ------------------------------------------------------------------ */
/* Level                                                                */
/* ------------------------------------------------------------------ */
/*  # wall   . floor   S start   K yellow keycard   D yellow door
 *  X exit   E sentry robot   H health   A ammo                       */
constexpr int MAP_W = 16, MAP_H = 16;
const char* const LEVEL[MAP_H] = {
    "################",
    "#S..#.....E....#",
    "#...#.#######..#",
    "#.###.#.....#..#",
    "#.....#..K..#.E#",
    "##.##.#.....#..#",
    "#..E#.##.####..#",
    "#.###....H.....#",
    "#...#.###.####.#",
    "#.E.#...#..E#..#",
    "##.######D######",
    "#...#........E.#",
    "#.H.#..##..##..#",
    "#...#..##.X##..#",
    "#.A.#.E........#",
    "################",
};

constexpr float CELL = 2.0f;      // cell size (m)
constexpr float WALL_H = 2.4f;    // wall height
constexpr float EYE_H = 1.05f;    // camera height
constexpr float BASE_H = 0.28f;   // baseboard strip height
constexpr int   CHUNK = 4;        // cells per chunk side
constexpr int   CHUNKS = MAP_W / CHUNK;
constexpr float VIEW_DIST = 15.0f;

constexpr float PLAYER_R = 0.36f;
constexpr float WALK = 3.4f, TURN_RATE = 2.7f;
constexpr int   PLAYER_HP = 100, START_AMMO = 40, MAX_AMMO = 99;
constexpr float FIRE_COOLDOWN = 0.26f;

constexpr int   MAX_ROBOTS = 12;
constexpr int   ROBOT_HP = 3;
constexpr float ROBOT_R = 0.38f, ROBOT_SPEED = 1.5f, ROBOT_SIGHT = 13.0f, ROBOT_KEEP = 3.2f;
constexpr int   MAX_BOLTS = 24;
constexpr float BOLT_SPEED = 6.5f;
constexpr int   BOLT_DAMAGE = 9;
constexpr int   MAX_ITEMS = 8;

enum class Phase { Play, Dead, Won };
enum class ItemKind { Key, Health, Ammo };

struct Robot {
    float x, z, yaw;
    int   hp;
    bool  alive, alert, los;
    float fire_t, look_t, hit_t, bob;
};

struct Bolt {
    float x, y, z, vx, vz;
    bool  live;
};

struct Item {
    float    x, z;
    ItemKind kind;
    bool     taken;
};

struct State {
    Phase phase;
    float px, pz, yaw, vx, vz;
    int   hp, ammo, kills, robots_total;
    bool  has_key;
    float door_open; // 0 = closed, 1 = fully open
    int   door_cx, door_cz;
    bool  door_spans_x; // slab spans the X axis (walls left and right)
    float fire_t, flash_t, recoil, hurt_t, msg_t, walk_phase, time, end_t, turn_left;
    const char* msg;
    Robot robots[MAX_ROBOTS];
    int   robot_count;
    Bolt  bolts[MAX_BOLTS];
    Item  items[MAX_ITEMS];
    int   item_count;
    int   exit_cx, exit_cz;
    bool  aim_on_robot;

    Mesh chunk[CHUNKS][CHUNKS];
    Mesh door, robot, robot_flash, bolt, gun, muzzle, key_mesh, health_mesh, ammo_mesh, exit_ring, spark, debris;
};

State S;

char cell_at(int cx, int cz) {
    if (cx < 0 || cz < 0 || cx >= MAP_W || cz >= MAP_H) return '#';
    return LEVEL[cz][cx];
}

/** Blocks movement and sight: walls, and the door until it is mostly open. */
bool solid_cell(int cx, int cz) {
    const char c = cell_at(cx, cz);
    if (c == '#') return true;
    if (c == 'D') return S.door_open < 0.8f;
    return false;
}

bool solid_at(float x, float z) {
    return solid_cell((int)floorf(x / CELL), (int)floorf(z / CELL));
}

float cell_center(int c) { return ((float)c + 0.5f) * CELL; }

/** True if a circle of radius r at (x, z) overlaps a solid cell. */
bool circle_blocked(float x, float z, float r) {
    const int x0 = (int)floorf((x - r) / CELL), x1 = (int)floorf((x + r) / CELL);
    const int z0 = (int)floorf((z - r) / CELL), z1 = (int)floorf((z + r) / CELL);
    for (int cz = z0; cz <= z1; ++cz) {
        for (int cx = x0; cx <= x1; ++cx) {
            if (!solid_cell(cx, cz)) continue;
            const float nx = clampf(x, cx * CELL, (cx + 1) * CELL);
            const float nz = clampf(z, cz * CELL, (cz + 1) * CELL);
            const float dx = x - nx, dz = z - nz;
            if (dx * dx + dz * dz < r * r) return true;
        }
    }
    return false;
}

/** Move a circle by (dx, dz), sliding along walls (axis separated). */
void move_circle(float& x, float& z, float dx, float dz, float r) {
    // Sub-steps keep fast moves (big dt) from tunnelling through a wall.
    const int steps = 1 + (int)(fmaxf(fabsf(dx), fabsf(dz)) / (r * 0.5f));
    const float sx = dx / steps, sz = dz / steps;
    for (int k = 0; k < steps; ++k) {
        if (!circle_blocked(x + sx, z, r)) x += sx;
        if (!circle_blocked(x, z + sz, r)) z += sz;
    }
}

/** Distance along (dx, dz) (unit) from (x, z) to the first solid cell, up to max_d. */
float ray_wall(float x, float z, float dx, float dz, float max_d) {
    const float step = 0.05f;
    for (float t = step; t < max_d; t += step) {
        if (solid_at(x + dx * t, z + dz * t)) return t;
    }
    return max_d;
}

bool line_of_sight(float ax, float az, float bx, float bz) {
    const float dx = bx - ax, dz = bz - az;
    const float d = sqrtf(dx * dx + dz * dz);
    if (d < 1e-3f) return true;
    return ray_wall(ax, az, dx / d, dz / d, d) >= d;
}

/* ------------------------------------------------------------------ */
/* Meshes                                                               */
/* ------------------------------------------------------------------ */

/** Cheap per-cell hash for color variation. */
uint32_t cell_hash(int x, int z) {
    uint32_t h = (uint32_t)(x * 73856093) ^ (uint32_t)(z * 19349663);
    h ^= h >> 13;
    h *= 0x5bd1e995u;
    return h ^ (h >> 15);
}

Rgb shade(Rgb c, float k) { return Rgb{c.r * k, c.g * k, c.b * k}; }

/** True if the cell is part of the exit room (behind the door): green tint. */
bool in_exit_area(int cx, int cz) { return cz >= 11 && cx >= 5; }

void build_level(void) {
    const Rgb wall_a = {0.42f, 0.46f, 0.55f}, wall_b = {0.36f, 0.40f, 0.48f};
    const Rgb wall_exit = {0.30f, 0.48f, 0.40f};
    const Rgb floor_a = {0.26f, 0.26f, 0.28f}, floor_b = {0.21f, 0.21f, 0.23f};
    const Rgb ceil_c = {0.16f, 0.17f, 0.20f}, lamp = {1.0f, 0.92f, 0.70f};
    const Rgb hazard = {0.85f, 0.65f, 0.10f};

    MeshBuilder b;
    for (int ch_z = 0; ch_z < CHUNKS; ++ch_z) {
        for (int ch_x = 0; ch_x < CHUNKS; ++ch_x) {
            for (int cz = ch_z * CHUNK; cz < (ch_z + 1) * CHUNK; ++cz) {
                for (int cx = ch_x * CHUNK; cx < (ch_x + 1) * CHUNK; ++cx) {
                    const char c = cell_at(cx, cz);
                    const float x0 = cx * CELL, x1 = x0 + CELL, z0 = cz * CELL, z1 = z0 + CELL;
                    const uint32_t h = cell_hash(cx, cz);
                    if (c == '#') {
                        // Only faces that look into an open cell.
                        Rgb col = (h & 1) ? wall_a : wall_b;
                        const int dirs[4][2] = {{1, 0}, {-1, 0}, {0, 1}, {0, -1}};
                        for (const auto& d : dirs) {
                            const int nx = cx + d[0], nz = cz + d[1];
                            if (cell_at(nx, nz) == '#') continue;
                            Rgb fc = in_exit_area(nx, nz) ? wall_exit : col;
                            if (cell_at(nx, nz) == 'D') fc = hazard; // door frame
                            const float fx = d[0] > 0 ? x1 : x0, fz = d[1] > 0 ? z1 : z0;
                            // Dark baseboard strip, then the wall panel.
                            const float ys[3] = {0.0f, BASE_H, WALL_H};
                            for (int band = 0; band < 2; ++band) {
                                const Rgb bc = band == 0 ? shade(fc, 0.45f) : fc;
                                const float ya = ys[band], yb = ys[band + 1];
                                if (d[0] != 0) {
                                    b.quad(v3(fx, ya, z0), v3(fx, ya, z1), v3(fx, yb, z1),
                                           v3(fx, yb, z0), bc, v3((float)d[0], 0, 0));
                                } else {
                                    b.quad(v3(x0, ya, fz), v3(x1, ya, fz), v3(x1, yb, fz),
                                           v3(x0, yb, fz), bc, v3(0, 0, (float)d[1]));
                                }
                            }
                        }
                        continue;
                    }
                    // Floor (checker) and ceiling (a lamp panel every few cells).
                    Rgb fl = ((cx + cz) & 1) ? floor_a : floor_b;
                    if (in_exit_area(cx, cz)) fl = shade(fl, 1.1f), fl.g += 0.05f;
                    if (c == 'X') fl = Rgb{0.15f, 0.75f, 0.30f};
                    b.quad(v3(x0, 0, z0), v3(x1, 0, z0), v3(x1, 0, z1), v3(x0, 0, z1), fl, v3(0, 1, 0));
                    const bool is_lamp = (h % 5) == 0;
                    b.quad(v3(x0, WALL_H, z0), v3(x1, WALL_H, z0), v3(x1, WALL_H, z1),
                           v3(x0, WALL_H, z1), is_lamp ? lamp : ceil_c, v3(0, -1, 0));
                }
            }
            S.chunk[ch_z][ch_x] = b.finish();
        }
    }
}

}  // namespace

/** Sentry robot (also used by the menu preview), front = +Z, hovers around y 0. */
Mesh build_sentry_mesh(Rgb top) {
    MeshBuilder b;
    const Rgb body = {0.30f, 0.31f, 0.35f}, dark = {0.14f, 0.14f, 0.16f};
    b.box2(v3(0, 0, 0), v3(0.62f, 0.44f, 0.56f), body, top);         // hull
    b.box(v3(0, -0.28f, 0), v3(0.30f, 0.12f, 0.30f), dark);            // thruster
    b.box(v3(0, 0.04f, 0.29f), v3(0.30f, 0.12f, 0.04f), Rgb{1.0f, 0.15f, 0.1f}); // eye
    b.box(v3(0.38f, 0.0f, 0.0f), v3(0.14f, 0.30f, 0.34f), dark);        // side pods
    b.box(v3(-0.38f, 0.0f, 0.0f), v3(0.14f, 0.30f, 0.34f), dark);
    b.box(v3(0.38f, -0.06f, 0.22f), v3(0.06f, 0.06f, 0.18f), body);     // guns
    b.box(v3(-0.38f, -0.06f, 0.22f), v3(0.06f, 0.06f, 0.18f), body);
    b.box(v3(0.12f, 0.32f, -0.12f), v3(0.03f, 0.22f, 0.03f), dark);     // antenna
    return b.finish();
}

/** The player's bolt gun, origin at the grip, barrel along +Z. */
Mesh build_bolt_gun_mesh(void) {
    MeshBuilder b;
    const Rgb metal = {0.40f, 0.42f, 0.47f}, dark = {0.13f, 0.13f, 0.15f};
    b.box2(v3(0, 0.0f, 0.05f), v3(0.035f, 0.035f, 0.10f), dark, metal);  // body
    b.box(v3(0, 0.003f, 0.12f), v3(0.018f, 0.018f, 0.05f), metal);       // barrel
    b.box(v3(0, -0.03f, 0.015f), v3(0.02f, 0.04f, 0.022f), dark);         // grip
    b.box(v3(0, 0.021f, 0.06f), v3(0.010f, 0.008f, 0.035f), Rgb{0.15f, 0.75f, 0.85f}); // energy cell
    return b.finish();
}

namespace {

void build_meshes(void) {
    build_level();
    MeshBuilder b;
    b.box2(v3(0, 0, 0), v3(1, 1, 1), Rgb{0.80f, 0.62f, 0.08f}, Rgb{0.95f, 0.80f, 0.15f});
    b.box(v3(0, 0.30f, 0.51f), v3(0.6f, 0.06f, 0.01f), Rgb{0.1f, 0.1f, 0.1f}); // stripes
    b.box(v3(0, 0.30f, -0.51f), v3(0.6f, 0.06f, 0.01f), Rgb{0.1f, 0.1f, 0.1f});
    S.door = b.finish(); // unit box, scaled per orientation
    S.robot = build_sentry_mesh(Rgb{1.0f, 0.55f, 0.12f});
    {
        MeshBuilder f;
        f.box(v3(0, 0, 0), v3(0.66f, 0.48f, 0.6f), Rgb{1.0f, 1.0f, 1.0f});
        S.robot_flash = f.finish();
    }
    b.box(v3(0, 0, 0), v3(0.14f, 0.14f, 0.14f), Rgb{1.0f, 0.45f, 0.1f});
    S.bolt = b.finish();
    S.gun = build_bolt_gun_mesh();
    b.pyramid(v3(0, 0, 0), 0.03f, 0.09f, Rgb{1.0f, 0.95f, 0.5f});
    S.muzzle = b.finish();
    b.box2(v3(0, 0, 0), v3(0.36f, 0.24f, 0.03f), Rgb{0.9f, 0.75f, 0.05f}, Rgb{1.0f, 0.9f, 0.2f});
    b.box(v3(0.08f, 0.04f, 0.02f), v3(0.12f, 0.05f, 0.01f), Rgb{0.2f, 0.2f, 0.2f});
    S.key_mesh = b.finish();
    b.box(v3(0, 0, 0), v3(0.36f, 0.3f, 0.36f), Rgb{0.9f, 0.92f, 0.95f});
    b.box(v3(0, 0, 0.185f), v3(0.18f, 0.06f, 0.01f), Rgb{0.9f, 0.1f, 0.1f});
    b.box(v3(0, 0, 0.185f), v3(0.06f, 0.18f, 0.01f), Rgb{0.9f, 0.1f, 0.1f});
    S.health_mesh = b.finish();
    b.box2(v3(0, 0, 0), v3(0.42f, 0.26f, 0.3f), Rgb{0.35f, 0.40f, 0.20f}, Rgb{0.2f, 0.85f, 1.0f});
    S.ammo_mesh = b.finish();
    b.ring(0.75f, 0.12f, 12, Rgb{0.2f, 1.0f, 0.45f}, Rgb{0.1f, 0.7f, 0.3f});
    S.exit_ring = b.finish();
    b.box(v3(0, 0, 0), v3(1, 1, 1), Rgb{1.0f, 0.75f, 0.2f});
    S.spark = b.finish();
    b.box(v3(0, 0, 0), v3(1, 1, 1), Rgb{0.35f, 0.36f, 0.4f});
    S.debris = b.finish();
}

void show_msg(const char* m, float t = 1.6f) {
    S.msg = m;
    S.msg_t = t;
}

void reset_level(void) {
    S.phase = Phase::Play;
    S.hp = PLAYER_HP;
    S.ammo = START_AMMO;
    S.kills = 0;
    S.has_key = false;
    S.door_open = 0.0f;
    S.vx = S.vz = 0.0f;
    S.fire_t = S.flash_t = S.recoil = S.hurt_t = 0.0f;
    S.walk_phase = S.time = S.end_t = S.turn_left = 0.0f;
    S.robot_count = S.item_count = 0;
    S.aim_on_robot = false;
    for (Bolt& bo : S.bolts) bo.live = false;
    for (int cz = 0; cz < MAP_H; ++cz) {
        for (int cx = 0; cx < MAP_W; ++cx) {
            const float x = cell_center(cx), z = cell_center(cz);
            switch (cell_at(cx, cz)) {
                case 'S':
                    S.px = x;
                    S.pz = z;
                    S.yaw = 0.0f; // facing +Z (down the map)
                    break;
                case 'E':
                    if (S.robot_count < MAX_ROBOTS) {
                        Robot& r = S.robots[S.robot_count++];
                        r = Robot{};
                        r.x = x;
                        r.z = z;
                        r.yaw = rng_float(-PI, PI);
                        r.hp = ROBOT_HP;
                        r.alive = true;
                        r.fire_t = rng_float(1.0f, 2.0f);
                        r.look_t = rng_float(0.0f, 0.25f);
                        r.bob = rng_float(0.0f, TAU);
                    }
                    break;
                case 'K': case 'H': case 'A':
                    if (S.item_count < MAX_ITEMS) {
                        const char c = cell_at(cx, cz);
                        S.items[S.item_count++] =
                            Item{x, z, c == 'K' ? ItemKind::Key : (c == 'H' ? ItemKind::Health : ItemKind::Ammo), false};
                    }
                    break;
                case 'D':
                    S.door_cx = cx;
                    S.door_cz = cz;
                    S.door_spans_x = cell_at(cx - 1, cz) == '#' && cell_at(cx + 1, cz) == '#';
                    break;
                case 'X':
                    S.exit_cx = cx;
                    S.exit_cz = cz;
                    break;
                default:
                    break;
            }
        }
    }
    S.robots_total = S.robot_count;
    show_msg("FIND THE YELLOW KEY", 3.0f);
}

void reactor_enter(bool) {
    build_meshes();
    reset_level();
}

/* ------------------------------------------------------------------ */
/* Update                                                               */
/* ------------------------------------------------------------------ */

void damage_player(int amount) {
    if (S.phase != Phase::Play) return;
    S.hp -= amount;
    S.hurt_t = 0.35f;
    if (S.hp <= 0) {
        S.hp = 0;
        S.phase = Phase::Dead;
        S.end_t = 0.0f;
    }
}

void fire_bolt(const Robot& r) {
    for (Bolt& bo : S.bolts) {
        if (bo.live) continue;
        const float dx = S.px - r.x, dz = S.pz - r.z;
        const float d = sqrtf(dx * dx + dz * dz);
        if (d < 1e-3f) return;
        bo = Bolt{r.x + dx / d * 0.45f, 0.95f, r.z + dz / d * 0.45f, dx / d * BOLT_SPEED,
                  dz / d * BOLT_SPEED, true};
        return;
    }
}

void player_shoot(void) {
    S.fire_t = FIRE_COOLDOWN;
    S.flash_t = 0.06f;
    S.recoil = 1.0f;
    --S.ammo;
    const float fx = sinf(S.yaw), fz = cosf(S.yaw);
    const float wall = ray_wall(S.px, S.pz, fx, fz, 30.0f);
    int best = -1;
    float best_t = wall;
    for (int k = 0; k < S.robot_count; ++k) {
        const Robot& r = S.robots[k];
        if (!r.alive) continue;
        const float dx = r.x - S.px, dz = r.z - S.pz;
        const float t = dx * fx + dz * fz;                // along the aim
        const float perp = fabsf(dx * fz - dz * fx);      // sideways miss distance
        if (t > 0.0f && t < best_t && perp < ROBOT_R + 0.1f) {
            best = k;
            best_t = t;
        }
    }
    const esr_vec3_t hit = v3(S.px + fx * (best_t - 0.1f), EYE_H - 0.1f, S.pz + fz * (best_t - 0.1f));
    if (best < 0) {
        fx_burst(hit, &S.spark, 4, 2.5f, 0.3f, 0.06f);
        return;
    }
    Robot& r = S.robots[best];
    r.hit_t = 0.12f;
    r.alert = true;
    if (--r.hp <= 0) {
        r.alive = false;
        ++S.kills;
        fx_burst(v3(r.x, 1.0f, r.z), &S.spark, 10, 4.0f, 0.7f, 0.10f);
        fx_burst(v3(r.x, 1.0f, r.z), &S.debris, 8, 3.0f, 1.2f, 0.14f);
    } else {
        fx_burst(hit, &S.spark, 5, 3.0f, 0.3f, 0.07f);
    }
}

void update_robots(float dt) {
    for (int k = 0; k < S.robot_count; ++k) {
        Robot& r = S.robots[k];
        if (!r.alive) continue;
        r.bob += dt * 2.5f;
        r.hit_t -= dt;
        const float dx = S.px - r.x, dz = S.pz - r.z;
        const float d = sqrtf(dx * dx + dz * dz);
        // Sight checks are a ray march: a few times per second is plenty.
        r.look_t -= dt;
        if (r.look_t <= 0.0f) {
            r.look_t = 0.25f;
            r.los = d < ROBOT_SIGHT && line_of_sight(r.x, r.z, S.px, S.pz);
            if (r.los) r.alert = true;
            if (d > ROBOT_SIGHT + 3.0f) r.alert = false;
        }
        if (!r.alert || S.phase != Phase::Play) {
            r.yaw = wrap_pi(r.yaw + dt * 0.5f); // idle scan
            continue;
        }
        r.yaw = turn_towards(r.yaw, atan2f(dx, dz), 3.0f * dt);
        if (d > 1e-3f) {
            // Close in (or back off) to a comfortable range, weaving sideways.
            float sp = 0.0f;
            if (d > ROBOT_KEEP + 0.5f) sp = ROBOT_SPEED;
            else if (d < ROBOT_KEEP - 0.8f) sp = -ROBOT_SPEED * 0.6f;
            const float weave = sinf(r.bob * 0.7f) * 0.6f * ROBOT_SPEED;
            const float ux = dx / d, uz = dz / d;
            move_circle(r.x, r.z, (ux * sp + uz * weave) * dt, (uz * sp - ux * weave) * dt, ROBOT_R);
        }
        r.fire_t -= dt;
        if (r.fire_t <= 0.0f && r.los && d < ROBOT_SIGHT - 2.0f) {
            fire_bolt(r);
            r.fire_t = rng_float(1.6f, 2.6f);
        }
    }
    // Robots must not overlap the player.
    for (int k = 0; k < S.robot_count; ++k) {
        Robot& r = S.robots[k];
        if (!r.alive) continue;
        const float dx = r.x - S.px, dz = r.z - S.pz, min_d = ROBOT_R + PLAYER_R;
        const float d2 = dx * dx + dz * dz;
        if (d2 < min_d * min_d && d2 > 1e-6f) {
            const float d = sqrtf(d2), push = (min_d - d);
            move_circle(r.x, r.z, dx / d * push, dz / d * push, ROBOT_R);
        }
    }
}

void update_bolts(float dt) {
    for (Bolt& bo : S.bolts) {
        if (!bo.live) continue;
        bo.x += bo.vx * dt;
        bo.z += bo.vz * dt;
        if (solid_at(bo.x, bo.z)) {
            bo.live = false;
            fx_burst(v3(bo.x - bo.vx * dt, bo.y, bo.z - bo.vz * dt), &S.spark, 3, 2.0f, 0.25f, 0.05f);
            continue;
        }
        const float dx = bo.x - S.px, dz = bo.z - S.pz;
        if (dx * dx + dz * dz < (PLAYER_R + 0.1f) * (PLAYER_R + 0.1f)) {
            bo.live = false;
            damage_player(BOLT_DAMAGE);
        }
    }
}

void update_pickups(void) {
    for (int k = 0; k < S.item_count; ++k) {
        Item& it = S.items[k];
        if (it.taken) continue;
        const float dx = it.x - S.px, dz = it.z - S.pz;
        if (dx * dx + dz * dz > 0.8f * 0.8f) continue;
        switch (it.kind) {
            case ItemKind::Key:
                it.taken = true;
                S.has_key = true;
                show_msg("YELLOW KEY! FIND THE DOOR");
                break;
            case ItemKind::Health:
                if (S.hp >= PLAYER_HP) break; // leave it for later
                it.taken = true;
                S.hp = S.hp + 35 > PLAYER_HP ? PLAYER_HP : S.hp + 35;
                show_msg("+35 HEALTH");
                break;
            case ItemKind::Ammo:
                if (S.ammo >= MAX_AMMO) break;
                it.taken = true;
                S.ammo = S.ammo + 30 > MAX_AMMO ? MAX_AMMO : S.ammo + 30;
                show_msg("+30 AMMO");
                break;
        }
    }
}

void update_door(float dt) {
    const float dx = cell_center(S.door_cx) - S.px, dz = cell_center(S.door_cz) - S.pz;
    const bool near = dx * dx + dz * dz < 2.6f * 2.6f;
    if (near && S.has_key) {
        S.door_open = approachf(S.door_open, 1.0f, dt * 1.2f);
    } else if (near && !S.has_key && S.msg_t <= 0.0f) {
        show_msg("NEED THE YELLOW KEY", 1.2f);
    }
}

void reactor_update(const Input& in, float dt) {
    const Pad& L = in.p[0];
    const Pad& R = in.p[1];
    S.time += dt;
    S.msg_t -= dt;
    S.flash_t -= dt;
    S.hurt_t -= dt;
    S.recoil = approachf(S.recoil, 0.0f, dt * 6.0f);
    fx_update(dt);

    if (S.phase != Phase::Play) {
        S.end_t += dt;
        update_robots(dt); // idle animation
        if (S.end_t > 1.0f && (L.pressed || R.pressed)) reset_level();
        return;
    }

    // Turn: right stick X (squared response for fine aim), left button = 180.
    if (L.pressed) S.turn_left = PI;
    float turn = R.x * fabsf(R.x) * TURN_RATE * dt;
    if (S.turn_left > 0.0f) {
        const float step = fminf(S.turn_left, 9.0f * dt);
        S.turn_left -= step;
        turn += step;
    }
    S.yaw = wrap_pi(S.yaw - turn); // stick right = turn right

    // Walk / strafe relative to the view.
    const float fx = sinf(S.yaw), fz = cosf(S.yaw);
    const float rx = -fz, rz = fx;
    float mx = fx * L.y + rx * L.x, mz = fz * L.y + rz * L.x;
    const float ml = sqrtf(mx * mx + mz * mz);
    if (ml > 1.0f) mx /= ml, mz /= ml;
    const float k = smooth_k(12.0f, dt);
    S.vx = lerpf(S.vx, mx * WALK, k);
    S.vz = lerpf(S.vz, mz * WALK, k);
    move_circle(S.px, S.pz, S.vx * dt, S.vz * dt, PLAYER_R);
    S.walk_phase += sqrtf(S.vx * S.vx + S.vz * S.vz) * dt * 3.2f;

    S.fire_t -= dt;
    if (R.down && S.fire_t <= 0.0f) {
        if (S.ammo > 0) player_shoot();
        else if (R.pressed) show_msg("NO AMMO!", 1.0f);
    }

    update_door(dt);
    update_pickups();
    update_robots(dt);
    update_bolts(dt);

    // Crosshair turns red when a robot is in the line of fire.
    S.aim_on_robot = false;
    const float wall = ray_wall(S.px, S.pz, fx, fz, 20.0f);
    for (int i = 0; i < S.robot_count; ++i) {
        const Robot& r = S.robots[i];
        if (!r.alive) continue;
        const float dx = r.x - S.px, dz = r.z - S.pz;
        const float t = dx * fx + dz * fz;
        if (t > 0.0f && t < wall && fabsf(dx * fz - dz * fx) < ROBOT_R + 0.1f) S.aim_on_robot = true;
    }

    if ((int)floorf(S.px / CELL) == S.exit_cx && (int)floorf(S.pz / CELL) == S.exit_cz) {
        S.phase = Phase::Won;
        S.end_t = 0.0f;
    }
}

/* ------------------------------------------------------------------ */
/* Render                                                               */
/* ------------------------------------------------------------------ */

void reactor_render(void) {
    SceneStyle st = {};
    st.sky = Rgb{0.015f, 0.015f, 0.03f}; // fog = darkness
    st.sun_x = 0.35f; st.sun_y = 0.85f; st.sun_z = 0.45f;
    st.diffuse = 0.5f; st.ambient = 0.38f;
    st.fog = true; st.fog_start = 2.0f; st.fog_end = VIEW_DIST - 2.0f;
    st.interp = ESR_INTERP_SCREEN_SPACE;
    scene_begin(st);

    const float fx = sinf(S.yaw), fz = cosf(S.yaw);
    const float bob = (S.phase == Phase::Play) ? sinf(S.walk_phase) * 0.035f : 0.0f;
    const float eye_y = (S.phase == Phase::Dead) ? lerpf(EYE_H, 0.35f, clampf(S.end_t * 2.0f, 0, 1))
                                                  : EYE_H + bob;
    const esr_vec3_t eye = v3(S.px, eye_y, S.pz);
    cam_set(eye, v3(S.px + fx, eye_y - 0.02f, S.pz + fz), 72.0f, 0.06f, VIEW_DIST + 1.0f);

    // Level chunks within view distance (the frustum test drops the rest).
    const float chunk_size = CHUNK * CELL;
    for (int cz = 0; cz < CHUNKS; ++cz) {
        for (int cx = 0; cx < CHUNKS; ++cx) {
            const float ccx = (cx + 0.5f) * chunk_size, ccz = (cz + 0.5f) * chunk_size;
            const float dx = ccx - S.px, dz = ccz - S.pz;
            const float reach = VIEW_DIST + chunk_size * 0.75f;
            if (dx * dx + dz * dz > reach * reach) continue;
            draw(S.chunk[cz][cx], esr_mat4_identity());
        }
    }

    // Door: slides up into the ceiling.
    {
        const float lift = S.door_open * (WALL_H - 0.15f);
        const esr_vec3_t size = S.door_spans_x ? v3(CELL, WALL_H, 0.25f) : v3(0.25f, WALL_H, CELL);
        if (S.door_open < 0.999f)
            draw(S.door, xform(v3(cell_center(S.door_cx), WALL_H * 0.5f + lift, cell_center(S.door_cz)),
                               0, 0, 0, size));
    }

    // Exit marker.
    draw(S.exit_ring, xform(v3(cell_center(S.exit_cx), 1.0f + 0.1f * sinf(S.time * 2.0f),
                               cell_center(S.exit_cz)), S.time * 1.5f, 0, 0, v3(1, 1, 1)));

    // Items.
    for (int k = 0; k < S.item_count; ++k) {
        const Item& it = S.items[k];
        if (it.taken) continue;
        const float y = 0.55f + 0.08f * sinf(S.time * 3.0f + k);
        const Mesh& m = it.kind == ItemKind::Key ? S.key_mesh
                        : (it.kind == ItemKind::Health ? S.health_mesh : S.ammo_mesh);
        draw(m, xform_y(v3(it.x, y, it.z), S.time * 1.8f + k, 1.0f));
    }

    // Robots.
    for (int k = 0; k < S.robot_count; ++k) {
        const Robot& r = S.robots[k];
        if (!r.alive) continue;
        const esr_mat4_t w = xform_y(v3(r.x, 1.0f + 0.08f * sinf(r.bob), r.z), r.yaw, 1.0f);
        draw(r.hit_t > 0.0f ? S.robot_flash : S.robot, w);
    }

    for (const Bolt& bo : S.bolts)
        if (bo.live) draw(S.bolt, xform(v3(bo.x, bo.y, bo.z), S.time * 9.0f, S.time * 7.0f, 0, v3(1, 1, 1)));

    fx_draw();

    // First-person gun, in front of the eye (closer than any wall can be).
    if (S.phase != Phase::Dead) {
        const float rx = -fz, rz = fx;
        const float kick = S.recoil * 0.025f;
        const float sway = sinf(S.walk_phase * 0.5f) * 0.006f;
        const esr_vec3_t gp = v3(S.px + fx * (0.12f - kick) + rx * (0.045f + sway),
                                 eye_y - 0.052f + bob * 0.3f + fabsf(sway) * 0.5f,
                                 S.pz + fz * (0.12f - kick) + rz * (0.045f + sway));
        draw(S.gun, xform(gp, S.yaw, -S.recoil * 0.25f, 0, v3(1, 1, 1)));
        if (S.flash_t > 0.0f) {
            const esr_vec3_t mp = v3(gp.x + fx * 0.15f, gp.y + 0.003f, gp.z + fz * 0.15f);
            draw(S.muzzle, xform(mp, S.yaw, PI * 0.5f, S.time * 30.0f, v3(0.7f, 0.7f, 0.7f)));
        }
    }

    // HUD.
    char buf[32];
    if (S.phase == Phase::Play) {
        const Rgb8 ch = S.aim_on_robot ? C_P1 : C_WHITE;
        hud_rect(GAME_W / 2 - 3, GAME_H / 2, 2, 1, ch);
        hud_rect(GAME_W / 2 + 2, GAME_H / 2, 2, 1, ch);
        hud_rect(GAME_W / 2, GAME_H / 2 - 3, 1, 2, ch);
        hud_rect(GAME_W / 2, GAME_H / 2 + 2, 1, 2, ch);
    }
    if (S.hurt_t > 0.0f) { // red edges when hit
        const Rgb8 red = {200, 20, 20};
        const int t = 3;
        hud_rect(0, 0, GAME_W, t, red);
        hud_rect(0, GAME_H - t, GAME_W, t, red);
        hud_rect(0, 0, t, GAME_H, red);
        hud_rect(GAME_W - t, 0, t, GAME_H, red);
    }

    hud_shade(0, GAME_H - 13, GAME_W, 13, 110);
    const float hp = (float)S.hp / PLAYER_HP;
    const Rgb8 hp_c = hp > 0.5f ? C_GREEN : (hp > 0.25f ? C_YELLOW : C_P1);
    hud_text(3, GAME_H - 10, "HP", C_GRAY, 1);
    hud_bar(16, GAME_H - 10, 40, 7, hp, hp_c);
    snprintf(buf, sizeof(buf), "AMMO %d", S.ammo);
    hud_text(62, GAME_H - 10, buf, S.ammo > 0 ? C_WHITE : C_P1, 1);
    if (S.has_key) hud_rect(110, GAME_H - 10, 8, 7, C_YELLOW);
    snprintf(buf, sizeof(buf), "%d/%d", S.kills, S.robots_total);
    hud_text(GAME_W - 3 - hud_text_width(buf, 1), GAME_H - 10, buf, C_P2, 1);

    if (S.msg_t > 0.0f && S.phase == Phase::Play) hud_text_center(GAME_W / 2, 30, S.msg, C_YELLOW, 1);

    if (S.phase == Phase::Dead) {
        hud_banner("YOU DIED", C_P1, "BUTTON: TRY AGAIN");
    } else if (S.phase == Phase::Won) {
        snprintf(buf, sizeof(buf), "TIME %.1f  ROBOTS %d/%d", (double)S.time, S.kills, S.robots_total);
        hud_banner("REACTOR SAFE!", C_GREEN, buf);
        if (S.end_t > 1.0f) hud_text_center(GAME_W / 2, 112, "BUTTON: PLAY AGAIN", C_WHITE, 1);
    }
}

void reactor_status(game_status_t* out) {
    out->score[0] = S.kills;
    out->score[1] = S.hp;
    out->match_over = (S.phase != Phase::Play);
    out->winner = S.phase == Phase::Won ? 0 : (S.phase == Phase::Dead ? 1 : -1);
}

}  // namespace

/* Test hooks (tests/test_games.cpp). Not part of game.h. */
extern "C" void reactor_debug_get(float* x, float* z, float* yaw, int* ammo, bool* has_key, float* door) {
    *x = S.px;
    *z = S.pz;
    *yaw = S.yaw;
    *ammo = S.ammo;
    *has_key = S.has_key;
    *door = S.door_open;
}

extern "C" void reactor_debug_teleport(float x, float z, float yaw) {
    S.px = x;
    S.pz = z;
    S.yaw = yaw;
    S.vx = S.vz = 0.0f;
}

const GameDef GAME_DEF_REACTOR = {"REACTOR RUN", false, reactor_enter, reactor_update,
                                  reactor_render, reactor_status};
