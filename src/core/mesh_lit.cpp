/**
 * mesh_lit.cpp - draw_mesh_lit(): indexed mesh rendering with the global light.
 *
 * Kept apart from lighting.cpp on purpose: this file depends on the Profiler
 * (C++ runtime: std::chrono), while the lighting math in lighting.cpp is used
 * by the C API and must link without the C++ standard library.
 */
#include "esr/esr_lighting.hpp"
#include "esr/esr_profiler.hpp"

namespace esr {

int draw_mesh_lit(const Mesh3D& mesh,
                  const Mat4& model,
                  const Mat4& mvp,
                  const LightingState& lighting,
                  const Viewport& vp,
                  Framebuffer& fb,
                  DepthBuffer* db,
                  const PipelineState& state,
                  Profiler* profiler) {
    if (state.vertex_shader || (!lighting.lighting_enabled && !lighting.fog_enabled)) {
        return draw_mesh(mesh, mvp, vp, fb, db, state, profiler);
    }

    // Normalize once per draw so callers may pass any non-zero direction.
    LightingState ls = lighting;
    ls.light.direction = vec3_normalize(lighting.light.direction);

    const void* uniforms = state.uniforms ? state.uniforms : &mvp;
    int total_pixels = 0;

    for (uint32_t i = 0; i + 2 < mesh.index_count; i += 3) {
        const Vertex3D tri[3] = {mesh.vertices[mesh.indices[i + 0]],
                                 mesh.vertices[mesh.indices[i + 1]],
                                 mesh.vertices[mesh.indices[i + 2]]};

        ScreenTriangle out_triangles[ESR_MAX_CLIPPED_TRIANGLES];

        if (profiler) profiler->begin_stage(ProfileStage::Geometry);
        Vertex3D lit[3];
        light_triangle(tri, model, mvp, ls, state.front_face, lit);
        const int tri_count = process_triangle(lit[0], lit[1], lit[2], mvp, vp, out_triangles,
                                               state.cull_mode, state.front_face, state.interp_mode);
        if (profiler) profiler->end_stage(ProfileStage::Geometry);

        if (profiler) profiler->begin_stage(ProfileStage::Raster);
        for (int t = 0; t < tri_count; ++t) {
            total_pixels += rasterize_triangle(out_triangles[t], fb, db,
                                               state.depth_func, state.polygon_mode,
                                               state.pixel_shader, uniforms, state.interp_mode);
        }
        if (profiler) profiler->end_stage(ProfileStage::Raster);
    }

    return total_pixels;
}

} // namespace esr
