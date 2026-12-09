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
static constexpr uint32_t POOL_VERTS = 2560;
static constexpr uint32_t POOL_INDICES = 7680;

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

Mesh MeshBuilder::finish() {
    Mesh m;
    m.v = s_pool_v + s_mesh_v0;
    m.vc = s_vc - s_mesh_v0;
    m.i = s_pool_i + s_mesh_i0;
    m.ic = s_ic - s_mesh_i0;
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

void scene_begin(const SceneStyle& s) {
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

void cam_set(esr_vec3_t eye, esr_vec3_t target, float fov_deg, float near_z, float far_z) {
    const esr_mat4_t proj =
        esr_mat4_perspective(fov_deg * PI / 180.0f, (float)GAME_W / (float)GAME_H, near_z, far_z);
    const esr_mat4_t view = esr_mat4_look_at(eye, target, v3(0, 1, 0));
    s_view_proj = esr_mat4_mul(&proj, &view);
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

DrawStats g_draw_stats = {0, 0, 0};

uint32_t draw(const Mesh& m, const esr_mat4_t& world) {
    if (m.ic == 0) return 0;
    const esr_mat4_t mvp = esr_mat4_mul(&s_view_proj, &world);
    esr_set_model(&world);
    esr_set_mvp(&mvp);
    esr_bind_vertex_buffer(m.v, m.vc, sizeof(esr_vertex_t));
    const uint32_t px = esr_draw_indexed(m.i, m.ic);
    g_draw_stats.triangles += m.ic / 3;
    g_draw_stats.pixels += px;
    g_draw_stats.calls += 1;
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

void hud_set_target(uint8_t* rgb888) { s_fb = rgb888; }

static inline void put_px(int x, int y, Rgb8 c) {
    if ((unsigned)x >= (unsigned)GAME_W || (unsigned)y >= (unsigned)GAME_H) return;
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
        for (int col = 0; col < 5; ++col) {
            for (int row = 0; row < 7; ++row) {
                if (!(g[col] & (1 << row))) continue;
                for (int sy = 0; sy < scale; ++sy)
                    for (int sx = 0; sx < scale; ++sx)
                        put_px(x + col * scale + sx, y + row * scale + sy, c);
            }
        }
    }
}

void hud_text(int x, int y, const char* s, Rgb8 c, int scale) {
    if (!s_fb || !s) return;
    glyphs(x + 1, y + 1, s, Rgb8{10, 10, 18}, scale);
    glyphs(x, y, s, c, scale);
}

void hud_text_center(int cx, int y, const char* s, Rgb8 c, int scale) {
    hud_text(cx - hud_text_width(s, scale) / 2, y, s, c, scale);
}

void hud_rect(int x, int y, int w, int h, Rgb8 c) {
    if (!s_fb) return;
    for (int j = y; j < y + h; ++j)
        for (int i = x; i < x + w; ++i) put_px(i, j, c);
}

void hud_shade(int x, int y, int w, int h, int factor) {
    if (!s_fb) return;
    const int x0 = x < 0 ? 0 : x, y0 = y < 0 ? 0 : y;
    const int x1 = (x + w) > GAME_W ? GAME_W : (x + w), y1 = (y + h) > GAME_H ? GAME_H : (y + h);
    for (int j = y0; j < y1; ++j) {
        uint8_t* p = s_fb + (j * GAME_W + x0) * 3;
        for (int i = x0; i < x1; ++i, p += 3) {
            for (int c = 0; c < 3; ++c) {
                const int v = (p[c] * factor) >> 8;
                p[c] = (uint8_t)(v > 255 ? 255 : v);
            }
        }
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
