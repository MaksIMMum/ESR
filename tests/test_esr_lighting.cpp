/**
 * test_esr_lighting.cpp - Unit tests for global directional lighting and fog.
 *
 * Tests:
 *   1. face_normal(): unit length, right-hand rule, degenerate triangle.
 *   2. world_face_normal(): follows model rotation, non-uniform scale, CW flip.
 *   3. Closed convex meshes (cube, pyramid, icosphere): every front-face normal
 *      points out of the mesh with the winding used by the demo.
 *   4. lambert_intensity(): ambient floor, full diffuse, back side clamped.
 *   5. fog_factor(): clamped linear ramp, degenerate range.
 *   6. light_triangle(): disabled = passthrough, lit colors, fog towards sky,
 *      positions untouched, colors clamped.
 *   7. draw_mesh_lit(): sun-facing side of a cube is brighter than the side
 *      facing away, and rotating the object changes the shading.
 *   8. draw_mesh_lit(): far geometry fades into the fog color.
 */
#include <stdio.h>
#include <cmath>
#include <cstring>
#include "esr/esr_lighting.hpp"
#include "esr/esr_mesh.hpp"
#include "esr/esr_raster.hpp"

#include "models/cube.h"
#include "models/pyramid.h"
#include "models/icosphere.h"

using namespace esr;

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

static bool feq(float a, float b, float eps = 1e-5f) {
    return std::fabs(a - b) <= eps;
}

static bool veq(Vec3 a, Vec3 b, float eps = 1e-5f) {
    return feq(a.x, b.x, eps) && feq(a.y, b.y, eps) && feq(a.z, b.z, eps);
}

/* ------------------------------------------------------------------ */

static void test_face_normal() {
    // CCW in the XY plane (seen from +Z) -> +Z.
    const Vec3 n = face_normal({0, 0, 0}, {2, 0, 0}, {0, 3, 0});
    CHECK(veq(n, {0, 0, 1}));
    CHECK(feq(vec3_length(n), 1.0f));

    // Reversed winding -> -Z.
    CHECK(veq(face_normal({0, 0, 0}, {0, 3, 0}, {2, 0, 0}), {0, 0, -1}));

    // Degenerate (collinear) triangle -> zero vector, never NaN.
    const Vec3 d = face_normal({0, 0, 0}, {1, 1, 1}, {2, 2, 2});
    CHECK(veq(d, {0, 0, 0}));
}

static void test_world_face_normal() {
    const Vec3 p0{0, 0, 0}, p1{1, 0, 0}, p2{0, 1, 0}; // +Z facing, CCW

    CHECK(veq(world_face_normal(mat4_identity(), p0, p1, p2), {0, 0, 1}));

    // Rotate the object 90 deg around Y: +Z normal turns into +X.
    const Mat4 ry = mat4_rotate_y(deg_to_rad(90.0f));
    CHECK(veq(world_face_normal(ry, p0, p1, p2), {1, 0, 0}, 1e-4f));

    // Translation does not change the normal.
    const Mat4 t = mat4_translate({5, -3, 7});
    CHECK(veq(world_face_normal(t, p0, p1, p2), {0, 0, 1}));

    // Non-uniform scale: tilted face (normal (1,0,1)/sqrt2), scale x by 2.
    // The correct world normal is (1,0,2)/sqrt5 (inverse-transpose), which the
    // world-space cross product gives directly.
    const Vec3 q0{1, 0, 0}, q1{0, 1, 1}, q2{0, 0, 1};
    const Vec3 nq = world_face_normal(mat4_scale({2, 1, 1}), q0, q1, q2);
    const float s5 = 1.0f / std::sqrt(5.0f);
    CHECK(veq(nq, {1.0f * s5, 0.0f, 2.0f * s5}, 1e-4f));

    // CW front faces get the normal flipped so it still points outwards.
    CHECK(veq(world_face_normal(mat4_identity(), p0, p1, p2, WindingOrder::CW), {0, 0, -1}));
}

/** Every front-face normal of a closed convex mesh must point away from its center. */
static bool normals_point_outward(const Mesh3D& mesh, WindingOrder front_face) {
    Vec3 center{0, 0, 0};
    for (uint32_t i = 0; i < mesh.vertex_count; ++i) {
        center = vec3_add(center, mesh.vertices[i].position);
    }
    center = vec3_scale(center, 1.0f / static_cast<float>(mesh.vertex_count));

    const Mat4 id = mat4_identity();
    for (uint32_t i = 0; i + 2 < mesh.index_count; i += 3) {
        const Vec3 a = mesh.vertices[mesh.indices[i + 0]].position;
        const Vec3 b = mesh.vertices[mesh.indices[i + 1]].position;
        const Vec3 c = mesh.vertices[mesh.indices[i + 2]].position;
        const Vec3 fc = vec3_scale(vec3_add(vec3_add(a, b), c), 1.0f / 3.0f);
        const Vec3 n = world_face_normal(id, a, b, c, front_face);
        if (!(vec3_dot(n, vec3_sub(fc, center)) > 0.0f)) {
            return false;
        }
    }
    return true;
}

static void test_mesh_normals_outward() {
    // Same winding conventions as main/main.cpp MODELS[].
    CHECK(normals_point_outward(CUBE_MESH, WindingOrder::CW));
    CHECK(normals_point_outward(PYRAMID_MESH, WindingOrder::CCW));
    CHECK(normals_point_outward(ICOSPHERE_MESH, WindingOrder::CCW));
}

static void test_lambert() {
    const DirectionalLight sun = make_directional_light({0, 2, 0}, {0.8f, 0.8f, 0.8f},
                                                        {0.2f, 0.1f, 0.0f});
    CHECK(veq(sun.direction, {0, 1, 0}));

    // Facing the light: ambient + full diffuse.
    CHECK(veq(lambert_intensity({0, 1, 0}, sun), {1.0f, 0.9f, 0.8f}));
    // Perpendicular: ambient only.
    CHECK(veq(lambert_intensity({1, 0, 0}, sun), {0.2f, 0.1f, 0.0f}));
    // Facing away: clamped to ambient, never darker.
    CHECK(veq(lambert_intensity({0, -1, 0}, sun), {0.2f, 0.1f, 0.0f}));
    // 60 degrees: cos = 0.5.
    const Vec3 n60{std::sin(deg_to_rad(60.0f)), std::cos(deg_to_rad(60.0f)), 0.0f};
    CHECK(veq(lambert_intensity(n60, sun), {0.6f, 0.5f, 0.4f}, 1e-4f));
}

static void test_fog_factor() {
    FogParams fog;
    fog.start = 10.0f;
    fog.end = 30.0f;
    CHECK(feq(fog_factor(0.0f, fog), 0.0f));
    CHECK(feq(fog_factor(10.0f, fog), 0.0f));
    CHECK(feq(fog_factor(20.0f, fog), 0.5f));
    CHECK(feq(fog_factor(30.0f, fog), 1.0f));
    CHECK(feq(fog_factor(500.0f, fog), 1.0f));

    // Degenerate range: hard step at start.
    fog.end = fog.start;
    CHECK(feq(fog_factor(9.0f, fog), 0.0f));
    CHECK(feq(fog_factor(10.0f, fog), 1.0f));
}

static void test_light_triangle() {
    const Vertex3D tri[3] = {
        {{0, 0, 0}, {1.0f, 0.5f, 0.25f}},
        {{1, 0, 0}, {1.0f, 0.5f, 0.25f}},
        {{0, 1, 0}, {1.0f, 0.5f, 0.25f}},
    }; // +Z facing (CCW)
    const Mat4 id = mat4_identity();
    Vertex3D out[3];

    // Everything disabled: exact passthrough.
    LightingState ls;
    light_triangle(tri, id, id, ls, WindingOrder::CCW, out);
    for (int i = 0; i < 3; ++i) {
        CHECK(veq(out[i].position, tri[i].position));
        CHECK(veq(out[i].color, tri[i].color));
    }

    // Sun along +Z, half diffuse + 0.25 ambient -> factor 0.75.
    ls.lighting_enabled = true;
    ls.light = make_directional_light({0, 0, 1}, {0.5f, 0.5f, 0.5f}, {0.25f, 0.25f, 0.25f});
    light_triangle(tri, id, id, ls, WindingOrder::CCW, out);
    for (int i = 0; i < 3; ++i) {
        CHECK(veq(out[i].position, tri[i].position));
        CHECK(veq(out[i].color, {0.75f, 0.375f, 0.1875f}));
    }

    // Same triangle treated as CW-front: normal is -Z, sun behind -> ambient only.
    light_triangle(tri, id, id, ls, WindingOrder::CW, out);
    CHECK(veq(out[0].color, {0.25f, 0.125f, 0.0625f}));

    // Over-bright light is clamped to 1.
    ls.light = make_directional_light({0, 0, 1}, {2.0f, 2.0f, 2.0f}, {0.5f, 0.5f, 0.5f});
    light_triangle(tri, id, id, ls, WindingOrder::CCW, out);
    CHECK(veq(out[0].color, {1.0f, 1.0f, 0.625f}));

    // Fog: identity "MVP" gives w = 1 for every vertex -> fully fogged when end <= 1.
    ls.lighting_enabled = false;
    ls.fog_enabled = true;
    ls.fog.start = 0.0f;
    ls.fog.end = 1.0f;
    ls.fog.color = {0.5f, 0.7f, 0.9f};
    light_triangle(tri, id, id, ls, WindingOrder::CCW, out);
    CHECK(veq(out[1].color, {0.5f, 0.7f, 0.9f}));

    // Half way: end = 2 -> f = 0.5.
    ls.fog.end = 2.0f;
    light_triangle(tri, id, id, ls, WindingOrder::CCW, out);
    CHECK(veq(out[2].color, {0.75f, 0.6f, 0.575f}));
}

/* ------------------------------------------------------------------ */
/* Rendering                                                            */
/* ------------------------------------------------------------------ */

static const int W = 96;
static const int H = 72;
static uint8_t g_fb[H * W * 3];
static uint16_t g_db[H * W];

static float luminance_at(int x, int y) {
    const uint8_t* p = &g_fb[(y * W + x) * 3];
    return 0.299f * p[0] + 0.587f * p[1] + 0.114f * p[2];
}

/** Average luminance of non-background pixels in a column range. */
static float avg_luminance(int x0, int x1) {
    float sum = 0.0f;
    int n = 0;
    for (int y = 0; y < H; ++y) {
        for (int x = x0; x < x1; ++x) {
            const uint8_t* p = &g_fb[(y * W + x) * 3];
            if (p[0] || p[1] || p[2]) {
                sum += luminance_at(x, y);
                ++n;
            }
        }
    }
    return n ? sum / static_cast<float>(n) : -1.0f;
}

static int render_cube(float angle_y, const LightingState& ls, float dist = 5.0f) {
    memset(g_fb, 0, sizeof(g_fb));
    Framebuffer fb{g_fb, W, H};
    DepthBuffer db{g_db, W, H};
    clear_depth(db);

    const Mat4 proj = mat4_perspective(deg_to_rad(60.0f), (float)W / (float)H, 0.1f, 100.0f);
    const Mat4 view = mat4_look_at({0, 0, dist}, {0, 0, 0}, {0, 1, 0});
    const Mat4 model = mat4_rotate_y(angle_y);
    const Mat4 mvp = mat4_mul_mat4(proj, mat4_mul_mat4(view, model));
    const Viewport vp{0, 0, (float)W, (float)H, 0, 1};

    PipelineState st;
    st.cull_mode = CullMode::Back;
    st.front_face = WindingOrder::CW;
    st.interp_mode = InterpMode::Flat;
    return draw_mesh_lit(CUBE_MESH, model, mvp, ls, vp, fb, &db, st);
}

static void test_draw_mesh_lit_shading() {
    // Cube turned 45 deg: two side faces visible, left half (-X face) and right
    // half (+Z face rotated to +X/+Z). Sun from the right (+X).
    LightingState ls;
    ls.lighting_enabled = true;
    ls.light = make_directional_light({1, 0, 0}, {0.8f, 0.8f, 0.8f}, {0.2f, 0.2f, 0.2f});

    CHECK(render_cube(deg_to_rad(45.0f), ls) > 0);
    const float left = avg_luminance(0, W / 2 - 2);
    const float right = avg_luminance(W / 2 + 2, W);
    CHECK(left >= 0.0f && right >= 0.0f);
    CHECK(right > left + 20.0f); // sun-facing side clearly brighter

    // Same pose, sun from the left: shading flips.
    ls.light = make_directional_light({-1, 0, 0}, {0.8f, 0.8f, 0.8f}, {0.2f, 0.2f, 0.2f});
    render_cube(deg_to_rad(45.0f), ls);
    CHECK(avg_luminance(0, W / 2 - 2) > avg_luminance(W / 2 + 2, W) + 20.0f);

    // Rotating the object under a fixed sun changes the result.
    ls.light = make_directional_light({1, 0.3f, 0.5f}, {0.8f, 0.8f, 0.8f}, {0.2f, 0.2f, 0.2f});
    render_cube(deg_to_rad(10.0f), ls);
    const float a = avg_luminance(0, W);
    render_cube(deg_to_rad(100.0f), ls);
    const float b = avg_luminance(0, W);
    CHECK(std::fabs(a - b) > 1.0f);

    // Lighting off: identical to plain draw_mesh().
    LightingState off;
    const int lit_px = render_cube(deg_to_rad(30.0f), off);
    uint8_t ref[sizeof(g_fb)];
    memcpy(ref, g_fb, sizeof(g_fb));
    {
        memset(g_fb, 0, sizeof(g_fb));
        Framebuffer fb{g_fb, W, H};
        DepthBuffer db{g_db, W, H};
        clear_depth(db);
        const Mat4 proj = mat4_perspective(deg_to_rad(60.0f), (float)W / (float)H, 0.1f, 100.0f);
        const Mat4 view = mat4_look_at({0, 0, 5}, {0, 0, 0}, {0, 1, 0});
        const Mat4 mvp = mat4_mul_mat4(proj, mat4_mul_mat4(view, mat4_rotate_y(deg_to_rad(30.0f))));
        const Viewport vp{0, 0, (float)W, (float)H, 0, 1};
        PipelineState st;
        st.cull_mode = CullMode::Back;
        st.front_face = WindingOrder::CW;
        st.interp_mode = InterpMode::Flat;
        CHECK(draw_mesh(CUBE_MESH, mvp, vp, fb, &db, st) == lit_px);
    }
    CHECK(memcmp(ref, g_fb, sizeof(g_fb)) == 0);
}

static void test_draw_mesh_lit_fog() {
    LightingState ls;
    ls.fog_enabled = true;
    ls.fog.start = 4.0f;
    ls.fog.end = 30.0f;
    ls.fog.color = {0.5f, 0.75f, 1.0f};

    // Near cube: mostly unfogged.
    render_cube(0.0f, ls, 5.0f);
    const uint8_t* c_near = &g_fb[(H / 2 * W + W / 2) * 3];
    const int near_r = c_near[0], near_b = c_near[2];

    // Beyond fog.end: center pixel is the fog color.
    render_cube(0.0f, ls, 32.0f);
    const uint8_t* c_far = &g_fb[(H / 2 * W + W / 2) * 3];
    CHECK(std::abs(c_far[0] - 127) <= 6);
    CHECK(std::abs(c_far[1] - 191) <= 6);
    CHECK(std::abs(c_far[2] - 255) <= 6);

    // Near differs from the fog color (the +Z face is magenta/white-ish).
    CHECK(std::abs(near_r - c_far[0]) + std::abs(near_b - c_far[2]) > 20);
}

int main() {
    printf("Running ESR Lighting unit tests...\n");

    test_face_normal();
    test_world_face_normal();
    test_mesh_normals_outward();
    test_lambert();
    test_fog_factor();
    test_light_triangle();
    test_draw_mesh_lit_shading();
    test_draw_mesh_lit_fog();

    printf("ESR Lighting tests completed: %d checks, %d failed.\n", g_checks, g_failures);
    return (g_failures == 0) ? 0 : 1;
}
