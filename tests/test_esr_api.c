/**
 * test_esr_api.c - Tests for the public C API (TASK-12 / REQ-8).
 *
 * Deliberately written in C99 and linked with the C linker (no libstdc++):
 * if this file builds and links, esr.h is valid C and the library exports a
 * C ABI with no C++ runtime dependency.
 *
 * Covered:
 *   1. Context lifecycle: errors before init / after shutdown, invalid config.
 *   2. esr_clear_color / esr_clear_depth.
 *   3. Built-in vertex path + esr_draw_indexed, vertex colors.
 *   4. Culling and front-face state.
 *   5. Polygon mode (wireframe).
 *   6. Depth test on/off and depth func.
 *   7. Custom vertex + pixel shaders with a user vertex layout, stride and uniforms.
 *   8. Flat interpolation (provoking vertex).
 *   9. Viewport.
 *  10. Validation: out-of-range indices, bad enums, bad stride, sticky errors.
 *  11. Matrix helpers with a perspective camera.
 *  12. Global directional lighting (esr_set_light / esr_set_model) and fog.
 */
#include <math.h>
#include <stdio.h>
#include <string.h>

#include "esr/esr.h"

static int g_checks = 0;
static int g_failures = 0;

#define CHECK(cond)                                                          \
    do {                                                                     \
        ++g_checks;                                                          \
        if (!(cond)) {                                                       \
            ++g_failures;                                                    \
            printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);           \
        }                                                                    \
    } while (0)

#define W 64
#define H 48

static uint8_t  g_color[H][W][3];
static uint16_t g_depth[H][W];

static const uint8_t* px(int x, int y) { return g_color[y][x]; }

static int near_u8(int a, int b, int tol) { return a - b <= tol && b - a <= tol; }

static int count_non_bg(uint8_t bg) {
    int n = 0, x, y;
    for (y = 0; y < H; ++y)
        for (x = 0; x < W; ++x)
            if (g_color[y][x][0] != bg || g_color[y][x][1] != bg || g_color[y][x][2] != bg) ++n;
    return n;
}

static void init_default(void) {
    esr_config_t cfg;
    cfg.color_buffer = &g_color[0][0][0];
    cfg.depth_buffer = &g_depth[0][0];
    cfg.width = W;
    cfg.height = H;
    CHECK(esr_init(&cfg) == ESR_OK);
    CHECK(esr_get_error() == ESR_OK);
    esr_clear_color(0, 0, 0);
    esr_clear_depth(1.0f);
}

/* Counter-clockwise (in NDC, y up) triangle covering the screen center. */
static esr_vertex_t make_vertex(float x, float y, float z, float r, float g, float b) {
    esr_vertex_t v;
    v.position.x = x; v.position.y = y; v.position.z = z;
    v.color.x = r; v.color.y = g; v.color.z = b;
    return v;
}

static esr_vertex_t g_tri[3];
static const uint16_t CCW_IDX[3] = {0, 1, 2};
static const uint16_t CW_IDX[3]  = {0, 2, 1};

static void set_solid_tri(float z, float r, float g, float b) {
    g_tri[0] = make_vertex( 0.0f,  0.8f, z, r, g, b);
    g_tri[1] = make_vertex(-0.8f, -0.6f, z, r, g, b);
    g_tri[2] = make_vertex( 0.8f, -0.6f, z, r, g, b);
}

/* ------------------------------------------------------------------ */

static void test_lifecycle(void) {
    esr_config_t cfg;
    esr_shutdown();
    (void)esr_get_error();

    /* Everything fails cleanly without a context. */
    esr_clear_color(1, 2, 3);
    CHECK(esr_get_error() == ESR_ERROR_NOT_INITIALIZED);
    CHECK(esr_draw_indexed(CCW_IDX, 3) == 0);
    CHECK(esr_get_error() == ESR_ERROR_NOT_INITIALIZED);
    CHECK(esr_get_error() == ESR_OK); /* reset after read */

    /* Invalid configs. */
    CHECK(esr_init(NULL) == ESR_ERROR_INVALID_ARGUMENT);
    cfg.color_buffer = NULL; cfg.depth_buffer = NULL; cfg.width = W; cfg.height = H;
    CHECK(esr_init(&cfg) == ESR_ERROR_INVALID_ARGUMENT);
    cfg.color_buffer = &g_color[0][0][0]; cfg.width = 0;
    CHECK(esr_init(&cfg) == ESR_ERROR_INVALID_ARGUMENT);
    (void)esr_get_error();

    /* Depth buffer is optional. */
    cfg.width = W;
    CHECK(esr_init(&cfg) == ESR_OK);
    esr_clear_depth(1.0f); /* no-op without depth buffer, not an error */
    CHECK(esr_get_error() == ESR_OK);

    CHECK(strcmp(esr_result_string(ESR_OK), "ESR_OK") == 0);
    CHECK(esr_result_string((esr_result_t)99) != NULL);

    esr_shutdown();
    esr_set_cull_mode(ESR_CULL_BACK);
    CHECK(esr_get_error() == ESR_ERROR_NOT_INITIALIZED);
}

static void test_clear(void) {
    int x, y, ok = 1;
    init_default();

    esr_clear_color(10, 20, 30);
    for (y = 0; y < H; ++y)
        for (x = 0; x < W; ++x)
            if (px(x, y)[0] != 10 || px(x, y)[1] != 20 || px(x, y)[2] != 30) ok = 0;
    CHECK(ok);

    esr_clear_color(7, 7, 7); /* memset fast path */
    CHECK(px(W - 1, H - 1)[0] == 7 && px(0, 0)[2] == 7);

    esr_clear_depth(1.0f);
    CHECK(g_depth[0][0] == 0xFFFF && g_depth[H - 1][W - 1] == 0xFFFF);
    esr_clear_depth(0.0f);
    CHECK(g_depth[H / 2][W / 2] == 0);
    esr_clear_depth(0.5f);
    CHECK(g_depth[3][4] == 32768);
    esr_clear_depth(7.0f); /* clamped */
    CHECK(g_depth[3][4] == 0xFFFF);
    CHECK(esr_get_error() == ESR_OK);
}

static void test_builtin_draw(void) {
    uint32_t n;
    init_default();
    set_solid_tri(0.0f, 1.0f, 0.0f, 0.0f);
    esr_bind_vertex_buffer(g_tri, 3, sizeof(esr_vertex_t));

    n = esr_draw_indexed(CCW_IDX, 3);
    CHECK(n > 0);
    CHECK((int)n == count_non_bg(0));
    CHECK(px(W / 2, H / 2)[0] == 255 && px(W / 2, H / 2)[1] == 0 && px(W / 2, H / 2)[2] == 0);
    CHECK(px(0, 0)[0] == 0); /* corner untouched */
    CHECK(g_depth[H / 2][W / 2] < 0xFFFF); /* depth written */

    /* Incomplete trailing triangle is ignored, zero indices is a no-op. */
    esr_clear_color(0, 0, 0);
    esr_clear_depth(1.0f);
    CHECK(esr_draw_indexed(CCW_IDX, 2) == 0);
    CHECK(esr_draw_indexed(NULL, 0) == 0);
    CHECK(count_non_bg(0) == 0);
    CHECK(esr_get_error() == ESR_OK);
}

static void test_culling(void) {
    init_default();
    set_solid_tri(0.0f, 1.0f, 1.0f, 1.0f);
    esr_bind_vertex_buffer(g_tri, 3, sizeof(esr_vertex_t));
    esr_set_depth_test(0); /* redraws at equal depth would fail DEPTH_LESS */

    esr_set_cull_mode(ESR_CULL_BACK);
    CHECK(esr_draw_indexed(CCW_IDX, 3) > 0);  /* front (CCW) kept */
    CHECK(esr_draw_indexed(CW_IDX, 3) == 0);  /* back culled      */

    esr_set_front_face(ESR_FRONT_FACE_CW);
    CHECK(esr_draw_indexed(CCW_IDX, 3) == 0);
    CHECK(esr_draw_indexed(CW_IDX, 3) > 0);

    esr_set_cull_mode(ESR_CULL_NONE);
    CHECK(esr_draw_indexed(CW_IDX, 3) > 0);
    CHECK(esr_get_error() == ESR_OK);
}

static void test_polygon_mode(void) {
    uint32_t fill, wire;
    init_default();
    set_solid_tri(0.0f, 1.0f, 1.0f, 1.0f);
    esr_bind_vertex_buffer(g_tri, 3, sizeof(esr_vertex_t));
    esr_set_depth_test(0);

    fill = esr_draw_indexed(CCW_IDX, 3);
    esr_clear_color(0, 0, 0);
    esr_set_polygon_mode(ESR_POLYGON_WIREFRAME);
    wire = esr_draw_indexed(CCW_IDX, 3);
    CHECK(wire > 0 && wire < fill);
    CHECK(px(W / 2, H / 2)[0] == 0); /* interior stays empty */
    CHECK(esr_get_error() == ESR_OK);
}

static void test_depth(void) {
    init_default();
    esr_bind_vertex_buffer(g_tri, 3, sizeof(esr_vertex_t));

    /* Near red, then far green: red must survive. */
    set_solid_tri(-0.5f, 1.0f, 0.0f, 0.0f);
    esr_draw_indexed(CCW_IDX, 3);
    set_solid_tri(0.5f, 0.0f, 1.0f, 0.0f);
    CHECK(esr_draw_indexed(CCW_IDX, 3) == 0);
    CHECK(px(W / 2, H / 2)[0] == 255 && px(W / 2, H / 2)[1] == 0);

    /* GREATER: the far triangle now wins. */
    esr_set_depth_func(ESR_DEPTH_GREATER);
    CHECK(esr_draw_indexed(CCW_IDX, 3) > 0);
    CHECK(px(W / 2, H / 2)[1] == 255);

    /* Depth test off: last draw wins regardless of depth. */
    esr_set_depth_func(ESR_DEPTH_LESS);
    esr_set_depth_test(0);
    set_solid_tri(0.9f, 0.0f, 0.0f, 1.0f);
    CHECK(esr_draw_indexed(CCW_IDX, 3) > 0);
    CHECK(px(W / 2, H / 2)[2] == 255);
    CHECK(esr_get_error() == ESR_OK);
}

/* ---- custom shaders ------------------------------------------------ */

typedef struct {
    float    pos[2];
    uint32_t tag;      /* padding the user layout so stride != sizeof(esr_vertex_t) */
    float    shade;
} my_vertex_t;

typedef struct {
    float scale;
    float tint[3];
    int   vs_calls;
} my_uniforms_t;

static void my_vs(const void* vertex, esr_vertex_out_t* out, const void* uniforms) {
    const my_vertex_t* v = (const my_vertex_t*)vertex;
    my_uniforms_t* u = (my_uniforms_t*)uniforms;
    u->vs_calls++;
    out->clip_pos.x = v->pos[0] * u->scale;
    out->clip_pos.y = v->pos[1] * u->scale;
    out->clip_pos.z = 0.0f;
    out->clip_pos.w = 1.0f;
    out->varyings[0] = v->shade;
    out->varying_count = 1;
}

static uint16_t my_ps(const float* varyings, const void* uniforms) {
    const my_uniforms_t* u = (const my_uniforms_t*)uniforms;
    return esr_rgb565(u->tint[0] * varyings[0], u->tint[1] * varyings[0], u->tint[2] * varyings[0]);
}

static void test_custom_shaders(void) {
    my_vertex_t verts[3];
    my_uniforms_t uni;
    uint32_t n;
    const uint8_t* c;

    memset(verts, 0, sizeof(verts));
    verts[0].pos[0] =  0.0f; verts[0].pos[1] =  1.0f; verts[0].shade = 1.0f;
    verts[1].pos[0] = -1.0f; verts[1].pos[1] = -1.0f; verts[1].shade = 1.0f;
    verts[2].pos[0] =  1.0f; verts[2].pos[1] = -1.0f; verts[2].shade = 1.0f;
    uni.scale = 0.8f;
    uni.tint[0] = 0.0f; uni.tint[1] = 1.0f; uni.tint[2] = 1.0f;
    uni.vs_calls = 0;

    init_default();
    esr_bind_shaders(my_vs, my_ps, &uni);
    esr_bind_vertex_buffer(verts, 3, sizeof(my_vertex_t));
    n = esr_draw_indexed(CCW_IDX, 3);
    CHECK(n > 0);
    CHECK(uni.vs_calls == 3);
    c = px(W / 2, H / 2);
    CHECK(c[0] == 0 && c[1] == 255 && c[2] == 255); /* cyan from uniforms */

    /* Unbinding restores the built-in path. */
    esr_bind_shaders(NULL, NULL, NULL);
    set_solid_tri(-0.9f, 1.0f, 1.0f, 0.0f);
    esr_bind_vertex_buffer(g_tri, 3, sizeof(esr_vertex_t));
    CHECK(esr_draw_indexed(CCW_IDX, 3) > 0);
    CHECK(px(W / 2, H / 2)[0] == 255 && px(W / 2, H / 2)[2] == 0);
    CHECK(esr_get_error() == ESR_OK);
}

static void test_flat_interp(void) {
    init_default();
    g_tri[0] = make_vertex( 0.0f,  0.8f, 0.0f, 1.0f, 0.0f, 0.0f);
    g_tri[1] = make_vertex(-0.8f, -0.6f, 0.0f, 0.0f, 1.0f, 0.0f);
    g_tri[2] = make_vertex( 0.8f, -0.6f, 0.0f, 0.0f, 0.0f, 1.0f);
    esr_bind_vertex_buffer(g_tri, 3, sizeof(esr_vertex_t));

    esr_draw_indexed(CCW_IDX, 3);
    CHECK(px(W / 2, H / 2)[1] > 0 && px(W / 2, H / 2)[0] < 255); /* smooth blend */

    esr_clear_color(0, 0, 0);
    esr_clear_depth(1.0f);
    esr_set_interp_mode(ESR_INTERP_FLAT);
    esr_draw_indexed(CCW_IDX, 3);
    CHECK(px(W / 2, H / 2)[0] == 255 && px(W / 2, H / 2)[1] == 0 && px(W / 2, H / 2)[2] == 0);

    esr_set_interp_mode(ESR_INTERP_PERSPECTIVE);
    CHECK(esr_get_error() == ESR_OK);
}

static void test_viewport(void) {
    int x, y, right_empty = 1;
    init_default();
    set_solid_tri(0.0f, 1.0f, 1.0f, 1.0f);
    g_tri[0].position.y = 1.0f;
    g_tri[1].position.x = -1.0f; g_tri[1].position.y = -1.0f;
    g_tri[2].position.x =  1.0f; g_tri[2].position.y = -1.0f;
    esr_bind_vertex_buffer(g_tri, 3, sizeof(esr_vertex_t));

    esr_set_viewport(0, 0, W / 2, H);
    CHECK(esr_draw_indexed(CCW_IDX, 3) > 0);
    for (y = 0; y < H; ++y)
        for (x = W / 2; x < W; ++x)
            if (px(x, y)[0] != 0) right_empty = 0;
    CHECK(right_empty);
    CHECK(px(W / 4, H - 2)[0] == 255);

    esr_set_viewport(0, 0, 0, H);
    CHECK(esr_get_error() == ESR_ERROR_INVALID_ARGUMENT);
}

/* Every kind of draw the C API offers, used to compare the two pixel formats. */
static void render_mixed_scene(void) {
    static const uint16_t quad_idx[6] = {0, 1, 2, 0, 2, 3};
    esr_vertex_t v[4];
    my_vertex_t sv[3];
    my_uniforms_t uni;
    esr_light_t light;
    esr_mat4_t proj, view, model, vm, mvp;
    const esr_vec3_t eye = {0.3f, 0.4f, 2.2f}, at = {0, 0, 0}, up = {0, 1, 0};

    esr_clear_color(12, 34, 56);
    esr_clear_depth(1.0f);

    /* Lit, perspective-correct, depth-tested quad pair. */
    proj = esr_mat4_perspective(1.0f, (float)W / H, 0.1f, 50.0f);
    view = esr_mat4_look_at(eye, at, up);
    model = esr_mat4_rotate_y(0.6f);
    vm = esr_mat4_mul(&view, &model);
    mvp = esr_mat4_mul(&proj, &vm);
    esr_set_model(&model);
    esr_set_mvp(&mvp);
    light.direction.x = -0.3f; light.direction.y = 0.8f; light.direction.z = 0.5f;
    light.diffuse.x = light.diffuse.y = light.diffuse.z = 0.9f;
    light.ambient.x = light.ambient.y = light.ambient.z = 0.2f;
    esr_set_light(&light);
    esr_set_interp_mode(ESR_INTERP_PERSPECTIVE);
    v[0] = make_vertex(-1.0f, -0.7f,  0.6f, 1.0f, 0.2f, 0.1f);
    v[1] = make_vertex( 1.0f, -0.7f,  0.6f, 0.1f, 1.0f, 0.3f);
    v[2] = make_vertex( 0.9f,  0.8f, -0.5f, 0.2f, 0.3f, 1.0f);
    v[3] = make_vertex(-0.9f,  0.8f, -0.5f, 0.9f, 0.9f, 0.1f);
    esr_bind_vertex_buffer(v, 4, sizeof(esr_vertex_t));
    CHECK(esr_draw_indexed(quad_idx, 6) > 0);

    /* Screen-space gouraud + flat + wireframe, overlapping the quad. */
    esr_set_light(NULL);
    esr_set_interp_mode(ESR_INTERP_SCREEN_SPACE);
    set_solid_tri(-0.2f, 0.3f, 0.6f, 0.9f);
    g_tri[1].color.x = 1.0f;
    esr_bind_vertex_buffer(g_tri, 3, sizeof(esr_vertex_t));
    vm = esr_mat4_identity();
    esr_set_mvp(&vm);
    esr_draw_indexed(CCW_IDX, 3);
    esr_set_interp_mode(ESR_INTERP_FLAT);
    esr_set_polygon_mode(ESR_POLYGON_WIREFRAME);
    esr_draw_indexed(CCW_IDX, 3);
    esr_set_polygon_mode(ESR_POLYGON_FILL);
    esr_set_interp_mode(ESR_INTERP_PERSPECTIVE);

    /* Custom shaders. */
    memset(sv, 0, sizeof(sv));
    sv[0].pos[0] = -1.0f; sv[0].pos[1] =  1.0f; sv[0].shade = 0.2f;
    sv[1].pos[0] = -1.0f; sv[1].pos[1] = -1.0f; sv[1].shade = 1.0f;
    sv[2].pos[0] =  0.0f; sv[2].pos[1] =  1.0f; sv[2].shade = 0.6f;
    uni.scale = 0.9f;
    uni.tint[0] = 1.0f; uni.tint[1] = 0.5f; uni.tint[2] = 0.25f;
    uni.vs_calls = 0;
    esr_bind_shaders(my_vs, my_ps, &uni);
    esr_bind_vertex_buffer(sv, 3, sizeof(my_vertex_t));
    esr_draw_indexed(CCW_IDX, 3);
    esr_bind_shaders(NULL, NULL, NULL);
}

static void test_rgb565(void) {
    static uint16_t c565[H][W];
    static uint8_t  ref[H][W][3];
    esr_config_t cfg;
    int x, y, mismatches = 0, non_bg = 0;

    /* Reference: RGB888 render. */
    init_default();
    render_mixed_scene();
    memcpy(ref, g_color, sizeof(ref));

    cfg.color_buffer = (uint8_t*)&c565[0][0];
    cfg.depth_buffer = &g_depth[0][0];
    cfg.width = W;
    cfg.height = H;
    CHECK(esr_init_ex(&cfg, ESR_FORMAT_RGB565) == ESR_OK);
    render_mixed_scene();
    CHECK(esr_get_error() == ESR_OK);

    /* Same pixels, packed the way the display driver packs RGB888. */
    for (y = 0; y < H; ++y)
        for (x = 0; x < W; ++x) {
            const uint8_t* p = ref[y][x];
            const uint16_t want = (uint16_t)(((p[0] & 0xF8) << 8) | ((p[1] & 0xFC) << 3) | (p[2] >> 3));
            if (c565[y][x] != want) ++mismatches;
            if (p[0] != 12 || p[1] != 34 || p[2] != 56) ++non_bg;
        }
    CHECK(mismatches == 0);
    CHECK(non_bg > W * H / 4); /* the scene really covered the target */

    /* Clear: memset path (0x0000) and generic path; nothing past the buffer. */
    esr_clear_color(0, 0, 0);
    CHECK(c565[0][0] == 0 && c565[H - 1][W - 1] == 0);
    esr_clear_color(255, 0, 0);
    CHECK(c565[0][0] == 0xF800 && c565[H - 1][W - 1] == 0xF800);
    esr_clear_color(0, 255, 255);
    CHECK(c565[H / 2][W / 3] == 0x07FF);

    /* Validation: unknown format, misaligned RGB565 buffer. */
    CHECK(esr_init_ex(&cfg, (esr_pixel_format_t)7) == ESR_ERROR_INVALID_ARGUMENT);
    cfg.color_buffer = (uint8_t*)&c565[0][0] + 1;
    CHECK(esr_init_ex(&cfg, ESR_FORMAT_RGB565) == ESR_ERROR_INVALID_ARGUMENT);
    cfg.color_buffer = &g_color[0][0][0] + 1; /* RGB888 has no alignment rule */
    CHECK(esr_init_ex(&cfg, ESR_FORMAT_RGB888) == ESR_OK);
    (void)esr_get_error();
}

/* Two contexts on the same buffers, each owning some rows, together render
   exactly what one context renders (stripes, uneven stripes, a split range). */
static void test_multi_context(void) {
    static uint8_t ref[H][W][3];
    esr_config_t cfg;
    int layout;

    init_default();
    render_mixed_scene();
    memcpy(ref, g_color, sizeof(ref));

    cfg.color_buffer = &g_color[0][0][0];
    cfg.depth_buffer = &g_depth[0][0];
    cfg.width = W;
    cfg.height = H;
    for (layout = 0; layout < 4; ++layout) {
        int slot;
        memset(g_color, 0x5A, sizeof(g_color)); /* garbage: both clears must cover it */
        for (slot = 0; slot < 2; ++slot) {
            CHECK(esr_make_current(slot) == ESR_OK);
            CHECK(esr_init(&cfg) == ESR_OK);
            switch (layout) {
            case 0: esr_set_row_bands(8, 2, slot); break;
            case 1: esr_set_row_bands(5, 2, slot); break;   /* H is not a multiple */
            case 2: esr_set_row_range(slot ? 19 : 0, slot ? H : 19); break;
            default: /* range + stripes together */
                esr_set_row_range(0, H);
                esr_set_row_bands(1, 2, slot);
                break;
            }
            render_mixed_scene();
            CHECK(esr_get_error() == ESR_OK);
        }
        CHECK(memcmp(ref, g_color, sizeof(ref)) == 0);
    }

    /* One context's rows only: the other rows keep their old content. */
    CHECK(esr_make_current(0) == ESR_OK);
    memset(g_color, 0x5A, sizeof(g_color));
    esr_set_row_bands(0, 1, 0); /* no stripes */
    esr_set_row_range(0, 10);
    esr_clear_color(1, 2, 3);
    CHECK(g_color[9][5][0] == 1 && g_color[10][5][0] == 0x5A);

    CHECK(esr_make_current(2) == ESR_ERROR_INVALID_ARGUMENT);
    CHECK(esr_get_error() == ESR_ERROR_INVALID_ARGUMENT);
    esr_set_row_range(10, 5);
    CHECK(esr_get_error() == ESR_ERROR_INVALID_ARGUMENT);
    esr_set_row_bands(8, 2, 2);
    CHECK(esr_get_error() == ESR_ERROR_INVALID_ARGUMENT);
    esr_make_current(1);
    esr_shutdown();
    esr_make_current(0);
}

static void test_far_plane(void) {
    esr_mat4_t proj, view, mvp;
    const esr_vec3_t eye = {0, 0, 0}, at = {0, 0, -1}, up = {0, 1, 0};
    int x, left = 0, right = 0;

    init_default();
    proj = esr_mat4_perspective(1.2f, (float)W / H, 0.5f, 10.0f);
    view = esr_mat4_look_at(eye, at, up);
    mvp = esr_mat4_mul(&proj, &view);
    esr_set_mvp(&mvp);

    /* Completely beyond the far plane: nothing is drawn (it used to be drawn
       with clamped depth). */
    g_tri[0] = make_vertex( 0.0f,  3.0f, -20.0f, 1, 1, 1);
    g_tri[1] = make_vertex(-4.0f, -3.0f, -20.0f, 1, 1, 1);
    g_tri[2] = make_vertex( 4.0f, -3.0f, -20.0f, 1, 1, 1);
    esr_bind_vertex_buffer(g_tri, 3, sizeof(esr_vertex_t));
    CHECK(esr_draw_indexed(CCW_IDX, 3) == 0);
    CHECK(count_non_bg(0) == 0);

    /* Crossing it: only the part in front of the far plane (left side) is drawn. */
    g_tri[0] = make_vertex(-3.0f,  2.0f,  -5.0f, 1, 1, 1);
    g_tri[1] = make_vertex(-3.0f, -2.0f,  -5.0f, 1, 1, 1);
    g_tri[2] = make_vertex( 6.0f,  0.0f, -15.0f, 1, 1, 1);
    CHECK(esr_draw_indexed(CCW_IDX, 3) > 0);
    for (x = 0; x < W; ++x) {
        if (px(x, H / 2)[0]) {
            if (x < W / 2) ++left;
            else ++right;
        }
    }
    CHECK(left > 0);
    /* The center row's edge crosses z = -10 at x = 1.5, which projects to pixel
       ~37; unclipped, the tip would reach pixel ~46. */
    CHECK(W / 2 + right - 1 >= 34 && W / 2 + right - 1 <= 39);
    CHECK(esr_get_error() == ESR_OK);
}

/* Pixel shader for the discard test: the left half (x varying < 0) returns
   the key color, the right half solid red. */
#define KEY565 0x0821u
static uint16_t key_ps(const float* varyings, const void* uniforms) {
    (void)uniforms;
    return varyings[0] < 0.0f ? (uint16_t)KEY565 : esr_rgb565(1.0f, 0.0f, 0.0f);
}

static void key_vs(const void* vertex, esr_vertex_out_t* out, const void* uniforms) {
    const my_vertex_t* v = (const my_vertex_t*)vertex;
    (void)uniforms;
    out->clip_pos.x = v->pos[0];
    out->clip_pos.y = v->pos[1];
    out->clip_pos.z = v->shade; /* depth from the shade field */
    out->clip_pos.w = 1.0f;
    out->varyings[0] = v->pos[0];
    out->varying_count = 1;
}

static void test_discard_key(void) {
    static const uint16_t quad_idx[6] = {0, 1, 2, 0, 2, 3};
    my_vertex_t near_q[4];
    esr_vertex_t back[4];
    const float xs[4] = {-0.9f, 0.9f, 0.9f, -0.9f}, ys[4] = {-0.9f, -0.9f, 0.9f, 0.9f};
    int i;
    const int lx = W / 4, rx = 3 * W / 4, y = H / 2;

    memset(near_q, 0, sizeof(near_q));
    for (i = 0; i < 4; ++i) {
        near_q[i].pos[0] = xs[i];
        near_q[i].pos[1] = ys[i];
        near_q[i].shade = -0.5f; /* nearer than the back quad */
    }

    /* Off (default): the key is an ordinary color and depth is written. */
    init_default();
    esr_clear_color(0, 0, 0);
    esr_clear_depth(1.0f);
    esr_bind_shaders(key_vs, key_ps, NULL);
    esr_bind_vertex_buffer(near_q, 4, sizeof(my_vertex_t));
    CHECK(esr_draw_indexed(quad_idx, 6) > 0);
    CHECK(px(lx, y)[0] != 0 || px(lx, y)[1] != 0 || px(lx, y)[2] != 0);
    CHECK(g_depth[y][lx] < 0xFFFF);

    /* On: key pixels write neither color nor depth. */
    init_default();
    esr_clear_color(0, 0, 0);
    esr_clear_depth(1.0f);
    esr_bind_shaders(key_vs, key_ps, NULL);
    esr_set_discard_key(1, (uint16_t)KEY565);
    esr_bind_vertex_buffer(near_q, 4, sizeof(my_vertex_t));
    CHECK(esr_draw_indexed(quad_idx, 6) > 0);
    CHECK(px(lx, y)[0] == 0 && px(lx, y)[1] == 0 && px(lx, y)[2] == 0);
    CHECK(g_depth[y][lx] == 0xFFFF);
    CHECK(px(rx, y)[0] == 255 && px(rx, y)[1] == 0);
    CHECK(g_depth[y][rx] < 0xFFFF);

    /* A farther surface drawn afterwards shows through the holes only. */
    esr_set_discard_key(0, 0);
    esr_bind_shaders(NULL, NULL, NULL);
    back[0] = make_vertex(-1.0f, -1.0f, 0.5f, 0, 1, 0);
    back[1] = make_vertex( 1.0f, -1.0f, 0.5f, 0, 1, 0);
    back[2] = make_vertex( 1.0f,  1.0f, 0.5f, 0, 1, 0);
    back[3] = make_vertex(-1.0f,  1.0f, 0.5f, 0, 1, 0);
    esr_bind_vertex_buffer(back, 4, sizeof(esr_vertex_t));
    esr_draw_indexed(quad_idx, 6);
    CHECK(px(lx, y)[1] == 255);                     /* green through the hole */
    CHECK(px(rx, y)[0] == 255 && px(rx, y)[1] == 0); /* red kept in front     */
    CHECK(esr_get_error() == ESR_OK);
}

static void test_validation(void) {
    static const uint16_t bad_idx[6] = {0, 1, 2, 0, 1, 3};
    init_default();
    set_solid_tri(0.0f, 1.0f, 1.0f, 1.0f);

    /* No vertex buffer bound. */
    CHECK(esr_draw_indexed(CCW_IDX, 3) == 0);
    CHECK(esr_get_error() == ESR_ERROR_INVALID_STATE);

    /* Out-of-range index rejects the whole draw before rendering anything. */
    esr_bind_vertex_buffer(g_tri, 3, sizeof(esr_vertex_t));
    CHECK(esr_draw_indexed(bad_idx, 6) == 0);
    CHECK(esr_get_error() == ESR_ERROR_INVALID_ARGUMENT);
    CHECK(count_non_bg(0) == 0);

    /* NULL indices with a non-zero count. */
    CHECK(esr_draw_indexed(NULL, 3) == 0);
    CHECK(esr_get_error() == ESR_ERROR_INVALID_ARGUMENT);

    /* Built-in path needs stride >= sizeof(esr_vertex_t). */
    esr_bind_vertex_buffer(g_tri, 3, 4);
    CHECK(esr_draw_indexed(CCW_IDX, 3) == 0);
    CHECK(esr_get_error() == ESR_ERROR_INVALID_STATE);

    /* Bad bindings / enums leave state untouched. */
    esr_bind_vertex_buffer(g_tri, 3, 0);
    CHECK(esr_get_error() == ESR_ERROR_INVALID_ARGUMENT);
    esr_set_cull_mode((esr_cull_mode_t)42);
    CHECK(esr_get_error() == ESR_ERROR_INVALID_ENUM);
    esr_set_depth_func((esr_depth_func_t)42);
    esr_set_polygon_mode((esr_polygon_mode_t)42);
    esr_set_interp_mode((esr_interp_mode_t)42);
    esr_set_front_face((esr_front_face_t)42);
    CHECK(esr_get_error() == ESR_ERROR_INVALID_ENUM);

    /* Errors are sticky: the first one is reported. */
    esr_set_mvp(NULL);
    esr_set_cull_mode((esr_cull_mode_t)42);
    CHECK(esr_get_error() == ESR_ERROR_INVALID_ARGUMENT);
    CHECK(esr_get_error() == ESR_OK);
}

static void test_matrices(void) {
    esr_mat4_t id = esr_mat4_identity(), proj, view, model, vm, mvp;
    esr_vec4_t v = {1.0f, 2.0f, 3.0f, 1.0f}, r;
    esr_vec3_t eye = {0.0f, 0.0f, 0.0f}, target = {0.0f, 0.0f, -1.0f}, up = {0.0f, 1.0f, 0.0f};

    r = esr_mat4_mul_vec4(&id, v);
    CHECK(r.x == 1.0f && r.y == 2.0f && r.z == 3.0f && r.w == 1.0f);
    model = esr_mat4_translate(1.0f, 0.0f, 0.0f);
    r = esr_mat4_mul_vec4(&model, v);
    CHECK(r.x == 2.0f);
    model = esr_mat4_rotate_z(1.5707963f);
    r = esr_mat4_mul_vec4(&model, v);
    CHECK(fabsf(r.x + 2.0f) < 1e-5f && fabsf(r.y - 1.0f) < 1e-5f);

    /* Full camera: triangle 2.5 units in front renders in the center. */
    init_default();
    proj  = esr_mat4_perspective(1.0471976f, (float)W / (float)H, 0.1f, 100.0f);
    view  = esr_mat4_look_at(eye, target, up);
    model = esr_mat4_translate(0.0f, 0.0f, -2.5f);
    vm    = esr_mat4_mul(&view, &model);
    mvp   = esr_mat4_mul(&proj, &vm);
    esr_set_mvp(&mvp);
    esr_set_cull_mode(ESR_CULL_BACK);
    set_solid_tri(0.0f, 0.0f, 1.0f, 0.0f);
    esr_bind_vertex_buffer(g_tri, 3, sizeof(esr_vertex_t));
    CHECK(esr_draw_indexed(CCW_IDX, 3) > 0);
    CHECK(near_u8(px(W / 2, H / 2)[1], 255, 0));
    CHECK(g_depth[H / 2][W / 2] > 0x8000 && g_depth[H / 2][W / 2] < 0xFFFF);
    CHECK(esr_get_error() == ESR_OK);
}

static void test_lighting(void) {
    const esr_light_t sun = {{0.0f, 0.0f, 2.0f}, {0.5f, 0.5f, 0.5f}, {0.25f, 0.25f, 0.25f}};
    const esr_light_t bad = {{0.0f, 0.0f, 0.0f}, {1.0f, 1.0f, 1.0f}, {0.0f, 0.0f, 0.0f}};
    esr_fog_t fog;
    esr_mat4_t model;

    init_default();
    set_solid_tri(0.0f, 1.0f, 1.0f, 1.0f); /* CCW, identity MVP: normal +Z */
    esr_bind_vertex_buffer(g_tri, 3, sizeof(esr_vertex_t));
    esr_set_depth_test(0);

    /* Off by default: unlit color. */
    CHECK(esr_draw_indexed(CCW_IDX, 3) > 0);
    CHECK(px(W / 2, H / 2)[0] == 255);

    /* Sun facing the triangle: ambient + diffuse = 0.75 (direction is normalized). */
    esr_set_light(&sun);
    CHECK(esr_get_error() == ESR_OK);
    CHECK(esr_draw_indexed(CCW_IDX, 3) > 0);
    CHECK(near_u8(px(W / 2, H / 2)[0], 191, 2));
    CHECK(near_u8(px(W / 2, H / 2)[2], 191, 2));

    /* The model matrix turns the face normal: +Z -> +X, sun along +Z -> ambient only. */
    model = esr_mat4_rotate_y(1.5707963f);
    esr_set_model(&model);
    CHECK(esr_draw_indexed(CCW_IDX, 3) > 0);
    CHECK(near_u8(px(W / 2, H / 2)[0], 64, 2));
    model = esr_mat4_identity();
    esr_set_model(&model);

    /* CW front face flips the normal (seen from behind): ambient only. */
    esr_set_front_face(ESR_FRONT_FACE_CW);
    CHECK(esr_draw_indexed(CCW_IDX, 3) > 0);
    CHECK(near_u8(px(W / 2, H / 2)[0], 64, 2));
    esr_set_front_face(ESR_FRONT_FACE_CCW);

    /* Invalid light is rejected and keeps the previous one. */
    esr_set_light(&bad);
    CHECK(esr_get_error() == ESR_ERROR_INVALID_ARGUMENT);
    CHECK(esr_draw_indexed(CCW_IDX, 3) > 0);
    CHECK(near_u8(px(W / 2, H / 2)[0], 191, 2));

    /* NULL disables lighting. */
    esr_set_light(NULL);
    CHECK(esr_draw_indexed(CCW_IDX, 3) > 0);
    CHECK(px(W / 2, H / 2)[0] == 255);

    /* Fog: identity MVP -> view distance w = 1. end <= 1 -> fully fogged. */
    fog.start = 0.0f;
    fog.end = 0.5f;
    fog.color.x = 0.0f; fog.color.y = 0.0f; fog.color.z = 1.0f;
    esr_set_fog(&fog);
    CHECK(esr_get_error() == ESR_OK);
    CHECK(esr_draw_indexed(CCW_IDX, 3) > 0);
    CHECK(near_u8(px(W / 2, H / 2)[0], 0, 2));
    CHECK(near_u8(px(W / 2, H / 2)[2], 255, 2));

    /* Half way: start 0, end 2 -> 50 % blend. */
    fog.end = 2.0f;
    esr_set_fog(&fog);
    CHECK(esr_draw_indexed(CCW_IDX, 3) > 0);
    CHECK(near_u8(px(W / 2, H / 2)[0], 128, 2));
    CHECK(near_u8(px(W / 2, H / 2)[2], 255, 2));

    /* Invalid range rejected; NULL disables fog. */
    fog.end = fog.start;
    esr_set_fog(&fog);
    CHECK(esr_get_error() == ESR_ERROR_INVALID_ARGUMENT);
    esr_set_fog(NULL);
    CHECK(esr_draw_indexed(CCW_IDX, 3) > 0);
    CHECK(px(W / 2, H / 2)[0] == 255);

    esr_set_model(NULL);
    CHECK(esr_get_error() == ESR_ERROR_INVALID_ARGUMENT);

    /* Re-init resets lighting to off. */
    esr_set_light(&sun);
    init_default();
    esr_bind_vertex_buffer(g_tri, 3, sizeof(esr_vertex_t));
    CHECK(esr_draw_indexed(CCW_IDX, 3) > 0);
    CHECK(px(W / 2, H / 2)[0] == 255);

    /* Needs a context. */
    esr_shutdown();
    (void)esr_get_error();
    esr_set_light(&sun);
    CHECK(esr_get_error() == ESR_ERROR_NOT_INITIALIZED);
    esr_set_fog(NULL);
    CHECK(esr_get_error() == ESR_ERROR_NOT_INITIALIZED);
    esr_set_model(&model);
    CHECK(esr_get_error() == ESR_ERROR_NOT_INITIALIZED);
    CHECK(esr_get_error() == ESR_OK);
}

int main(void) {
    test_lifecycle();
    test_clear();
    test_builtin_draw();
    test_culling();
    test_polygon_mode();
    test_depth();
    test_custom_shaders();
    test_flat_interp();
    test_viewport();
    test_validation();
    test_matrices();
    test_lighting();
    test_rgb565();
    test_multi_context();
    test_far_plane();
    test_discard_key();
    esr_shutdown();

    printf("test_esr_api: %d checks, %d failures\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
