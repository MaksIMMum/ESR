/**
 * esr.h - Embedded Software Rasterizer: public C API (REQ-8).
 *
 * This is the ONLY header an application needs. It is plain C99 (also valid
 * C11 and C++), exposes no C++ types, namespaces, templates, exceptions or
 * default arguments, and every function has C linkage. A pure C program can
 * include it and link against the ESR static library with a C linker; the
 * library itself does not depend on the C++ standard library runtime.
 *
 * Programming model (OpenGL / TinyGL style):
 *   - One implicit, global rendering context, created by esr_init() on top of
 *     caller-owned buffers (zero heap allocation inside ESR).
 *   - State setters (esr_set_*, esr_bind_*) change the context; draw calls use
 *     whatever state is current at the time of the call.
 *   - Errors are sticky: a failing call records an error code which
 *     esr_get_error() returns (and resets) - like glGetError().
 *   - The context is NOT thread-safe: drive it from one task / thread.
 *
 * The C++ headers (esr_*.hpp) are internal. A C++ translation unit may include
 * both, but should not combine esr.h with `using namespace esr;` - a few names
 * (e.g. esr_vertex_out_t) exist in both and would become ambiguous.
 *
 * Minimal frame:
 *
 *   static uint8_t  color[H][W][3];
 *   static uint16_t depth[H][W];
 *
 *   esr_config_t cfg = { &color[0][0][0], &depth[0][0], W, H };
 *   esr_init(&cfg);
 *   esr_set_cull_mode(ESR_CULL_BACK);
 *
 *   esr_clear_color(16, 16, 16);
 *   esr_clear_depth(1.0f);
 *   esr_set_mvp(&mvp);                                   // built-in vertex path
 *   esr_bind_vertex_buffer(verts, n_verts, sizeof(esr_vertex_t));
 *   esr_draw_indexed(indices, n_indices);
 *
 * Global lighting (optional, built-in vertex path):
 *
 *   esr_light_t sun = { {-0.4f, 0.8f, 0.5f}, {0.85f, 0.85f, 0.8f}, {0.25f, 0.25f, 0.3f} };
 *   esr_set_light(&sun);                                 // once per scene
 *   esr_set_model(&model);                               // per object, with esr_set_mvp()
 */
#ifndef ESR_H
#define ESR_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ------------------------------------------------------------------ */
/* Version                                                              */
/* ------------------------------------------------------------------ */

#define ESR_VERSION_MAJOR 1
#define ESR_VERSION_MINOR 1
#define ESR_VERSION_PATCH 0

/* ------------------------------------------------------------------ */
/* Limits                                                               */
/* ------------------------------------------------------------------ */

/** Maximum number of float varyings a vertex shader can pass to a pixel shader. */
#define ESR_MAX_VARYING_COUNT 8

/* ------------------------------------------------------------------ */
/* Basic types                                                          */
/* ------------------------------------------------------------------ */

typedef struct esr_vec3_t { float x, y, z; } esr_vec3_t;
typedef struct esr_vec4_t { float x, y, z, w; } esr_vec4_t;

/** 4x4 matrix, column-major (OpenGL layout): element (row, col) = m[col * 4 + row]. */
typedef struct esr_mat4_t { float m[16]; } esr_mat4_t;

/**
 * Vertex format consumed by the built-in vertex path (no vertex shader bound).
 * Position in object space, color as RGB floats in [0, 1].
 */
typedef struct esr_vertex_t {
    esr_vec3_t position;
    esr_vec3_t color;
} esr_vertex_t;

/* ------------------------------------------------------------------ */
/* Error codes                                                          */
/* ------------------------------------------------------------------ */

typedef enum esr_result_t {
    ESR_OK                    = 0,
    ESR_ERROR_INVALID_ARGUMENT = 1, /* NULL pointer, bad size, out-of-range index, ...  */
    ESR_ERROR_INVALID_ENUM    = 2,  /* Unknown enum value passed to a setter             */
    ESR_ERROR_NOT_INITIALIZED = 3,  /* Called before esr_init() or after esr_shutdown()  */
    ESR_ERROR_INVALID_STATE   = 4   /* e.g. draw with no vertex buffer bound             */
} esr_result_t;

/* ------------------------------------------------------------------ */
/* Pipeline state enums                                                 */
/* ------------------------------------------------------------------ */

/** Triangle face culling. */
typedef enum esr_cull_mode_t {
    ESR_CULL_NONE  = 0, /* Draw every triangle (default)                    */
    ESR_CULL_BACK  = 1, /* Cull back faces (see esr_set_front_face)         */
    ESR_CULL_FRONT = 2, /* Cull front faces                                 */
    ESR_CULL_CW    = 3, /* Cull triangles that are clockwise on screen      */
    ESR_CULL_CCW   = 4  /* Cull triangles that are counter-clockwise        */
} esr_cull_mode_t;

/** Winding order that defines a front face. */
typedef enum esr_front_face_t {
    ESR_FRONT_FACE_CCW = 0, /* Counter-clockwise is front (OpenGL default) */
    ESR_FRONT_FACE_CW  = 1
} esr_front_face_t;

/** Polygon rasterization mode. */
typedef enum esr_polygon_mode_t {
    ESR_POLYGON_FILL      = 0, /* Solid triangles (default)  */
    ESR_POLYGON_WIREFRAME = 1  /* Edges only (Bresenham)     */
} esr_polygon_mode_t;

/** Depth comparison: fragment passes if (fragment_z OP buffer_z). */
typedef enum esr_depth_func_t {
    ESR_DEPTH_NEVER    = 0,
    ESR_DEPTH_LESS     = 1, /* default */
    ESR_DEPTH_LEQUAL   = 2,
    ESR_DEPTH_GREATER  = 3,
    ESR_DEPTH_GEQUAL   = 4,
    ESR_DEPTH_EQUAL    = 5,
    ESR_DEPTH_NOTEQUAL = 6,
    ESR_DEPTH_ALWAYS   = 7
} esr_depth_func_t;

/** Vertex attribute (color / varyings) interpolation across a triangle. */
typedef enum esr_interp_mode_t {
    ESR_INTERP_FLAT         = 0, /* Provoking vertex (first vertex) for whole triangle */
    ESR_INTERP_SCREEN_SPACE = 1, /* Affine, fastest smooth mode (default)              */
    ESR_INTERP_PERSPECTIVE  = 2  /* Perspective-correct                                */
} esr_interp_mode_t;

/* ------------------------------------------------------------------ */
/* Programmable shaders                                                 */
/* ------------------------------------------------------------------ */

/** Output written by a vertex shader. */
typedef struct esr_vertex_out_t {
    esr_vec4_t clip_pos;                /* Homogeneous clip-space position       */
    float      varyings[ESR_MAX_VARYING_COUNT]; /* Attributes interpolated per pixel  */
    uint8_t    varying_count;           /* Number of used entries in varyings[]  */
} esr_vertex_out_t;

/**
 * Vertex shader. Called once per vertex of every triangle.
 *   vertex   - pointer to the vertex inside the bound vertex buffer (user layout)
 *   out      - zero-initialized output; fill clip_pos, varyings and varying_count
 *   uniforms - pointer passed to esr_bind_shaders()
 */
typedef void (*esr_vertex_shader_fn)(const void* vertex,
                                     esr_vertex_out_t* out,
                                     const void* uniforms);

/**
 * Pixel shader. Called once per visible pixel (after the early depth test).
 *   varyings - interpolated varyings (varying_count entries)
 *   uniforms - pointer passed to esr_bind_shaders()
 * Returns the pixel color as RGB565 (see esr_rgb565()).
 */
typedef uint16_t (*esr_pixel_shader_fn)(const float* varyings,
                                        const void* uniforms);

/* ------------------------------------------------------------------ */
/* Context lifecycle                                                    */
/* ------------------------------------------------------------------ */

/**
 * Render target description. All buffers are owned by the caller and must
 * outlive the context (place them in SRAM / PSRAM / static storage as needed).
 */
/** Pixel layout of the color buffer. */
typedef enum esr_pixel_format_t {
    ESR_FORMAT_RGB888 = 0, /* 3 bytes per pixel R, G, B (default)                       */
    ESR_FORMAT_RGB565 = 1  /* uint16_t per pixel, native endian, R in bits 15..11:
                              the display format - a third smaller and no conversion
                              before sending it to an RGB565 panel                     */
} esr_pixel_format_t;

typedef struct esr_config_t {
    uint8_t*  color_buffer; /* row-major; width * height * 3 bytes for RGB888 (esr_init),
                               see esr_init_ex() for RGB565 (required)                  */
    uint16_t* depth_buffer; /* 16-bit depth, width * height entries (NULL = no depth) */
    int       width;        /* > 0 */
    int       height;       /* > 0 */
} esr_config_t;

/**
 * Create (or re-create) the global context on top of the given buffers and
 * reset every piece of pipeline state to its default:
 *   viewport = full target, cull = NONE, front face = CCW, polygon = FILL,
 *   depth test = enabled if a depth buffer was given, depth func = LESS,
 *   interp = SCREEN_SPACE, no shaders, MVP = identity, no vertex buffer,
 *   lighting = off, fog = off, model = identity.
 * Buffers are not cleared. Returns ESR_OK or ESR_ERROR_INVALID_ARGUMENT.
 */
esr_result_t esr_init(const esr_config_t* config);

/**
 * Same as esr_init() with an explicit color buffer format. With
 * ESR_FORMAT_RGB565 the color buffer holds width * height uint16_t pixels
 * (2-byte aligned): a third less memory than RGB888, and an RGB565 display can
 * be fed without a conversion pass. Pixels are identical to an RGB888 render
 * truncated to RGB565. esr_init(c) == esr_init_ex(c, ESR_FORMAT_RGB888).
 */
esr_result_t esr_init_ex(const esr_config_t* config, esr_pixel_format_t format);

/* ------------------------------------------------------------------ */
/* Multi-core rendering                                                 */
/* ------------------------------------------------------------------ */

/** Number of independent contexts (e.g. one per CPU core). */
#define ESR_MAX_CONTEXTS 2

/**
 * Select the context the calling thread uses for every other esr_* call
 * (0 .. ESR_MAX_CONTEXTS - 1). A thread that never calls this uses context 0,
 * so single-threaded code needs nothing. Each context has its own state,
 * error and vertex cache; initialise each one with esr_init()/esr_init_ex().
 */
esr_result_t esr_make_current(int slot);

/**
 * Restrict the current context to some rows of the target, so several cores
 * can render one frame together: the context writes (and clears) only rows y
 * with (y / band_rows) % band_count == band_index. band_count <= 1 or
 * band_rows <= 0 = all rows (the default after esr_init).
 *
 * Typical use: contexts 0 and 1 on the same color / depth buffers, bands
 * (8, 2, 0) and (8, 2, 1), and both cores issue the same draws. Rows are
 * rasterized independently, so the result is pixel-identical to rendering
 * everything on one core, and the cores never write the same pixel.
 */
void esr_set_row_bands(int band_rows, int band_count, int band_index);

/**
 * Restrict the current context to the rows [y0, y1) (combined with the row
 * bands above). E.g. core 0: (0, split), core 1: (split, height), with the
 * split moved every frame to balance the cores. (0, height) = all rows, the
 * default after esr_init. y1 < y0 is ESR_ERROR_INVALID_ARGUMENT.
 */
void esr_set_row_range(int y0, int y1);

/** Destroy the context. Subsequent calls fail with ESR_ERROR_NOT_INITIALIZED. */
void esr_shutdown(void);

/** Returns the oldest unread error and resets it to ESR_OK (like glGetError). */
esr_result_t esr_get_error(void);

/** Human-readable name of a result code (never NULL). */
const char* esr_result_string(esr_result_t result);

/** Fill the whole color buffer with an RGB888 color. */
void esr_clear_color(uint8_t r, uint8_t g, uint8_t b);

/**
 * Fill the whole depth buffer. depth is normalized: 0.0 = near, 1.0 = far
 * (clamped). No-op without a depth buffer.
 */
void esr_clear_depth(float depth);

/* ------------------------------------------------------------------ */
/* Pipeline state                                                       */
/* ------------------------------------------------------------------ */

/** Map NDC to the pixel rectangle [x, x+width) x [y, y+height). */
void esr_set_viewport(int x, int y, int width, int height);

void esr_set_cull_mode(esr_cull_mode_t mode);
void esr_set_front_face(esr_front_face_t face);
void esr_set_polygon_mode(esr_polygon_mode_t mode);
void esr_set_interp_mode(esr_interp_mode_t mode);

/** Enable / disable depth testing and writing (needs a depth buffer). */
void esr_set_depth_test(int enable);
void esr_set_depth_func(esr_depth_func_t func);

/**
 * Bind the programmable stages. Any argument may be NULL:
 *   vs == NULL -> built-in vertex path: vertices are esr_vertex_t, transformed
 *                 by the matrix from esr_set_mvp(); color goes to varyings[0..2].
 *   ps == NULL -> built-in Gouraud fill (fastest, fixed-point) using the color.
 *   uniforms   -> passed untouched to both shaders.
 * When a custom vs is bound and ps is NULL, the first 3 varyings are used as RGB.
 */
void esr_bind_shaders(esr_vertex_shader_fn vs,
                      esr_pixel_shader_fn ps,
                      const void* uniforms);

/**
 * Color-key transparency for pixel shaders (alpha test). While enabled, a
 * pixel whose pixel shader returns exactly `key` (RGB565) is discarded: it
 * writes neither color nor depth, so whatever is behind stays visible. Used
 * for sprites, fences and foliage. Applies to esr_bind_shaders() pixel
 * shaders only. Default: disabled (esr_init resets it).
 */
void esr_set_discard_key(int enable, uint16_t key);

/** Model-View-Projection matrix used by the built-in vertex path. Copied. */
void esr_set_mvp(const esr_mat4_t* mvp);

/* ------------------------------------------------------------------ */
/* Global lighting & fog (built-in vertex path)                         */
/* ------------------------------------------------------------------ */

/**
 * The single global directional ("sun") light. With lighting enabled, every
 * triangle drawn through the built-in vertex path gets a face normal
 * N = normalize((p1 - p0) x (p2 - p0)), computed in world space from the
 * matrix set with esr_set_model() and oriented by esr_set_front_face(), and its
 * vertex colors are scaled by  ambient + diffuse * max(0, N . direction)
 * (clamped to [0, 1]). Meshes need no stored normals.
 * Custom vertex shaders (esr_bind_shaders with vs != NULL) are not affected.
 */
typedef struct esr_light_t {
    esr_vec3_t direction; /* World space, from the surface TOWARDS the light; normalized internally */
    esr_vec3_t diffuse;   /* RGB intensity of the direct light (e.g. {0.8, 0.8, 0.8})             */
    esr_vec3_t ambient;   /* RGB intensity added to every face (e.g. {0.2, 0.2, 0.2})              */
} esr_light_t;

/**
 * Linear distance fog: each vertex color is blended towards `color` by
 * clamp((d - start) / (end - start), 0, 1), where d is the clip-space w (the
 * view depth for esr_mat4_perspective()). Use the clear (sky) color and an
 * `end` near the far plane so distant geometry fades out at the horizon.
 */
typedef struct esr_fog_t {
    float      start; /* View distance where fog begins (>= 0)        */
    float      end;   /* View distance of full fog (> start)          */
    esr_vec3_t color; /* RGB fog color in [0, 1], normally the sky    */
} esr_fog_t;

/**
 * Set and enable the global directional light (copied). NULL disables
 * lighting. A zero-length or non-finite direction is rejected with
 * ESR_ERROR_INVALID_ARGUMENT and leaves the state unchanged.
 */
void esr_set_light(const esr_light_t* light);

/**
 * Object -> world matrix of the following draws (copied), used for the face
 * normals. Set it together with esr_set_mvp() for every object:
 * mvp = proj * view * model. Default: identity.
 */
void esr_set_model(const esr_mat4_t* model);

/**
 * Set and enable distance fog (copied). NULL disables fog. Requires
 * 0 <= start < end, otherwise ESR_ERROR_INVALID_ARGUMENT.
 */
void esr_set_fog(const esr_fog_t* fog);

/* ------------------------------------------------------------------ */
/* Draw calls                                                           */
/* ------------------------------------------------------------------ */

/**
 * Bind a vertex buffer (not copied - must stay valid while drawing).
 *   vertices     - first vertex
 *   vertex_count - number of vertices (indices are validated against it)
 *   stride       - bytes between consecutive vertices; must be at least
 *                  sizeof(esr_vertex_t) when the built-in vertex path is used
 */
void esr_bind_vertex_buffer(const void* vertices, uint32_t vertex_count, uint32_t stride);

/**
 * Draw an indexed triangle list from the bound vertex buffer using the current
 * state: every 3 indices form one triangle; a trailing incomplete triangle is
 * ignored. Out-of-range indices abort the draw with ESR_ERROR_INVALID_ARGUMENT
 * before anything is rendered.
 * Returns the number of pixels written (0 on error).
 */
uint32_t esr_draw_indexed(const uint16_t* indices, uint32_t index_count);

/* ------------------------------------------------------------------ */
/* Matrix helpers (column-major, right-handed, NDC z in [-1, 1])        */
/* ------------------------------------------------------------------ */

esr_mat4_t esr_mat4_identity(void);
/** r = a * b : b is applied first, then a. */
esr_mat4_t esr_mat4_mul(const esr_mat4_t* a, const esr_mat4_t* b);
esr_mat4_t esr_mat4_translate(float x, float y, float z);
esr_mat4_t esr_mat4_scale(float x, float y, float z);
/** Rotations by `radians` around the X / Y / Z axis. */
esr_mat4_t esr_mat4_rotate_x(float radians);
esr_mat4_t esr_mat4_rotate_y(float radians);
esr_mat4_t esr_mat4_rotate_z(float radians);
/** Perspective projection; fov_y in radians, aspect = width / height, 0 < near < far. */
esr_mat4_t esr_mat4_perspective(float fov_y, float aspect, float near_z, float far_z);
/** View matrix looking from eye towards target. */
esr_mat4_t esr_mat4_look_at(esr_vec3_t eye, esr_vec3_t target, esr_vec3_t up);
/** r = m * v */
esr_vec4_t esr_mat4_mul_vec4(const esr_mat4_t* m, esr_vec4_t v);

/* ------------------------------------------------------------------ */
/* Helpers                                                              */
/* ------------------------------------------------------------------ */

/** Pack RGB floats in [0, 1] (clamped) into RGB565 - for pixel shaders. */
static inline uint16_t esr_rgb565(float r, float g, float b) {
    int ir = (int)(r * 31.0f + 0.5f);
    int ig = (int)(g * 63.0f + 0.5f);
    int ib = (int)(b * 31.0f + 0.5f);
    if (ir < 0) ir = 0; else if (ir > 31) ir = 31;
    if (ig < 0) ig = 0; else if (ig > 63) ig = 63;
    if (ib < 0) ib = 0; else if (ib > 31) ib = 31;
    return (uint16_t)((ir << 11) | (ig << 5) | ib);
}

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /* ESR_H */
