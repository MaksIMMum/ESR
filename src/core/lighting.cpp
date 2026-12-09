#include "esr/esr_lighting.hpp"

namespace esr {

static inline float clamp01(float v) {
    return v < 0.0f ? 0.0f : (v > 1.0f ? 1.0f : v);
}

static inline Vec3 transform_point(const Mat4& m, Vec3 p) {
    // Affine transform (w = 1): column-major, element (row, col) = m[col * 4 + row].
    return Vec3{m.m[0] * p.x + m.m[4] * p.y + m.m[8]  * p.z + m.m[12],
                m.m[1] * p.x + m.m[5] * p.y + m.m[9]  * p.z + m.m[13],
                m.m[2] * p.x + m.m[6] * p.y + m.m[10] * p.z + m.m[14]};
}

/** Clip-space w of an object-space point: the view depth for a perspective projection. */
static inline float clip_w(const Mat4& mvp, Vec3 p) {
    return mvp.m[3] * p.x + mvp.m[7] * p.y + mvp.m[11] * p.z + mvp.m[15];
}

Vec3 face_normal(Vec3 p0, Vec3 p1, Vec3 p2) {
    return vec3_normalize(vec3_cross(vec3_sub(p1, p0), vec3_sub(p2, p0)));
}

Vec3 world_face_normal(const Mat4& model, Vec3 p0, Vec3 p1, Vec3 p2, WindingOrder front_face) {
    const Vec3 n = face_normal(transform_point(model, p0),
                               transform_point(model, p1),
                               transform_point(model, p2));
    return (front_face == WindingOrder::CW) ? vec3_scale(n, -1.0f) : n;
}

Vec3 lambert_intensity(Vec3 normal, const DirectionalLight& light) {
    float n_dot_l = vec3_dot(normal, light.direction);
    if (!(n_dot_l > 0.0f)) n_dot_l = 0.0f; // back-facing to the sun (or NaN): ambient only
    return Vec3{light.ambient.x + light.diffuse.x * n_dot_l,
                light.ambient.y + light.diffuse.y * n_dot_l,
                light.ambient.z + light.diffuse.z * n_dot_l};
}

float fog_factor(float view_distance, const FogParams& fog) {
    const float range = fog.end - fog.start;
    if (!(range > 0.0f)) {
        return view_distance >= fog.start ? 1.0f : 0.0f;
    }
    return clamp01((view_distance - fog.start) / range);
}

void light_triangle(const Vertex3D in[3],
                    const Mat4& model,
                    const Mat4& mvp,
                    const LightingState& lighting,
                    WindingOrder front_face,
                    Vertex3D out[3]) {
    out[0] = in[0];
    out[1] = in[1];
    out[2] = in[2];

    if (lighting.lighting_enabled) {
        const Vec3 n = world_face_normal(model, in[0].position, in[1].position, in[2].position,
                                         front_face);
        const Vec3 k = lambert_intensity(n, lighting.light);
        for (int i = 0; i < 3; ++i) {
            out[i].color = Vec3{clamp01(in[i].color.x * k.x),
                                clamp01(in[i].color.y * k.y),
                                clamp01(in[i].color.z * k.z)};
        }
    }

    if (lighting.fog_enabled) {
        const Vec3 fc = lighting.fog.color;
        for (int i = 0; i < 3; ++i) {
            const float f = fog_factor(clip_w(mvp, in[i].position), lighting.fog);
            const Vec3 c = out[i].color;
            out[i].color = Vec3{c.x + (fc.x - c.x) * f,
                                c.y + (fc.y - c.y) * f,
                                c.z + (fc.z - c.z) * f};
        }
    }
}

} // namespace esr
