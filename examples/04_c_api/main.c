/**
 * 04_c_api - Minimal ESR program written against the public C API only.
 *
 * Renders a vertex-colored cube (built-in vertex path) next to a cube shaded by
 * custom vertex + pixel shaders, then writes output/desktop/c_api.ppm.
 *
 * Build: part of the desktop CMake build (target `esr_c_api_example`), or by hand:
 *   cc -std=c99 -Iinclude examples/04_c_api/main.c -L<build> -lesr -lm
 */
#include <math.h>
#include <stdio.h>

#include "esr/esr.h"

#define W 160
#define H 120

static uint8_t  color_buf[H][W][3];
static uint16_t depth_buf[H][W];

/* Unit cube, one color per corner. Front faces are counter-clockwise. */
static const esr_vertex_t CUBE_VERTS[8] = {
    {{-0.5f, -0.5f,  0.5f}, {1.0f, 0.2f, 0.2f}},
    {{ 0.5f, -0.5f,  0.5f}, {0.2f, 1.0f, 0.2f}},
    {{ 0.5f,  0.5f,  0.5f}, {0.2f, 0.2f, 1.0f}},
    {{-0.5f,  0.5f,  0.5f}, {1.0f, 1.0f, 0.2f}},
    {{-0.5f, -0.5f, -0.5f}, {1.0f, 0.2f, 1.0f}},
    {{ 0.5f, -0.5f, -0.5f}, {0.2f, 1.0f, 1.0f}},
    {{ 0.5f,  0.5f, -0.5f}, {1.0f, 1.0f, 1.0f}},
    {{-0.5f,  0.5f, -0.5f}, {0.4f, 0.4f, 0.4f}},
};

static const uint16_t CUBE_IDX[36] = {
    0, 1, 2,  0, 2, 3, /* +Z */
    5, 4, 7,  5, 7, 6, /* -Z */
    1, 5, 6,  1, 6, 2, /* +X */
    4, 0, 3,  4, 3, 7, /* -X */
    3, 2, 6,  3, 6, 7, /* +Y */
    4, 5, 1,  4, 1, 0, /* -Y */
};

/* ---- custom shaders: depth-based fog over a single tint --------------- */

typedef struct {
    esr_mat4_t mvp;
    float      tint[3];
} fog_uniforms_t;

static void fog_vs(const void* vertex, esr_vertex_out_t* out, const void* uniforms) {
    const esr_vertex_t* v = (const esr_vertex_t*)vertex;
    const fog_uniforms_t* u = (const fog_uniforms_t*)uniforms;
    const esr_vec4_t p = {v->position.x, v->position.y, v->position.z, 1.0f};
    out->clip_pos = esr_mat4_mul_vec4(&u->mvp, p);
    out->varyings[0] = out->clip_pos.w; /* view distance */
    out->varying_count = 1;
}

static uint16_t fog_ps(const float* varyings, const void* uniforms) {
    const fog_uniforms_t* u = (const fog_uniforms_t*)uniforms;
    float k = 1.0f - (varyings[0] - 2.4f) * 1.2f; /* nearer = brighter */
    if (k < 0.2f) k = 0.2f;
    if (k > 1.0f) k = 1.0f;
    return esr_rgb565(u->tint[0] * k, u->tint[1] * k, u->tint[2] * k);
}

static esr_mat4_t model_view_proj(const esr_mat4_t* view_proj, float x, float angle) {
    const esr_mat4_t t  = esr_mat4_translate(x, 0.0f, -3.0f);
    const esr_mat4_t ry = esr_mat4_rotate_y(angle);
    const esr_mat4_t rx = esr_mat4_rotate_x(0.5f);
    const esr_mat4_t r  = esr_mat4_mul(&rx, &ry);
    const esr_mat4_t m  = esr_mat4_mul(&t, &r);
    return esr_mat4_mul(view_proj, &m);
}

int main(void) {
    const esr_config_t cfg = {&color_buf[0][0][0], &depth_buf[0][0], W, H};
    const esr_vec3_t eye = {0.0f, 0.0f, 0.0f}, target = {0.0f, 0.0f, -1.0f}, up = {0.0f, 1.0f, 0.0f};
    esr_mat4_t proj, view, view_proj, mvp;
    fog_uniforms_t fog;
    uint32_t pixels = 0;
    esr_result_t err;
    FILE* f;

    if (esr_init(&cfg) != ESR_OK) {
        fprintf(stderr, "esr_init failed\n");
        return 1;
    }

    proj = esr_mat4_perspective(1.0471976f /* 60 deg */, (float)W / (float)H, 0.1f, 100.0f);
    view = esr_mat4_look_at(eye, target, up);
    view_proj = esr_mat4_mul(&proj, &view);

    esr_set_cull_mode(ESR_CULL_BACK);
    esr_set_interp_mode(ESR_INTERP_PERSPECTIVE);
    esr_clear_color(16, 16, 24);
    esr_clear_depth(1.0f);
    esr_bind_vertex_buffer(CUBE_VERTS, 8, sizeof(esr_vertex_t));

    /* Left: built-in vertex path (MVP + vertex colors). */
    mvp = model_view_proj(&view_proj, -0.9f, 0.6f);
    esr_set_mvp(&mvp);
    pixels += esr_draw_indexed(CUBE_IDX, 36);

    /* Right: same vertex buffer, custom shaders. */
    fog.mvp = model_view_proj(&view_proj, 0.9f, -0.6f);
    fog.tint[0] = 1.0f; fog.tint[1] = 0.6f; fog.tint[2] = 0.1f;
    esr_bind_shaders(fog_vs, fog_ps, &fog);
    pixels += esr_draw_indexed(CUBE_IDX, 36);

    err = esr_get_error();
    if (err != ESR_OK) {
        fprintf(stderr, "ESR error: %s\n", esr_result_string(err));
        return 1;
    }

    f = fopen("output/desktop/c_api.ppm", "wb");
    if (!f) {
        perror("output/desktop/c_api.ppm");
        return 1;
    }
    fprintf(f, "P6\n%d %d\n255\n", W, H);
    fwrite(color_buf, 1, sizeof(color_buf), f);
    fclose(f);

    printf("ESR %d.%d.%d C API example: %u pixels -> output/desktop/c_api.ppm\n",
           ESR_VERSION_MAJOR, ESR_VERSION_MINOR, ESR_VERSION_PATCH, (unsigned)pixels);
    esr_shutdown();
    return 0;
}
