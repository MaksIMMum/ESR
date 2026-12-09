/**
 * engine.h - tiny shared game engine used by every ESR Arcade game.
 *
 * Internal to games/: math helpers, processed input (button edges), a
 * procedural mesh builder backed by one shared pool, a camera + draw helper,
 * a 2D HUD (text / rectangles drawn straight into the RGB888 frame) and a
 * small particle system. All 3D rendering goes through esr/esr.h only.
 */
#ifndef ESR_GAMES_ENGINE_H
#define ESR_GAMES_ENGINE_H

#include <math.h>
#include <stdint.h>

#include "esr/esr.h"
#include "game.h"

/* ------------------------------------------------------------------ */
/* Math                                                                 */
/* ------------------------------------------------------------------ */

static constexpr float PI = 3.14159265f;
static constexpr float TAU = 6.28318531f;

struct Rgb { float r, g, b; };

inline esr_vec3_t v3(float x, float y, float z) { return esr_vec3_t{x, y, z}; }
inline esr_vec3_t v3_add(esr_vec3_t a, esr_vec3_t b) { return v3(a.x + b.x, a.y + b.y, a.z + b.z); }
inline esr_vec3_t v3_sub(esr_vec3_t a, esr_vec3_t b) { return v3(a.x - b.x, a.y - b.y, a.z - b.z); }
inline esr_vec3_t v3_scale(esr_vec3_t a, float s) { return v3(a.x * s, a.y * s, a.z * s); }
inline float v3_dot(esr_vec3_t a, esr_vec3_t b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
inline float v3_len(esr_vec3_t a) { return sqrtf(v3_dot(a, a)); }
inline esr_vec3_t v3_lerp(esr_vec3_t a, esr_vec3_t b, float t) {
    return v3(a.x + (b.x - a.x) * t, a.y + (b.y - a.y) * t, a.z + (b.z - a.z) * t);
}

inline float clampf(float v, float lo, float hi) { return v < lo ? lo : (v > hi ? hi : v); }
inline float lerpf(float a, float b, float t) { return a + (b - a) * t; }
inline float minf(float a, float b) { return a < b ? a : b; }
inline float maxf(float a, float b) { return a > b ? a : b; }
/** Move v towards target by at most step. */
inline float approachf(float v, float target, float step) {
    if (v < target) return minf(v + step, target);
    return maxf(v - step, target);
}
/** Wrap an angle to (-PI, PI]. */
inline float wrap_pi(float a) {
    while (a > PI) a -= TAU;
    while (a <= -PI) a += TAU;
    return a;
}
/** Rotate angle a towards b by at most step radians. */
inline float turn_towards(float a, float b, float step) {
    const float d = wrap_pi(b - a);
    if (fabsf(d) <= step) return b;
    return wrap_pi(a + (d > 0.0f ? step : -step));
}
/** Frame-rate independent exponential smoothing factor. */
inline float smooth_k(float rate, float dt) { return 1.0f - expf(-rate * dt); }

/** Small deterministic PRNG (xorshift32). */
uint32_t rng_u32(void);
void     rng_seed(uint32_t seed);
float    rng_float(float lo, float hi);

/* ------------------------------------------------------------------ */
/* Input                                                                */
/* ------------------------------------------------------------------ */

struct Pad {
    float x, y;    /* stick, -1..1 (y up = +1) */
    bool  down;    /* button held               */
    bool  pressed; /* button went down this frame */
};

struct Input {
    Pad p[2];
};

/** Stick magnitude clamped to 1. */
inline float pad_mag(const Pad& p) { return minf(sqrtf(p.x * p.x + p.y * p.y), 1.0f); }

/* ------------------------------------------------------------------ */
/* Meshes                                                               */
/* ------------------------------------------------------------------ */

struct Mesh {
    const esr_vertex_t* v;
    uint32_t            vc;
    const uint16_t*     i;
    uint32_t            ic;
    esr_vec3_t          center; /* object-space bounding sphere, used to skip */
    float               radius; /* draws that are completely outside the view */
};

/** Fill m.center / m.radius from its vertices. */
void mesh_compute_bounds(Mesh& m);

/** Allocate the shared pool (once). */
bool mesh_pool_init(void);
/** Free every mesh built so far (call when a game starts). */
void mesh_pool_reset(void);

/**
 * Builds meshes into the shared pool. Faces get outward-facing CCW winding
 * automatically from an "outward" hint, so the global light shades them right.
 * finish() returns everything added to the pool since the previous finish()
 * of any builder, so builders may be nested (e.g. calling build_tank_mesh()
 * between two finish() calls of another builder).
 *
 *   MeshBuilder b;
 *   b.box(v3(0,0.5f,0), v3(1,1,1), {1,0,0});
 *   Mesh m = b.finish();
 */
struct MeshBuilder {

    void tri(esr_vec3_t a, esr_vec3_t b, esr_vec3_t c, Rgb col, esr_vec3_t outward);
    void quad(esr_vec3_t a, esr_vec3_t b, esr_vec3_t c, esr_vec3_t d, Rgb col, esr_vec3_t outward);
    /** Axis-aligned box: center + full size. Optional separate top color. */
    void box(esr_vec3_t center, esr_vec3_t size, Rgb col);
    void box2(esr_vec3_t center, esr_vec3_t size, Rgb side, Rgb top);
    /** Vertical cylinder (y from y0 to y1), seg segments; top color + side color. */
    void cylinder(float cx, float cz, float r, float y0, float y1, int seg, Rgb side, Rgb top);
    /** Square-section ring in the XY plane (gate), centered at origin, facing +-Z. */
    void ring(float radius, float thickness, int seg, Rgb a, Rgb b);
    /** Four-sided pyramid (tree crown / spike). */
    void pyramid(esr_vec3_t base_center, float half, float height, Rgb col);
    /** Flat XZ grid of tiles at height y, checker colored. */
    void checker(float x0, float z0, float tile, int nx, int nz, float y, Rgb a, Rgb b);

    Mesh finish();
};

/**
 * Copy an asset mesh into the pool, repainting every "mostly red" vertex
 * (the car body paint) with `paint`, keeping its brightness.
 */
Mesh mesh_repaint_red(const Mesh& src, Rgb paint);

/* ------------------------------------------------------------------ */
/* Camera & drawing (esr.h only)                                        */
/* ------------------------------------------------------------------ */

struct SceneStyle {
    Rgb   sky;
    float sun_x, sun_y, sun_z;
    float diffuse, ambient;
    bool  fog;
    float fog_start, fog_end;
    esr_interp_mode_t interp;
};

/** Clear color + depth and apply light / fog / pipeline state. */
void scene_begin(const SceneStyle& s);
/** Set the camera for following draws. fov in degrees. */
void cam_set(esr_vec3_t eye, esr_vec3_t target, float fov_deg, float near_z, float far_z);
/** World matrix: translate * rotY(yaw) * rotX(pitch) * rotZ(roll) * scale. */
esr_mat4_t xform(esr_vec3_t pos, float yaw, float pitch, float roll, esr_vec3_t scale);
inline esr_mat4_t xform_y(esr_vec3_t pos, float yaw, float s) {
    return xform(pos, yaw, 0.0f, 0.0f, v3(s, s, s));
}
/**
 * Draw a mesh with a world matrix. Returns pixels written. Meshes whose
 * bounding sphere is completely outside the view frustum are skipped without
 * touching the pipeline (they could not write a pixel with the LESS depth test).
 */
uint32_t draw(const Mesh& m, const esr_mat4_t& world);
/** Per-frame draw statistics (reset by games_frame()). */
struct DrawStats { uint32_t triangles, pixels, calls, culled; };

/*
 * Frame recording for multi-core rendering. Between rec_begin() and rec_end()
 * scene_begin / draw / hud_* are recorded instead of drawn (draw() returns 0).
 * rec_replay() then draws the recorded frame with the calling thread's ESR
 * context, HUD limited to the rows [row_lo, row_hi) and the row bands (same
 * rules as esr_set_row_range / esr_set_row_bands), and returns the pixels
 * written. Several threads may replay concurrently.
 */
void     rec_begin(void);
void     rec_end(void);
uint32_t rec_replay(int row_lo, int row_hi, int band_rows, int band_count, int band_index);
uint32_t rec_dropped(void); /* commands lost to a failed allocation this frame */
size_t   rec_bytes(void);   /* size of the recorded frame */
extern DrawStats g_draw_stats;

/** Project a world point to screen pixels. False if behind the camera. */
bool cam_project(esr_vec3_t p, int* sx, int* sy);

/* ------------------------------------------------------------------ */
/* HUD (2D, drawn into the frame after the 3D scene)                    */
/* ------------------------------------------------------------------ */

struct Rgb8 { uint8_t r, g, b; };

static constexpr Rgb8 C_WHITE  = {255, 255, 255};
static constexpr Rgb8 C_YELLOW = {255, 220, 60};
static constexpr Rgb8 C_GRAY   = {150, 160, 175};
static constexpr Rgb8 C_P1     = {255, 90, 80};   /* player 1: red  */
static constexpr Rgb8 C_P2     = {80, 170, 255};  /* player 2: blue */
static constexpr Rgb8 C_GREEN  = {110, 230, 120};

static constexpr Rgb P1_RGB = {0.92f, 0.20f, 0.18f};
static constexpr Rgb P2_RGB = {0.18f, 0.45f, 0.95f};

void hud_set_target(uint8_t* color, bool rgb565);
int  hud_text_width(const char* s, int scale);
/** Text with a 1-pixel dark drop shadow. */
void hud_text(int x, int y, const char* s, Rgb8 c, int scale);
void hud_text_center(int cx, int y, const char* s, Rgb8 c, int scale);
void hud_rect(int x, int y, int w, int h, Rgb8 c);
/** Darken a rectangle (0 = black, 256 = unchanged). */
void hud_shade(int x, int y, int w, int h, int factor);
void hud_bar(int x, int y, int w, int h, float frac, Rgb8 c);
/** Big centered message with an optional subtitle on a dark band. */
void hud_banner(const char* title, Rgb8 c, const char* sub);

/* ------------------------------------------------------------------ */
/* Particles                                                            */
/* ------------------------------------------------------------------ */

void fx_reset(void);
/** Spawn count cubes of mesh m at pos flying outward. */
void fx_burst(esr_vec3_t pos, const Mesh* m, int count, float speed, float life, float size);
void fx_update(float dt);
void fx_draw(void);

/* ------------------------------------------------------------------ */
/* Shared assets (assets.cpp) and the game table (games.cpp)            */
/* ------------------------------------------------------------------ */

extern const Mesh ASSET_CAR;   /* sports car, front = +Z, 2.2 long, y -0.26..0.3 */

struct GameDef {
    const char* name;
    bool        two_player;
    void (*enter)(bool vs_cpu);
    void (*update)(const Input& in, float dt);
    void (*render)(void);
    void (*status)(game_status_t* out); /* score / match_over / winner (may be null) */
};

extern const GameDef GAME_DEF_MENU;
extern const GameDef GAME_DEF_SUMO;
extern const GameDef GAME_DEF_TANKS;
extern const GameDef GAME_DEF_HOCKEY;
extern const GameDef GAME_DEF_DRONE;
extern const GameDef GAME_DEF_REACTOR;

/** Shared procedural models (built into the current pool). */
Mesh build_tank_mesh(Rgb body);   /* tanks.cpp,  front = +Z */
Mesh build_mallet_mesh(Rgb body); /* hockey.cpp, radius 0.5 */
/** Low-poly quad-copter (~150 tris, front = +Z, ~1.6 wide) and one propeller. */
struct DroneMeshes { Mesh body, prop; };
DroneMeshes build_drone_meshes(void);                    /* drone.cpp */
/** Draw the drone at `world`, propellers spun by angle `spin`. */
void draw_drone(const DroneMeshes& m, const esr_mat4_t& world, float spin);
Mesh build_sentry_mesh(Rgb top);  /* reactor.cpp, hover robot, front = +Z */
Mesh build_bolt_gun_mesh(void);   /* reactor.cpp, first-person gun, barrel +Z */

/** Request a game switch at the end of this frame. */
void games_switch(game_id_t id, bool vs_cpu);

/* ------------------------------------------------------------------ */
/* Shared match flow helpers                                            */
/* ------------------------------------------------------------------ */

/** Draw "3 / 2 / 1 / GO!" for a countdown timer that runs from 3.x down. */
void hud_countdown(float t);

/** Simple CPU stick: steer towards a world-space XZ direction (camera facing -Z). */
inline void stick_towards(Pad& p, float dx, float dz, float strength) {
    const float l = sqrtf(dx * dx + dz * dz);
    if (l < 1e-4f) { p.x = p.y = 0.0f; return; }
    p.x = dx / l * strength;
    p.y = -dz / l * strength;
}

#endif /* ESR_GAMES_ENGINE_H */
