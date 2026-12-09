/**
 * esr_api.cpp - C API (esr.h) on top of the C++ core.
 *
 * ABI rules for this file (keep the C API free of C++ runtime dependencies):
 *   - No exceptions, RTTI, operator new/delete, iostreams or std:: containers.
 *   - The global context must be constant-initialized (no dynamic init / guards).
 *   - Public enums are translated with explicit switches, never by casting, so
 *     the C and C++ enum values may evolve independently.
 *   - C shader structs are copied field by field into the C++ structs instead of
 *     relying on identical memory layout.
 */
#include "esr/esr.h"

#include <math.h>
#include <string.h>

#include "esr/esr_depth.hpp"
#include "esr/esr_lighting.hpp"
#include "esr/esr_math.h"
#include "esr/esr_pipeline.hpp"
#include "esr/esr_raster.hpp"
#include "esr/esr_shader.hpp"

static_assert(ESR_MAX_VARYING_COUNT == esr::ESR_MAX_VARYINGS,
              "esr.h ESR_MAX_VARYING_COUNT must match the core limit");

namespace {

/*
 * Post-transform vertex cache for the built-in vertex path. Indexed meshes
 * share most vertices between several triangles; the cache keeps the clip
 * position (and world position for lighting) of recently used indices so each
 * shared vertex is transformed about once per draw instead of once per
 * triangle corner. Direct mapped, tagged with a per-draw generation, part of
 * the context (no heap): ESR_VCACHE_SIZE * ~56 bytes.
 */
#ifndef ESR_VCACHE_SIZE
#define ESR_VCACHE_SIZE 64 // power of two
#endif
struct CachedVertex {
    uint32_t       gen = 0; // draw generation that filled the entry (0 = empty)
    uint32_t       index = 0;
    esr::Vec4      clip;    // mvp * position
    esr::Vec3      world;   // model * position (valid when lighting is on)
    esr::Vec3      color;
};

struct Context {
    bool initialized = false;
    esr_result_t error = ESR_OK;

    esr::Framebuffer fb;
    esr::DepthBuffer db;
    esr::Viewport viewport;
    esr::PipelineState state;
    bool depth_test = false;

    esr_vertex_shader_fn vertex_shader = nullptr; // user (C) vertex shader
    esr_pixel_shader_fn pixel_shader = nullptr;
    const void* uniforms = nullptr;
    esr::Mat4 mvp = {{1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1}};
    esr::Mat4 model = {{1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1}};
    esr::LightingState lighting; // global sun + fog, off by default

    const uint8_t* vertices = nullptr;
    uint32_t vertex_count = 0;
    uint32_t stride = 0;

    CachedVertex vcache[ESR_VCACHE_SIZE] = {};
    uint32_t vcache_gen = 0;
};

/*
 * ESR_MAX_CONTEXTS independent contexts (constant-initialized: no static-init
 * guard, no heap). Each thread / core selects one with esr_make_current();
 * a thread that never calls it uses context 0, so single-threaded programs
 * see exactly one global context, as before.
 */
Context g_contexts[ESR_MAX_CONTEXTS];
thread_local Context* t_ctx = &g_contexts[0];

inline Context& ctx() { return *t_ctx; }


void set_error(esr_result_t err) {
    if (ctx().error == ESR_OK) { // keep the oldest unread error (glGetError semantics)
        ctx().error = err;
    }
}

bool require_context() {
    if (!ctx().initialized) {
        // Recorded even without a context so misuse is still observable.
        set_error(ESR_ERROR_NOT_INITIALIZED);
        return false;
    }
    return true;
}

/* ---- enum translation ------------------------------------------------ */

bool to_cull(esr_cull_mode_t m, esr::CullMode& out) {
    switch (m) {
        case ESR_CULL_NONE:  out = esr::CullMode::None;  return true;
        case ESR_CULL_BACK:  out = esr::CullMode::Back;  return true;
        case ESR_CULL_FRONT: out = esr::CullMode::Front; return true;
        case ESR_CULL_CW:    out = esr::CullMode::CW;    return true;
        case ESR_CULL_CCW:   out = esr::CullMode::CCW;   return true;
    }
    return false;
}

bool to_front_face(esr_front_face_t f, esr::WindingOrder& out) {
    switch (f) {
        case ESR_FRONT_FACE_CCW: out = esr::WindingOrder::CCW; return true;
        case ESR_FRONT_FACE_CW:  out = esr::WindingOrder::CW;  return true;
    }
    return false;
}

bool to_polygon(esr_polygon_mode_t m, esr::PolygonMode& out) {
    switch (m) {
        case ESR_POLYGON_FILL:      out = esr::PolygonMode::Fill;      return true;
        case ESR_POLYGON_WIREFRAME: out = esr::PolygonMode::Wireframe; return true;
    }
    return false;
}

bool to_interp(esr_interp_mode_t m, esr::InterpMode& out) {
    switch (m) {
        case ESR_INTERP_FLAT:         out = esr::InterpMode::Flat;        return true;
        case ESR_INTERP_SCREEN_SPACE: out = esr::InterpMode::ScreenSpace; return true;
        case ESR_INTERP_PERSPECTIVE:  out = esr::InterpMode::Perspective; return true;
    }
    return false;
}

bool to_depth_func(esr_depth_func_t f, esr::DepthFunc& out) {
    switch (f) {
        case ESR_DEPTH_NEVER:    out = esr::DepthFunc::Never;    return true;
        case ESR_DEPTH_LESS:     out = esr::DepthFunc::Less;     return true;
        case ESR_DEPTH_LEQUAL:   out = esr::DepthFunc::LEqual;   return true;
        case ESR_DEPTH_GREATER:  out = esr::DepthFunc::Greater;  return true;
        case ESR_DEPTH_GEQUAL:   out = esr::DepthFunc::GEqual;   return true;
        case ESR_DEPTH_EQUAL:    out = esr::DepthFunc::Equal;    return true;
        case ESR_DEPTH_NOTEQUAL: out = esr::DepthFunc::NotEqual; return true;
        case ESR_DEPTH_ALWAYS:   out = esr::DepthFunc::Always;   return true;
    }
    return false;
}

/* ---- type conversion ------------------------------------------------- */

inline esr::Mat4 to_core(const esr_mat4_t& m) {
    esr::Mat4 r;
    memcpy(r.m, m.m, sizeof(r.m));
    return r;
}

inline esr_mat4_t to_c(const esr::Mat4& m) {
    esr_mat4_t r;
    memcpy(r.m, m.m, sizeof(r.m));
    return r;
}

inline esr::Vec3 to_core(esr_vec3_t v) { return esr::Vec3{v.x, v.y, v.z}; }

inline bool is_finite(float v) { return v - v == 0.0f; } // false for NaN and +-inf

/**
 * Adapter between the C vertex shader signature (esr_vertex_out_t) and the
 * core one (esr::VertexOut). Runs once per vertex, so the copy is negligible.
 */
void vertex_shader_trampoline(const void* in, esr::VertexOut* out, const void* uniforms) {
    esr_vertex_out_t c;
    memset(&c, 0, sizeof(c));
    ctx().vertex_shader(in, &c, uniforms);

    out->clip_pos = esr::Vec4{c.clip_pos.x, c.clip_pos.y, c.clip_pos.z, c.clip_pos.w};
    const uint8_t n = c.varying_count > ESR_MAX_VARYING_COUNT ? ESR_MAX_VARYING_COUNT : c.varying_count;
    for (uint8_t i = 0; i < n; ++i) {
        out->varyings.data[i] = c.varyings[i];
    }
    out->varyings.count = n;
}

inline esr::Vertex3D load_builtin_vertex(uint32_t index) {
    esr_vertex_t v; // memcpy: the user buffer + stride may be unaligned
    memcpy(&v, ctx().vertices + static_cast<size_t>(index) * ctx().stride, sizeof(v));
    return esr::Vertex3D{to_core(v.position), to_core(v.color)};
}

/** Calls fn(y0, y1) for every run of consecutive rows [y0, y1) this context owns. */
template <typename Fn>
void for_each_owned_rows(const esr::Framebuffer& fb, Fn fn) {
    if (!esr::fb_banded(fb)) {
        fn(0, fb.height);
        return;
    }
    int y = fb.row_lo;
    const int y_end = fb.row_hi < fb.height ? fb.row_hi : fb.height;
    while (y < y_end) {
        if (!esr::fb_row_owned(fb, y)) {
            ++y;
            continue;
        }
        int end = y + 1;
        while (end < y_end && esr::fb_row_owned(fb, end)) ++end;
        fn(y, end);
        y = end;
    }
}

void clear_color_rows(const esr::Framebuffer& fb, int y0, int y1, uint8_t r, uint8_t g, uint8_t b) {
    const size_t first = static_cast<size_t>(y0) * fb.width;
    const size_t pixels = static_cast<size_t>(y1 - y0) * fb.width;
    if (fb.format == esr::PixelFormat::RGB565) {
        const uint16_t c = static_cast<uint16_t>(((r & 0xF8) << 8) | ((g & 0xFC) << 3) | (b >> 3));
        uint16_t* q = reinterpret_cast<uint16_t*>(fb.color) + first;
        if ((c & 0xFF) == (c >> 8)) {
            memset(q, c & 0xFF, pixels * 2);
            return;
        }
        for (size_t i = 0; i < pixels; ++i) q[i] = c;
        return;
    }
    uint8_t* p = fb.color + first * 3;
    if (r == g && g == b) {
        memset(p, r, pixels * 3);
        return;
    }
    for (size_t i = 0; i < pixels; ++i, p += 3) {
        p[0] = r;
        p[1] = g;
        p[2] = b;
    }
}

} // namespace

extern "C" {

/* ------------------------------------------------------------------ */
/* Context lifecycle                                                    */
/* ------------------------------------------------------------------ */

esr_result_t esr_init(const esr_config_t* config) {
    return esr_init_ex(config, ESR_FORMAT_RGB888);
}

esr_result_t esr_init_ex(const esr_config_t* config, esr_pixel_format_t format) {
    if (!config || !config->color_buffer || config->width <= 0 || config->height <= 0) {
        set_error(ESR_ERROR_INVALID_ARGUMENT);
        return ESR_ERROR_INVALID_ARGUMENT;
    }
    const bool is565 = (format == ESR_FORMAT_RGB565);
    if ((format != ESR_FORMAT_RGB888 && !is565) ||
        (is565 && (reinterpret_cast<uintptr_t>(config->color_buffer) & 1u))) {
        set_error(ESR_ERROR_INVALID_ARGUMENT); // unknown format / misaligned RGB565 buffer
        return ESR_ERROR_INVALID_ARGUMENT;
    }

    ctx() = Context{};
    ctx().initialized = true;
    ctx().fb = esr::Framebuffer{config->color_buffer, config->width, config->height,
                                is565 ? esr::PixelFormat::RGB565 : esr::PixelFormat::RGB888};
    if (config->depth_buffer) {
        ctx().db = esr::DepthBuffer{config->depth_buffer, config->width, config->height};
        ctx().depth_test = true;
    }
    ctx().viewport.width = static_cast<float>(config->width);
    ctx().viewport.height = static_cast<float>(config->height);
    return ESR_OK;
}

void esr_shutdown(void) {
    ctx() = Context{};
}

esr_result_t esr_get_error(void) {
    const esr_result_t err = ctx().error;
    ctx().error = ESR_OK;
    return err;
}

const char* esr_result_string(esr_result_t result) {
    switch (result) {
        case ESR_OK:                     return "ESR_OK";
        case ESR_ERROR_INVALID_ARGUMENT: return "ESR_ERROR_INVALID_ARGUMENT";
        case ESR_ERROR_INVALID_ENUM:     return "ESR_ERROR_INVALID_ENUM";
        case ESR_ERROR_NOT_INITIALIZED:  return "ESR_ERROR_NOT_INITIALIZED";
        case ESR_ERROR_INVALID_STATE:    return "ESR_ERROR_INVALID_STATE";
    }
    return "ESR_ERROR_UNKNOWN";
}

void esr_clear_color(uint8_t r, uint8_t g, uint8_t b) {
    if (!require_context()) return;
    const esr::Framebuffer& fb = ctx().fb;
    for_each_owned_rows(fb, [&](int y0, int y1) { clear_color_rows(fb, y0, y1, r, g, b); });
}

void esr_clear_depth(float depth) {
    if (!require_context()) return;
    if (!(depth >= 0.0f)) depth = 0.0f; // also maps NaN to the near plane
    const uint16_t v = esr::to_depth16(depth);
    esr::DepthBuffer& db = ctx().db;
    if (!esr::fb_banded(ctx().fb)) {
        esr::clear_depth(db, v);
        return;
    }
    if (!db.data) return;
    for_each_owned_rows(ctx().fb, [&](int y0, int y1) {
        uint16_t* d = db.data + static_cast<size_t>(y0) * db.width;
        const size_t n = static_cast<size_t>(y1 - y0) * db.width;
        if ((v & 0xFF) == (v >> 8)) memset(d, v & 0xFF, n * sizeof(uint16_t));
        else
            for (size_t i = 0; i < n; ++i) d[i] = v;
    });
}

esr_result_t esr_make_current(int slot) {
    if (slot < 0 || slot >= ESR_MAX_CONTEXTS) {
        set_error(ESR_ERROR_INVALID_ARGUMENT);
        return ESR_ERROR_INVALID_ARGUMENT;
    }
    t_ctx = &g_contexts[slot];
    return ESR_OK;
}

void esr_set_discard_key(int enable, uint16_t key) {
    if (!require_context()) return;
    ctx().fb.discard = enable != 0;
    ctx().fb.discard_key = key;
}

void esr_set_row_range(int y0, int y1) {
    if (!require_context()) return;
    esr::Framebuffer& fb = ctx().fb;
    if (y0 < 0) y0 = 0;
    if (y1 > fb.height) y1 = fb.height;
    if (y1 < y0) {
        set_error(ESR_ERROR_INVALID_ARGUMENT);
        return;
    }
    fb.row_lo = y0;
    fb.row_hi = y1;
    esr::fb_update_banded(fb);
}

void esr_set_row_bands(int band_rows, int band_count, int band_index) {
    if (!require_context()) return;
    esr::Framebuffer& fb = ctx().fb;
    if (band_rows <= 0 || band_count <= 1) {
        fb.band_rows = 0;
        fb.band_count = 1;
        fb.band_index = 0;
        esr::fb_update_banded(fb);
        return;
    }
    if (band_index < 0 || band_index >= band_count) {
        set_error(ESR_ERROR_INVALID_ARGUMENT);
        return;
    }
    fb.band_rows = band_rows;
    fb.band_count = band_count;
    fb.band_index = band_index;
    esr::fb_update_banded(fb);
}

/* ------------------------------------------------------------------ */
/* Pipeline state                                                       */
/* ------------------------------------------------------------------ */

void esr_set_viewport(int x, int y, int width, int height) {
    if (!require_context()) return;
    if (width <= 0 || height <= 0) {
        set_error(ESR_ERROR_INVALID_ARGUMENT);
        return;
    }
    ctx().viewport.x = static_cast<float>(x);
    ctx().viewport.y = static_cast<float>(y);
    ctx().viewport.width = static_cast<float>(width);
    ctx().viewport.height = static_cast<float>(height);
}

void esr_set_cull_mode(esr_cull_mode_t mode) {
    if (!require_context()) return;
    if (!to_cull(mode, ctx().state.cull_mode)) set_error(ESR_ERROR_INVALID_ENUM);
}

void esr_set_front_face(esr_front_face_t face) {
    if (!require_context()) return;
    if (!to_front_face(face, ctx().state.front_face)) set_error(ESR_ERROR_INVALID_ENUM);
}

void esr_set_polygon_mode(esr_polygon_mode_t mode) {
    if (!require_context()) return;
    if (!to_polygon(mode, ctx().state.polygon_mode)) set_error(ESR_ERROR_INVALID_ENUM);
}

void esr_set_interp_mode(esr_interp_mode_t mode) {
    if (!require_context()) return;
    if (!to_interp(mode, ctx().state.interp_mode)) set_error(ESR_ERROR_INVALID_ENUM);
}

void esr_set_depth_test(int enable) {
    if (!require_context()) return;
    ctx().depth_test = (enable != 0);
}

void esr_set_depth_func(esr_depth_func_t func) {
    if (!require_context()) return;
    if (!to_depth_func(func, ctx().state.depth_func)) set_error(ESR_ERROR_INVALID_ENUM);
}

void esr_bind_shaders(esr_vertex_shader_fn vs, esr_pixel_shader_fn ps, const void* uniforms) {
    if (!require_context()) return;
    ctx().vertex_shader = vs;
    ctx().pixel_shader = ps;
    ctx().uniforms = uniforms;
}

void esr_set_mvp(const esr_mat4_t* mvp) {
    if (!require_context()) return;
    if (!mvp) {
        set_error(ESR_ERROR_INVALID_ARGUMENT);
        return;
    }
    ctx().mvp = to_core(*mvp);
}

/* ------------------------------------------------------------------ */
/* Global lighting & fog                                                */
/* ------------------------------------------------------------------ */

void esr_set_light(const esr_light_t* light) {
    if (!require_context()) return;
    if (!light) {
        ctx().lighting.lighting_enabled = false;
        return;
    }
    const esr::Vec3 dir = to_core(light->direction);
    const float len2 = esr::vec3_dot(dir, dir);
    if (!is_finite(len2) || !(len2 > 1e-12f)) {
        set_error(ESR_ERROR_INVALID_ARGUMENT);
        return;
    }
    ctx().lighting.light = esr::make_directional_light(dir, to_core(light->diffuse),
                                                       to_core(light->ambient));
    ctx().lighting.lighting_enabled = true;
}

void esr_set_model(const esr_mat4_t* model) {
    if (!require_context()) return;
    if (!model) {
        set_error(ESR_ERROR_INVALID_ARGUMENT);
        return;
    }
    ctx().model = to_core(*model);
}

void esr_set_fog(const esr_fog_t* fog) {
    if (!require_context()) return;
    if (!fog) {
        ctx().lighting.fog_enabled = false;
        return;
    }
    if (!is_finite(fog->start) || !is_finite(fog->end) || !(fog->start >= 0.0f) ||
        !(fog->end > fog->start)) {
        set_error(ESR_ERROR_INVALID_ARGUMENT);
        return;
    }
    ctx().lighting.fog.start = fog->start;
    ctx().lighting.fog.end = fog->end;
    ctx().lighting.fog.color = to_core(fog->color);
    ctx().lighting.fog_enabled = true;
}

/* ------------------------------------------------------------------ */
/* Draw calls                                                           */
/* ------------------------------------------------------------------ */

void esr_bind_vertex_buffer(const void* vertices, uint32_t vertex_count, uint32_t stride) {
    if (!require_context()) return;
    if ((!vertices && vertex_count > 0) || (vertices && stride == 0)) {
        set_error(ESR_ERROR_INVALID_ARGUMENT);
        return;
    }
    ctx().vertices = static_cast<const uint8_t*>(vertices);
    ctx().vertex_count = vertices ? vertex_count : 0;
    ctx().stride = stride;
}

/**
 * Built-in vertex path: vertex cache -> early cull (before lighting) ->
 * lighting / fog on visible triangles only -> clip / viewport -> raster.
 * Produces exactly the same pixels as transforming every triangle corner
 * with esr::default_vertex_shader and lighting it first.
 */
static uint32_t draw_builtin(const uint16_t* indices, uint32_t usable, esr::DepthBuffer* db) {
    Context& c = ctx();
    const esr::PipelineState& st = c.state;
    const esr::LightingState& lighting = c.lighting;
    const bool lit = lighting.lighting_enabled || lighting.fog_enabled;
    const bool banded = esr::fb_banded(c.fb);

    CachedVertex* vcache = c.vcache;
    if (++c.vcache_gen == 0) { // wrapped: invalidate everything
        for (CachedVertex& e : c.vcache) e.gen = 0;
        c.vcache_gen = 1;
    }
    const uint32_t gen = c.vcache_gen;

    uint32_t pixels = 0;
    for (uint32_t i = 0; i < usable; i += 3) {
        const CachedVertex* cv[3];
        for (int k = 0; k < 3; ++k) {
            const uint32_t idx = indices[i + k];
            CachedVertex& e = vcache[idx & (ESR_VCACHE_SIZE - 1)];
            if (e.gen != gen || e.index != idx) {
                const esr::Vertex3D v = load_builtin_vertex(idx);
                e.gen = gen;
                e.index = idx;
                e.clip = esr::transform_mvp(v, c.mvp).position;
                e.color = v.color;
                if (lighting.lighting_enabled) e.world = esr::model_transform_point(c.model, v.position);
            }
            cv[k] = &e;
        }

        esr::ClipTriangle tri;
        for (int k = 0; k < 3; ++k) {
            tri.v[k].position = cv[k]->clip;
            tri.v[k].color = cv[k]->color;
        }
        // Back faces / degenerate triangles: skip before paying for lighting.
        float yr[2];
        if (esr::clip_triangle_early_reject(tri, c.viewport, st.cull_mode, st.front_face,
                                            banded ? yr : nullptr))
            continue;
        // Multi-core: a triangle entirely in other cores' rows is skipped before
        // lighting and setup. The bound is padded by 2 rows (vertices are
        // snapped to 1/16 px later), so a row it covers is never missed.
        if (banded && yr[0] > -1.0e6f && yr[1] < 1.0e6f &&
            !esr::fb_any_row_owned(c.fb, static_cast<int>(floorf(yr[0])) - 2,
                                   static_cast<int>(ceilf(yr[1])) + 2))
            continue;

        if (lit) {
            const esr::Vec3 world[3] = {cv[0]->world, cv[1]->world, cv[2]->world};
            const float w[3] = {cv[0]->clip.w, cv[1]->clip.w, cv[2]->clip.w};
            const esr::Vec3 col[3] = {cv[0]->color, cv[1]->color, cv[2]->color};
            esr::Vec3 out[3];
            esr::light_triangle_colors(world, w, col, lighting, st.front_face, out);
            for (int k = 0; k < 3; ++k) tri.v[k].color = out[k];
        }
        for (int k = 0; k < 3; ++k) { // the built-in vertex shader's varyings = color
            tri.v[k].varyings[0] = tri.v[k].color.x;
            tri.v[k].varyings[1] = tri.v[k].color.y;
            tri.v[k].varyings[2] = tri.v[k].color.z;
            tri.v[k].varying_count = 3;
        }

        esr::ScreenTriangle tris[esr::ESR_MAX_CLIPPED_TRIANGLES];
        const int n = esr::process_clip_triangle(tri, c.viewport, tris, st.cull_mode,
                                                 st.front_face, st.interp_mode);
        for (int t = 0; t < n; ++t) {
            pixels += static_cast<uint32_t>(
                esr::rasterize_triangle(tris[t], c.fb, db, st.depth_func, st.polygon_mode,
                                        c.pixel_shader, c.uniforms, st.interp_mode));
        }
    }
    return pixels;
}

uint32_t esr_draw_indexed(const uint16_t* indices, uint32_t index_count) {
    if (!require_context()) return 0;

    const uint32_t usable = index_count - index_count % 3; // drop incomplete triangle
    if (usable == 0) return 0;
    if (!indices) {
        set_error(ESR_ERROR_INVALID_ARGUMENT);
        return 0;
    }
    if (!ctx().vertices) {
        set_error(ESR_ERROR_INVALID_STATE);
        return 0;
    }
    const bool builtin_vs = (ctx().vertex_shader == nullptr);
    if (builtin_vs && ctx().stride < sizeof(esr_vertex_t)) {
        set_error(ESR_ERROR_INVALID_STATE);
        return 0;
    }
    // Validate everything up front: a bad draw renders nothing.
    for (uint32_t i = 0; i < usable; ++i) {
        if (indices[i] >= ctx().vertex_count) {
            set_error(ESR_ERROR_INVALID_ARGUMENT);
            return 0;
        }
    }

    const esr::PipelineState& st = ctx().state;
    esr::DepthBuffer* db = (ctx().depth_test && ctx().db.data) ? &ctx().db : nullptr;
    if (builtin_vs) return draw_builtin(indices, usable, db);
    const esr::PixelShader ps = ctx().pixel_shader;
    const void* uniforms = ctx().uniforms;
    const bool lit = ctx().lighting.lighting_enabled || ctx().lighting.fog_enabled;

    uint32_t pixels = 0;
    for (uint32_t i = 0; i < usable; i += 3) {
        esr::ScreenTriangle tris[esr::ESR_MAX_CLIPPED_TRIANGLES];
        int n;
        if (builtin_vs) {
            esr::Vertex3D v[3] = {load_builtin_vertex(indices[i + 0]),
                                  load_builtin_vertex(indices[i + 1]),
                                  load_builtin_vertex(indices[i + 2])};
            if (lit) {
                esr::Vertex3D in[3] = {v[0], v[1], v[2]};
                esr::light_triangle(in, ctx().model, ctx().mvp, ctx().lighting, st.front_face, v);
            }
            n = esr::process_triangle(v[0], v[1], v[2], ctx().mvp, ctx().viewport, tris,
                                      st.cull_mode, st.front_face, st.interp_mode);
        } else {
            const uint8_t* base = ctx().vertices;
            const size_t stride = ctx().stride;
            n = esr::process_triangle(base + indices[i + 0] * stride,
                                      base + indices[i + 1] * stride,
                                      base + indices[i + 2] * stride,
                                      vertex_shader_trampoline, uniforms, ctx().viewport, tris,
                                      st.cull_mode, st.front_face, st.interp_mode);
        }
        for (int t = 0; t < n; ++t) {
            pixels += static_cast<uint32_t>(
                esr::rasterize_triangle(tris[t], ctx().fb, db, st.depth_func, st.polygon_mode,
                                        ps, uniforms, st.interp_mode));
        }
    }
    return pixels;
}

/* ------------------------------------------------------------------ */
/* Matrix helpers                                                       */
/* ------------------------------------------------------------------ */

esr_mat4_t esr_mat4_identity(void) { return to_c(esr::mat4_identity()); }

esr_mat4_t esr_mat4_mul(const esr_mat4_t* a, const esr_mat4_t* b) {
    if (!a || !b) {
        set_error(ESR_ERROR_INVALID_ARGUMENT);
        return esr_mat4_identity();
    }
    return to_c(esr::mat4_mul_mat4(to_core(*a), to_core(*b)));
}

esr_mat4_t esr_mat4_translate(float x, float y, float z) {
    return to_c(esr::mat4_translate(esr::Vec3{x, y, z}));
}

esr_mat4_t esr_mat4_scale(float x, float y, float z) {
    return to_c(esr::mat4_scale(esr::Vec3{x, y, z}));
}

esr_mat4_t esr_mat4_rotate_x(float radians) { return to_c(esr::mat4_rotate_x(radians)); }
esr_mat4_t esr_mat4_rotate_y(float radians) { return to_c(esr::mat4_rotate_y(radians)); }
esr_mat4_t esr_mat4_rotate_z(float radians) { return to_c(esr::mat4_rotate_z(radians)); }

esr_mat4_t esr_mat4_perspective(float fov_y, float aspect, float near_z, float far_z) {
    return to_c(esr::mat4_perspective(fov_y, aspect, near_z, far_z));
}

esr_mat4_t esr_mat4_look_at(esr_vec3_t eye, esr_vec3_t target, esr_vec3_t up) {
    return to_c(esr::mat4_look_at(to_core(eye), to_core(target), to_core(up)));
}

esr_vec4_t esr_mat4_mul_vec4(const esr_mat4_t* m, esr_vec4_t v) {
    if (!m) {
        set_error(ESR_ERROR_INVALID_ARGUMENT);
        return v;
    }
    const esr::Vec4 r = esr::mat4_mul_vec4(to_core(*m), esr::Vec4{v.x, v.y, v.z, v.w});
    esr_vec4_t out = {r.x, r.y, r.z, r.w};
    return out;
}

} // extern "C"
