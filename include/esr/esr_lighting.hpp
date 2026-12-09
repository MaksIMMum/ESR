#ifndef ESR_LIGHTING_HPP
#define ESR_LIGHTING_HPP

/**
 * esr_lighting.hpp - Global directional lighting + distance fog.
 *
 * One directional "sun" light shared by every object in the scene, applied
 * per triangle in the geometry stage of the built-in (non-shader) vertex path:
 *
 *   1. Face normal: the triangle is moved to world space with the model matrix
 *      and N = normalize((p1 - p0) x (p2 - p0)). No normals need to be stored
 *      in the mesh, so every Mesh3D (car, drone, props, procedural terrain)
 *      reacts to the light direction and to its own rotation automatically.
 *      The sign follows the front-face winding, so N always points out of the
 *      front face.
 *   2. Lambert diffuse: color' = color * (ambient + diffuse * max(0, N . L)).
 *      The factor is constant over the triangle (faceted low-poly look) while
 *      the vertex colors keep their regular interpolation.
 *   3. Distance fog (optional): every vertex is blended towards the fog
 *      (sky) color by its view distance, linearly between fog.start and
 *      fog.end, so geometry fades smoothly into the background at the horizon.
 *      The view distance is the clip-space w, i.e. the view-space depth for a
 *      mat4_perspective() projection.
 *
 * All lit colors are clamped to [0, 1]. No heap allocation, no global state:
 * the caller owns the LightingState (the C API keeps one in its context).
 */

#include "esr/esr_math.h"
#include "esr/esr_pipeline.hpp"
#include "esr/esr_mesh.hpp"

namespace esr {

class Profiler;

/**
 * Directional light. `direction` is in world space and points FROM the surface
 * TOWARDS the light (e.g. {0, 1, 0} = sun straight above). It must be
 * normalized; use make_directional_light() or vec3_normalize().
 */
struct DirectionalLight {
    Vec3 direction = {0.0f, 1.0f, 0.0f};
    Vec3 diffuse = {1.0f, 1.0f, 1.0f}; // RGB intensity of the direct light
    Vec3 ambient = {0.2f, 0.2f, 0.2f}; // RGB intensity applied to every face
};

/**
 * Linear distance fog. Fog factor f = clamp((d - start) / (end - start), 0, 1),
 * final color = mix(color, fog color, f). Set `color` to the clear (sky) color
 * and `end` near the projection far plane for a seamless horizon.
 */
struct FogParams {
    float start = 10.0f;
    float end = 100.0f;
    Vec3 color = {0.0f, 0.0f, 0.0f};
};

/** Scene-wide lighting state (disabled by default: rendering is unchanged). */
struct LightingState {
    bool lighting_enabled = false;
    bool fog_enabled = false;
    DirectionalLight light;
    FogParams fog;
};

/** Build a light with a normalized direction. */
inline DirectionalLight make_directional_light(Vec3 direction, Vec3 diffuse, Vec3 ambient) {
    DirectionalLight l;
    l.direction = vec3_normalize(direction);
    l.diffuse = diffuse;
    l.ambient = ambient;
    return l;
}

/**
 * Unit face normal (p1 - p0) x (p2 - p0). Points towards the viewer for a
 * counter-clockwise triangle in a right-handed space. Returns {0, 0, 0} for a
 * degenerate triangle.
 */
Vec3 face_normal(Vec3 p0, Vec3 p1, Vec3 p2);

/**
 * World-space unit normal of an object-space triangle: positions are moved by
 * `model` first (correct for rotation, translation and non-uniform scale),
 * then face_normal() is taken and flipped for WindingOrder::CW meshes so the
 * result always points out of the front face.
 */
Vec3 world_face_normal(const Mat4& model, Vec3 p0, Vec3 p1, Vec3 p2,
                       WindingOrder front_face = WindingOrder::CCW);

/** Lambert term: ambient + diffuse * max(0, N . L), per channel. */
Vec3 lambert_intensity(Vec3 normal, const DirectionalLight& light);

/** Fog factor in [0, 1] for a view distance (0 = clear, 1 = fully fogged). */
float fog_factor(float view_distance, const FogParams& fog);

/**
 * Apply global lighting and fog to one triangle (vertex colors only; positions
 * are copied unchanged). Does nothing to the colors when both are disabled.
 *
 * @param in    Object-space triangle.
 * @param model Object -> world matrix (used for the face normal).
 * @param mvp   Model-View-Projection matrix (used for the fog distance).
 * @param out   Lit triangle, ready for process_triangle().
 */
void light_triangle(const Vertex3D in[3],
                    const Mat4& model,
                    const Mat4& mvp,
                    const LightingState& lighting,
                    WindingOrder front_face,
                    Vertex3D out[3]);

/** Object -> world transform of a point by an affine matrix (w = 1). */
Vec3 model_transform_point(const Mat4& model, Vec3 p);

/**
 * light_triangle() for callers that already have the per-vertex data:
 * world-space positions (model_transform_point) and clip-space w (the fog
 * distance). Writes the lit vertex colors. Gives exactly the same colors as
 * light_triangle(); lets a renderer transform each shared vertex only once.
 */
void light_triangle_colors(const Vec3 world[3],
                           const float clip_w[3],
                           const Vec3 color[3],
                           const LightingState& lighting,
                           WindingOrder front_face,
                           Vec3 out_color[3]);

/**
 * Same as draw_mesh(), with the global light and fog applied to every triangle
 * of the built-in vertex path. If `state.vertex_shader` is set, the custom
 * shader owns shading and the call is forwarded to draw_mesh() unchanged.
 *
 * @param model Object -> world matrix of this mesh (normals are taken in world space).
 * @param mvp   proj * view * model.
 */
int draw_mesh_lit(const Mesh3D& mesh,
                  const Mat4& model,
                  const Mat4& mvp,
                  const LightingState& lighting,
                  const Viewport& vp,
                  Framebuffer& fb,
                  DepthBuffer* db,
                  const PipelineState& state,
                  Profiler* profiler = nullptr);

} // namespace esr

#endif // ESR_LIGHTING_HPP
