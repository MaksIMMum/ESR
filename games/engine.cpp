/**
 * engine.cpp - shared helpers for the ESR Arcade games (see engine.h).
 */
#include "engine.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esr/esr_font.hpp" /* only for the ESR_FONT_5X7 glyph table */

/* ------------------------------------------------------------------ */
/* PRNG                                                                 */
/* ------------------------------------------------------------------ */

static uint32_t s_rng = 0x12345678u;

void rng_seed(uint32_t seed) { s_rng = seed ? seed : 0x9E3779B9u; }

uint32_t rng_u32(void) {
    uint32_t x = s_rng;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    s_rng = x;
    return x;
}

float rng_float(float lo, float hi) {
    return lo + (hi - lo) * (float)(rng_u32() & 0xFFFFFF) / (float)0xFFFFFF;
}

/* ------------------------------------------------------------------ */
/* Mesh pool                                                            */
/* ------------------------------------------------------------------ */

/* One shared pool, reset whenever a game starts. Allocated with malloc so on
 * the ESP32-S3 (> CONFIG_SPIRAM_MALLOC_ALWAYSINTERNAL bytes) it lands in PSRAM
 * and leaves the fast internal SRAM to the frame / depth / DMA buffers. */
static constexpr uint32_t POOL_VERTS = 4096;   /* 96 KB  */
static constexpr uint32_t POOL_INDICES = 12288; /* 24 KB  */

static esr_vertex_t* s_pool_v = nullptr;
static uint16_t*     s_pool_i = nullptr;
static uint32_t      s_vc = 0, s_ic = 0;
static uint32_t      s_mesh_v0 = 0, s_mesh_i0 = 0; /* start of the mesh being built */
static bool          s_overflow_reported = false;

bool mesh_pool_init(void) {
    if (s_pool_v) return true;
    s_pool_v = (esr_vertex_t*)malloc(POOL_VERTS * sizeof(esr_vertex_t));
    s_pool_i = (uint16_t*)malloc(POOL_INDICES * sizeof(uint16_t));
    if (!s_pool_v || !s_pool_i) {
        free(s_pool_v);
        free(s_pool_i);
        s_pool_v = nullptr;
        s_pool_i = nullptr;
        return false;
    }
    return true;
}

void mesh_pool_reset(void) {
    s_vc = s_ic = 0;
    s_mesh_v0 = s_mesh_i0 = 0;
}

static bool pool_has_room(uint32_t verts, uint32_t indices) {
    if (s_vc + verts <= POOL_VERTS && s_ic + indices <= POOL_INDICES) return true;
    if (!s_overflow_reported) {
        printf("[games] mesh pool overflow (%u verts, %u indices used)\n",
               (unsigned)s_vc, (unsigned)s_ic);
        s_overflow_reported = true;
    }
    return false;
}

static esr_vec3_t cross3(esr_vec3_t a, esr_vec3_t b) {
    return v3(a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x);
}

static void put_vertex(esr_vec3_t p, Rgb c) {
    esr_vertex_t& v = s_pool_v[s_vc++];
    v.position = p;
    v.color = v3(c.r, c.g, c.b);
}

void MeshBuilder::tri(esr_vec3_t a, esr_vec3_t b, esr_vec3_t c, Rgb col, esr_vec3_t outward) {
    if (!pool_has_room(3, 3)) return;
    const esr_vec3_t n = cross3(v3_sub(b, a), v3_sub(c, a));
    if (v3_dot(n, outward) < 0.0f) {
        const esr_vec3_t t = b;
        b = c;
        c = t;
    }
    const uint16_t base = (uint16_t)(s_vc - s_mesh_v0);
    put_vertex(a, col);
    put_vertex(b, col);
    put_vertex(c, col);
    s_pool_i[s_ic++] = base;
    s_pool_i[s_ic++] = (uint16_t)(base + 1);
    s_pool_i[s_ic++] = (uint16_t)(base + 2);
}

void MeshBuilder::quad(esr_vec3_t a, esr_vec3_t b, esr_vec3_t c, esr_vec3_t d, Rgb col,
                       esr_vec3_t outward) {
    if (!pool_has_room(4, 6)) return;
    const esr_vec3_t n = cross3(v3_sub(b, a), v3_sub(c, a));
    if (v3_dot(n, outward) < 0.0f) {
        const esr_vec3_t t = b;
        b = d;
        d = t;
    }
    const uint16_t base = (uint16_t)(s_vc - s_mesh_v0);
    put_vertex(a, col);
    put_vertex(b, col);
    put_vertex(c, col);
    put_vertex(d, col);
    const uint16_t idx[6] = {0, 1, 2, 0, 2, 3};
    for (int k = 0; k < 6; ++k) s_pool_i[s_ic++] = (uint16_t)(base + idx[k]);
}

void MeshBuilder::box(esr_vec3_t c, esr_vec3_t s, Rgb col) { box2(c, s, col, col); }

void MeshBuilder::box2(esr_vec3_t c, esr_vec3_t s, Rgb side, Rgb top) {
    const float x0 = c.x - s.x * 0.5f, x1 = c.x + s.x * 0.5f;
    const float y0 = c.y - s.y * 0.5f, y1 = c.y + s.y * 0.5f;
    const float z0 = c.z - s.z * 0.5f, z1 = c.z + s.z * 0.5f;
    quad(v3(x0, y1, z0), v3(x1, y1, z0), v3(x1, y1, z1), v3(x0, y1, z1), top, v3(0, 1, 0));
    quad(v3(x0, y0, z0), v3(x1, y0, z0), v3(x1, y0, z1), v3(x0, y0, z1), side, v3(0, -1, 0));
    quad(v3(x0, y0, z1), v3(x1, y0, z1), v3(x1, y1, z1), v3(x0, y1, z1), side, v3(0, 0, 1));
    quad(v3(x0, y0, z0), v3(x1, y0, z0), v3(x1, y1, z0), v3(x0, y1, z0), side, v3(0, 0, -1));
    quad(v3(x1, y0, z0), v3(x1, y0, z1), v3(x1, y1, z1), v3(x1, y1, z0), side, v3(1, 0, 0));
    quad(v3(x0, y0, z0), v3(x0, y0, z1), v3(x0, y1, z1), v3(x0, y1, z0), side, v3(-1, 0, 0));
}

void MeshBuilder::cylinder(float cx, float cz, float r, float y0, float y1, int seg, Rgb side,
                           Rgb top) {
    for (int i = 0; i < seg; ++i) {
        const float a0 = TAU * (float)i / (float)seg;
        const float a1 = TAU * (float)(i + 1) / (float)seg;
        const float am = 0.5f * (a0 + a1);
        const esr_vec3_t p0 = v3(cx + r * cosf(a0), 0, cz + r * sinf(a0));
        const esr_vec3_t p1 = v3(cx + r * cosf(a1), 0, cz + r * sinf(a1));
        const esr_vec3_t out = v3(cosf(am), 0, sinf(am));
        quad(v3(p0.x, y0, p0.z), v3(p1.x, y0, p1.z), v3(p1.x, y1, p1.z), v3(p0.x, y1, p0.z), side,
             out);
        tri(v3(cx, y1, cz), v3(p0.x, y1, p0.z), v3(p1.x, y1, p1.z), top, v3(0, 1, 0));
    }
}

void MeshBuilder::ring(float radius, float th, int seg, Rgb a, Rgb b) {
    const float ri = radius - th * 0.5f, ro = radius + th * 0.5f, hz = th * 0.5f;
    for (int i = 0; i < seg; ++i) {
        const float a0 = TAU * (float)i / (float)seg;
        const float a1 = TAU * (float)(i + 1) / (float)seg;
        const float am = 0.5f * (a0 + a1);
        const float c0 = cosf(a0), s0 = sinf(a0), c1 = cosf(a1), s1 = sinf(a1);
        const Rgb col = (i & 1) ? b : a;
        const esr_vec3_t rad = v3(cosf(am), sinf(am), 0);
        // outer, inner, front (+z), back (-z)
        quad(v3(ro * c0, ro * s0, -hz), v3(ro * c1, ro * s1, -hz), v3(ro * c1, ro * s1, hz),
             v3(ro * c0, ro * s0, hz), col, rad);
        quad(v3(ri * c0, ri * s0, -hz), v3(ri * c1, ri * s1, -hz), v3(ri * c1, ri * s1, hz),
             v3(ri * c0, ri * s0, hz), col, v3_scale(rad, -1.0f));
        quad(v3(ri * c0, ri * s0, hz), v3(ri * c1, ri * s1, hz), v3(ro * c1, ro * s1, hz),
             v3(ro * c0, ro * s0, hz), col, v3(0, 0, 1));
        quad(v3(ri * c0, ri * s0, -hz), v3(ri * c1, ri * s1, -hz), v3(ro * c1, ro * s1, -hz),
             v3(ro * c0, ro * s0, -hz), col, v3(0, 0, -1));
    }
}

void MeshBuilder::pyramid(esr_vec3_t c, float h, float height, Rgb col) {
    const esr_vec3_t apex = v3(c.x, c.y + height, c.z);
    const esr_vec3_t p[4] = {v3(c.x - h, c.y, c.z - h), v3(c.x + h, c.y, c.z - h),
                             v3(c.x + h, c.y, c.z + h), v3(c.x - h, c.y, c.z + h)};
    for (int i = 0; i < 4; ++i) {
        const esr_vec3_t a = p[i], b = p[(i + 1) & 3];
        const esr_vec3_t mid = v3((a.x + b.x) * 0.5f - c.x, 0.3f, (a.z + b.z) * 0.5f - c.z);
        tri(a, b, apex, col, mid);
    }
}

void MeshBuilder::checker(float x0, float z0, float tile, int nx, int nz, float y, Rgb a, Rgb b) {
    for (int j = 0; j < nz; ++j) {
        for (int i = 0; i < nx; ++i) {
            const float xa = x0 + tile * (float)i, xb = xa + tile;
            const float za = z0 + tile * (float)j, zb = za + tile;
            quad(v3(xa, y, za), v3(xb, y, za), v3(xb, y, zb), v3(xa, y, zb), ((i + j) & 1) ? b : a,
                 v3(0, 1, 0));
        }
    }
}

void mesh_compute_bounds(Mesh& m) {
    if (m.vc == 0) {
        m.center = v3(0, 0, 0);
        m.radius = 0.0f;
        return;
    }
    esr_vec3_t lo = m.v[0].position, hi = lo;
    for (uint32_t k = 1; k < m.vc; ++k) {
        const esr_vec3_t p = m.v[k].position;
        lo = v3(minf(lo.x, p.x), minf(lo.y, p.y), minf(lo.z, p.z));
        hi = v3(maxf(hi.x, p.x), maxf(hi.y, p.y), maxf(hi.z, p.z));
    }
    m.center = v3_scale(v3_add(lo, hi), 0.5f);
    float r2 = 0.0f;
    for (uint32_t k = 0; k < m.vc; ++k) {
        const esr_vec3_t d = v3_sub(m.v[k].position, m.center);
        r2 = maxf(r2, v3_dot(d, d));
    }
    m.radius = sqrtf(r2);
}

Mesh MeshBuilder::finish() {
    Mesh m;
    m.v = s_pool_v + s_mesh_v0;
    m.vc = s_vc - s_mesh_v0;
    m.i = s_pool_i + s_mesh_i0;
    m.ic = s_ic - s_mesh_i0;
    mesh_compute_bounds(m);
    s_mesh_v0 = s_vc;
    s_mesh_i0 = s_ic;
    return m;
}

Mesh mesh_repaint_red(const Mesh& src, Rgb paint) {
    MeshBuilder b;
    b.finish(); // start a fresh mesh
    if (!pool_has_room(src.vc, src.ic)) return src;
    for (uint32_t k = 0; k < src.vc; ++k) {
        esr_vertex_t v = src.v[k];
        const float r = v.color.x, g = v.color.y, bl = v.color.z;
        if (r > g + 0.3f && r > bl + 0.3f) {
            const float lum = r; // keep the shading of the original paint
            v.color = v3(clampf(paint.r * lum * 1.1f, 0, 1), clampf(paint.g * lum * 1.1f, 0, 1),
                         clampf(paint.b * lum * 1.1f, 0, 1));
        }
        s_pool_v[s_vc++] = v;
    }
    for (uint32_t k = 0; k < src.ic; ++k) s_pool_i[s_ic++] = src.i[k];
    return b.finish();
}

/* ------------------------------------------------------------------ */
/* Camera & drawing                                                     */
/* ------------------------------------------------------------------ */

static esr_mat4_t s_view_proj;
static float      s_planes[6][4]; // world-space frustum planes, normalized, inside >= 0

/* Frame recording (multi-core rendering), defined below. */
static bool s_rec = false;
static void rec_scene(const SceneStyle& s);
static void rec_draw(const Mesh& m, const esr_mat4_t& world, const esr_mat4_t& mvp);
static void rec_text(int x, int y, const char* s, Rgb8 c, int scale);
static void rec_rect(int x, int y, int w, int h, Rgb8 c);
static void rec_shade(int x, int y, int w, int h, int factor);

static void scene_begin_now(const SceneStyle& s) {
    esr_clear_color((uint8_t)(s.sky.r * 255.0f), (uint8_t)(s.sky.g * 255.0f),
                    (uint8_t)(s.sky.b * 255.0f));
    esr_clear_depth(1.0f);
    esr_set_depth_test(1);
    esr_set_cull_mode(ESR_CULL_BACK);
    esr_set_front_face(ESR_FRONT_FACE_CCW);
    esr_set_polygon_mode(ESR_POLYGON_FILL);
    esr_set_interp_mode(s.interp);
    esr_bind_shaders(NULL, NULL, NULL);

    const esr_light_t sun = {v3(s.sun_x, s.sun_y, s.sun_z), v3(s.diffuse, s.diffuse, s.diffuse),
                             v3(s.ambient, s.ambient, s.ambient)};
    esr_set_light(&sun);
    if (s.fog) {
        const esr_fog_t fog = {s.fog_start, s.fog_end, v3(s.sky.r, s.sky.g, s.sky.b)};
        esr_set_fog(&fog);
    } else {
        esr_set_fog(NULL);
    }
}

void scene_begin(const SceneStyle& s) {
    if (s_rec) rec_scene(s);
    else scene_begin_now(s);
}

void cam_set(esr_vec3_t eye, esr_vec3_t target, float fov_deg, float near_z, float far_z) {
    const esr_mat4_t proj =
        esr_mat4_perspective(fov_deg * PI / 180.0f, (float)GAME_W / (float)GAME_H, near_z, far_z);
    const esr_mat4_t view = esr_mat4_look_at(eye, target, v3(0, 1, 0));
    s_view_proj = esr_mat4_mul(&proj, &view);

    // Gribb-Hartmann plane extraction (column-major: element (r, c) = m[c * 4 + r]).
    const float* m = s_view_proj.m;
    for (int k = 0; k < 6; ++k) {
        const int row = k / 2;                    // x, y, z
        const float sgn = (k & 1) ? -1.0f : 1.0f; // left/right, bottom/top, near/far
        float* pl = s_planes[k];
        for (int c = 0; c < 4; ++c) pl[c] = m[c * 4 + 3] + sgn * m[c * 4 + row];
        const float len = sqrtf(pl[0] * pl[0] + pl[1] * pl[1] + pl[2] * pl[2]);
        if (len > 0.0f)
            for (int c = 0; c < 4; ++c) pl[c] /= len;
    }
}

/** True if the mesh's bounding sphere is completely outside the view frustum. */
static bool outside_frustum(const Mesh& mesh, const esr_mat4_t& w) {
    const float* m = w.m;
    const esr_vec3_t c = mesh.center;
    const float cx = m[0] * c.x + m[4] * c.y + m[8] * c.z + m[12];
    const float cy = m[1] * c.x + m[5] * c.y + m[9] * c.z + m[13];
    const float cz = m[2] * c.x + m[6] * c.y + m[10] * c.z + m[14];
    // Largest axis scale of the world matrix bounds the sphere's growth.
    float s2 = 0.0f;
    for (int col = 0; col < 3; ++col) {
        const float a = m[col * 4], b = m[col * 4 + 1], d = m[col * 4 + 2];
        s2 = maxf(s2, a * a + b * b + d * d);
    }
    const float r = mesh.radius * sqrtf(s2) * 1.01f + 0.01f; // small safety margin
    for (int k = 0; k < 6; ++k) {
        const float* pl = s_planes[k];
        if (pl[0] * cx + pl[1] * cy + pl[2] * cz + pl[3] < -r) return true;
    }
    return false;
}

esr_mat4_t xform(esr_vec3_t pos, float yaw, float pitch, float roll, esr_vec3_t scale) {
    const esr_mat4_t t = esr_mat4_translate(pos.x, pos.y, pos.z);
    esr_mat4_t m = esr_mat4_rotate_y(yaw);
    if (pitch != 0.0f) {
        const esr_mat4_t rx = esr_mat4_rotate_x(pitch);
        m = esr_mat4_mul(&m, &rx);
    }
    if (roll != 0.0f) {
        const esr_mat4_t rz = esr_mat4_rotate_z(roll);
        m = esr_mat4_mul(&m, &rz);
    }
    if (scale.x != 1.0f || scale.y != 1.0f || scale.z != 1.0f) {
        const esr_mat4_t s = esr_mat4_scale(scale.x, scale.y, scale.z);
        m = esr_mat4_mul(&m, &s);
    }
    return esr_mat4_mul(&t, &m);
}

DrawStats g_draw_stats = {0, 0, 0, 0};

uint32_t draw(const Mesh& m, const esr_mat4_t& world) {
    if (m.ic == 0) return 0;
    if (outside_frustum(m, world)) {
        g_draw_stats.culled += 1;
        return 0;
    }
    const esr_mat4_t mvp = esr_mat4_mul(&s_view_proj, &world);
    g_draw_stats.triangles += m.ic / 3;
    g_draw_stats.calls += 1;
    if (s_rec) {
        rec_draw(m, world, mvp);
        return 0; // pixels are counted when the workers replay the frame
    }
    esr_set_model(&world);
    esr_set_mvp(&mvp);
    esr_bind_vertex_buffer(m.v, m.vc, sizeof(esr_vertex_t));
    const uint32_t px = esr_draw_indexed(m.i, m.ic);
    g_draw_stats.pixels += px;
    return px;
}

bool cam_project(esr_vec3_t p, int* sx, int* sy) {
    const esr_vec4_t c = esr_mat4_mul_vec4(&s_view_proj, esr_vec4_t{p.x, p.y, p.z, 1.0f});
    if (c.w < 0.05f) return false;
    *sx = (int)((c.x / c.w + 1.0f) * 0.5f * (float)GAME_W);
    *sy = (int)((1.0f - c.y / c.w) * 0.5f * (float)GAME_H);
    return true;
}

/* ------------------------------------------------------------------ */
/* HUD                                                                  */
/* ------------------------------------------------------------------ */

static uint8_t* s_fb = nullptr;
static bool     s_565 = false;

void hud_set_target(uint8_t* color, bool rgb565) {
    s_fb = color;
    s_565 = rgb565;
}

static inline uint16_t pack565(uint8_t r, uint8_t g, uint8_t b) {
    return (uint16_t)(((r & 0xF8) << 8) | ((g & 0xFC) << 3) | (b >> 3));
}

/* Rows this thread's HUD drawing may touch (multi-core replay), see rec_replay(). */
struct HudBands {
    int lo, hi, rows, count, index;
    bool on; // false = every row
};
static thread_local HudBands t_hud_bands = {0, GAME_H, 0, 1, 0, false};

static inline bool hud_row_owned(int y) {
    const HudBands& b = t_hud_bands;
    if (!b.on) return true;
    if (y < b.lo || y >= b.hi) return false;
    return b.count <= 1 || (y / b.rows) % b.count == b.index;
}

static inline void put_px(int x, int y, Rgb8 c) {
    if ((unsigned)x >= (unsigned)GAME_W || (unsigned)y >= (unsigned)GAME_H) return;
    if (!hud_row_owned(y)) return;
    if (s_565) {
        ((uint16_t*)s_fb)[y * GAME_W + x] = pack565(c.r, c.g, c.b);
        return;
    }
    uint8_t* p = s_fb + (y * GAME_W + x) * 3;
    p[0] = c.r;
    p[1] = c.g;
    p[2] = c.b;
}

int hud_text_width(const char* s, int scale) {
    const int n = (int)strlen(s);
    return n > 0 ? (n * 6 - 1) * scale : 0;
}

static void glyphs(int x, int y, const char* s, Rgb8 c, int scale) {
    for (; *s; ++s, x += 6 * scale) {
        char ch = *s;
        if (ch < 32 || ch > 126) ch = '?';
        const uint8_t* g = esr::ESR_FONT_5X7[ch - 32];
        for (int row = 0; row < 7; ++row) {
            for (int sy = 0; sy < scale; ++sy) {
                const int py = y + row * scale + sy;
                if ((unsigned)py >= (unsigned)GAME_H || !hud_row_owned(py)) continue; // other core's row
                for (int col = 0; col < 5; ++col) {
                    if (!(g[col] & (1 << row))) continue;
                    for (int sx = 0; sx < scale; ++sx) put_px(x + col * scale + sx, py, c);
                }
            }
        }
    }
}

static void hud_text_now(int x, int y, const char* s, Rgb8 c, int scale) {
    glyphs(x + 1, y + 1, s, Rgb8{10, 10, 18}, scale);
    glyphs(x, y, s, c, scale);
}

void hud_text(int x, int y, const char* s, Rgb8 c, int scale) {
    if (!s_fb || !s) return;
    if (s_rec) rec_text(x, y, s, c, scale);
    else hud_text_now(x, y, s, c, scale);
}

void hud_text_center(int cx, int y, const char* s, Rgb8 c, int scale) {
    hud_text(cx - hud_text_width(s, scale) / 2, y, s, c, scale);
}

static void hud_rect_now(int x, int y, int w, int h, Rgb8 c) {
    const int x0 = x < 0 ? 0 : x, x1 = (x + w) > GAME_W ? GAME_W : (x + w);
    const int y0 = y < 0 ? 0 : y, y1 = (y + h) > GAME_H ? GAME_H : (y + h);
    if (x0 >= x1) return;
    const uint16_t c565 = pack565(c.r, c.g, c.b);
    for (int j = y0; j < y1; ++j) {
        if (!hud_row_owned(j)) continue;
        if (s_565) {
            uint16_t* q = (uint16_t*)s_fb + j * GAME_W;
            for (int i = x0; i < x1; ++i) q[i] = c565;
        } else {
            uint8_t* p = s_fb + (j * GAME_W + x0) * 3;
            for (int i = x0; i < x1; ++i, p += 3) {
                p[0] = c.r;
                p[1] = c.g;
                p[2] = c.b;
            }
        }
    }
}

void hud_rect(int x, int y, int w, int h, Rgb8 c) {
    if (!s_fb) return;
    if (s_rec) rec_rect(x, y, w, h, c);
    else hud_rect_now(x, y, w, h, c);
}

static void hud_shade_now(int x, int y, int w, int h, int factor);

void hud_shade(int x, int y, int w, int h, int factor) {
    if (!s_fb) return;
    if (s_rec) rec_shade(x, y, w, h, factor);
    else hud_shade_now(x, y, w, h, factor);
}

static void hud_shade_now(int x, int y, int w, int h, int factor) {
    const int x0 = x < 0 ? 0 : x, y0 = y < 0 ? 0 : y;
    const int x1 = (x + w) > GAME_W ? GAME_W : (x + w), y1 = (y + h) > GAME_H ? GAME_H : (y + h);
    if (x0 >= x1 || y0 >= y1) return;
    // Lookup tables, built once per call: one load per channel instead of a
    // multiply + clamp (the ESP32 has no SIMD for this).
    if (s_565) {
        uint16_t lr[32], lg[64], lb[32];
        for (int v = 0; v < 64; ++v) {
            const int g = v * factor >> 8;
            lg[v] = (uint16_t)((g > 63 ? 63 : g) << 5);
            if (v < 32) {
                const int c = v * factor >> 8;
                lr[v] = (uint16_t)((c > 31 ? 31 : c) << 11);
                lb[v] = (uint16_t)(c > 31 ? 31 : c);
            }
        }
        for (int j = y0; j < y1; ++j) {
            if (!hud_row_owned(j)) continue;
            uint16_t* q = (uint16_t*)s_fb + j * GAME_W + x0;
            for (int i = x0; i < x1; ++i, ++q) {
                const uint16_t c = *q;
                *q = (uint16_t)(lr[c >> 11] | lg[(c >> 5) & 63] | lb[c & 31]);
            }
        }
        return;
    }
    uint8_t lut[256];
    for (int v = 0; v < 256; ++v) {
        const int s = (v * factor) >> 8;
        lut[v] = (uint8_t)(s > 255 ? 255 : s);
    }
    for (int j = y0; j < y1; ++j) {
        if (!hud_row_owned(j)) continue;
        uint8_t* p = s_fb + (j * GAME_W + x0) * 3;
        const int n = (x1 - x0) * 3;
        for (int k = 0; k < n; ++k) p[k] = lut[p[k]];
    }
}

void hud_bar(int x, int y, int w, int h, float frac, Rgb8 c) {
    frac = clampf(frac, 0.0f, 1.0f);
    hud_rect(x, y, w, h, Rgb8{20, 22, 30});
    hud_rect(x + 1, y + 1, (int)((float)(w - 2) * frac + 0.5f), h - 2, c);
}

void hud_banner(const char* title, Rgb8 c, const char* sub) {
    hud_shade(0, 56, GAME_W, sub ? 44 : 30, 90);
    hud_text_center(GAME_W / 2, 62, title, c, 2);
    if (sub) hud_text_center(GAME_W / 2, 86, sub, C_WHITE, 1);
}

void hud_countdown(float t) {
    if (t > 0.0f) {
        char buf[4];
        snprintf(buf, sizeof(buf), "%d", (int)ceilf(t));
        hud_text_center(GAME_W / 2, 62, buf, C_YELLOW, 4);
    } else if (t > -0.7f) {
        hud_text_center(GAME_W / 2, 66, "GO!", C_GREEN, 3);
    }
}

/* ------------------------------------------------------------------ */
/* Particles                                                            */
/* ------------------------------------------------------------------ */

struct Particle {
    esr_vec3_t  pos, vel;
    float       life, max_life, size, spin;
    const Mesh* mesh;
};

static constexpr int MAX_PARTICLES = 40;
static Particle s_parts[MAX_PARTICLES];
static int s_part_count = 0;

void fx_reset(void) { s_part_count = 0; }

void fx_burst(esr_vec3_t pos, const Mesh* m, int count, float speed, float life, float size) {
    for (int k = 0; k < count; ++k) {
        Particle* p;
        if (s_part_count < MAX_PARTICLES) {
            p = &s_parts[s_part_count++];
        } else {
            p = &s_parts[rng_u32() % MAX_PARTICLES]; // recycle a random one
        }
        const float a = rng_float(0.0f, TAU);
        const float up = rng_float(0.3f, 1.0f);
        const float sp = speed * rng_float(0.4f, 1.0f);
        p->pos = pos;
        p->vel = v3(cosf(a) * sp, up * speed, sinf(a) * sp);
        p->life = p->max_life = life * rng_float(0.6f, 1.0f);
        p->size = size;
        p->spin = rng_float(0.0f, TAU);
        p->mesh = m;
    }
}

void fx_update(float dt) {
    for (int k = 0; k < s_part_count;) {
        Particle& p = s_parts[k];
        p.life -= dt;
        if (p.life <= 0.0f) {
            p = s_parts[--s_part_count];
            continue;
        }
        p.vel.y -= 12.0f * dt;
        p.pos = v3_add(p.pos, v3_scale(p.vel, dt));
        if (p.pos.y < 0.05f) {
            p.pos.y = 0.05f;
            p.vel = v3(p.vel.x * 0.6f, -p.vel.y * 0.4f, p.vel.z * 0.6f);
        }
        p.spin += dt * 8.0f;
        ++k;
    }
}

void fx_draw(void) {
    for (int k = 0; k < s_part_count; ++k) {
        const Particle& p = s_parts[k];
        const float s = p.size * clampf(p.life / p.max_life * 1.5f, 0.0f, 1.0f);
        draw(*p.mesh, xform(p.pos, p.spin, p.spin * 0.7f, 0.0f, v3(s, s, s)));
    }
}

/* ------------------------------------------------------------------ */
/* Frame recording for multi-core rendering                             */
/* ------------------------------------------------------------------ */
/*
 * While recording, scene_begin / draw / hud_text / hud_rect / hud_shade append
 * a command to an arena instead of drawing. Every worker (core) then replays
 * the same list into its own ESR context, writing only its own rows. Commands
 * are 8-byte aligned records: {type, size} header + payload.
 */

enum CmdType : uint8_t { CMD_SCENE, CMD_DRAW, CMD_TEXT, CMD_RECT, CMD_SHADE };

struct CmdHeader {
    uint8_t  type;
    uint8_t  pad;
    uint16_t size; // whole record in bytes, multiple of 8
    uint32_t pad2;
};
struct CmdDraw {
    Mesh       mesh;
    esr_mat4_t world, mvp;
};
struct CmdText {
    int16_t x, y;
    Rgb8    c;
    uint8_t scale;
    char    text[1]; // NUL-terminated, record extends past the struct
};
struct CmdRect {
    int16_t x, y, w, h;
    Rgb8    c;
};
struct CmdShade {
    int16_t x, y, w, h;
    int32_t factor;
};

static uint8_t* s_arena = nullptr;
static size_t   s_arena_cap = 0;
static size_t   s_arena_len = 0;
static uint32_t s_rec_dropped = 0;

static void* rec_alloc(CmdType type, size_t payload) {
    const size_t size = (sizeof(CmdHeader) + payload + 7) & ~(size_t)7;
    if (size > 0xFFFF) {
        ++s_rec_dropped;
        return nullptr;
    }
    if (s_arena_len + size > s_arena_cap) {
        size_t cap = s_arena_cap ? s_arena_cap * 2 : 16384;
        while (cap < s_arena_len + size) cap *= 2;
        uint8_t* p = (uint8_t*)realloc(s_arena, cap); // only while recording (one core)
        if (!p) {
            ++s_rec_dropped;
            return nullptr;
        }
        s_arena = p;
        s_arena_cap = cap;
    }
    CmdHeader* h = (CmdHeader*)(s_arena + s_arena_len);
    h->type = type;
    h->size = (uint16_t)size;
    s_arena_len += size;
    return h + 1;
}

static void rec_scene(const SceneStyle& s) {
    if (void* p = rec_alloc(CMD_SCENE, sizeof(SceneStyle))) memcpy(p, &s, sizeof(s));
}

static void rec_draw(const Mesh& m, const esr_mat4_t& world, const esr_mat4_t& mvp) {
    if (CmdDraw* d = (CmdDraw*)rec_alloc(CMD_DRAW, sizeof(CmdDraw))) {
        d->mesh = m;
        d->world = world;
        d->mvp = mvp;
    }
}

static void rec_text(int x, int y, const char* s, Rgb8 c, int scale) {
    const size_t n = strlen(s);
    if (CmdText* t = (CmdText*)rec_alloc(CMD_TEXT, sizeof(CmdText) + n)) {
        t->x = (int16_t)x;
        t->y = (int16_t)y;
        t->c = c;
        t->scale = (uint8_t)scale;
        memcpy(t->text, s, n + 1);
    }
}

static void rec_rect(int x, int y, int w, int h, Rgb8 c) {
    if (CmdRect* r = (CmdRect*)rec_alloc(CMD_RECT, sizeof(CmdRect))) {
        *r = CmdRect{(int16_t)x, (int16_t)y, (int16_t)w, (int16_t)h, c};
    }
}

static void rec_shade(int x, int y, int w, int h, int factor) {
    if (CmdShade* r = (CmdShade*)rec_alloc(CMD_SHADE, sizeof(CmdShade))) {
        *r = CmdShade{(int16_t)x, (int16_t)y, (int16_t)w, (int16_t)h, factor};
    }
}

void rec_begin(void) {
    s_arena_len = 0;
    s_rec_dropped = 0;
    s_rec = true;
}

void rec_end(void) { s_rec = false; }

uint32_t rec_dropped(void) { return s_rec_dropped; }
size_t rec_bytes(void) { return s_arena_len; }

uint32_t rec_replay(int row_lo, int row_hi, int band_rows, int band_count, int band_index) {
    t_hud_bands = HudBands{row_lo, row_hi, band_rows, band_count, band_index,
                           band_count > 1 || row_lo > 0 || row_hi < GAME_H};
    uint32_t pixels = 0;
    size_t off = 0;
    while (off < s_arena_len) {
        const CmdHeader* h = (const CmdHeader*)(s_arena + off);
        const void* p = h + 1;
        switch (h->type) {
        case CMD_SCENE:
            scene_begin_now(*(const SceneStyle*)p);
            break;
        case CMD_DRAW: {
            const CmdDraw* d = (const CmdDraw*)p;
            esr_set_model(&d->world);
            esr_set_mvp(&d->mvp);
            esr_bind_vertex_buffer(d->mesh.v, d->mesh.vc, sizeof(esr_vertex_t));
            pixels += esr_draw_indexed(d->mesh.i, d->mesh.ic);
            break;
        }
        case CMD_TEXT: {
            const CmdText* t = (const CmdText*)p;
            hud_text_now(t->x, t->y, t->text, t->c, t->scale);
            break;
        }
        case CMD_RECT: {
            const CmdRect* r = (const CmdRect*)p;
            hud_rect_now(r->x, r->y, r->w, r->h, r->c);
            break;
        }
        case CMD_SHADE: {
            const CmdShade* r = (const CmdShade*)p;
            hud_shade_now(r->x, r->y, r->w, r->h, r->factor);
            break;
        }
        }
        off += h->size;
    }
    t_hud_bands = HudBands{0, GAME_H, 0, 1, 0, false};
    return pixels;
}
