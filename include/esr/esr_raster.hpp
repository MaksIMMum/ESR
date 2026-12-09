#ifndef ESR_RASTER_HPP
#define ESR_RASTER_HPP

#include <stdint.h>

#include "esr/esr_pipeline.hpp"
#include "esr/esr_depth.hpp"

namespace esr {

/* ------------------------------------------------------------------ */
/* Framebuffer                                                          */
/* ------------------------------------------------------------------ */

/** Pixel layout of a color buffer. */
enum class PixelFormat : uint8_t {
    RGB888 = 0, /* 3 bytes per pixel: R, G, B                                  */
    RGB565 = 1, /* 2 bytes per pixel: native-endian uint16_t, R in bits 15..11 */
};

/**
 * Non-owning view of a color buffer.
 * RGB888 (default): row-major, 3 bytes per pixel (R, G, B), pitch = width * 3.
 * RGB565: row-major uint16_t per pixel (2-byte aligned), pitch = width * 2.
 * RGB565 matches the display format, so the present step does no conversion
 * and the buffer is a third smaller.
 */
struct Framebuffer {
    uint8_t* color = nullptr;
    int width = 0;
    int height = 0;
    PixelFormat format = PixelFormat::RGB888;

    /* Rows this view may write, for multi-core rendering: rows in
       [row_lo, row_hi) that, when band_count > 1, also satisfy
       (y / band_rows) % band_count == band_index. Each core renders the same
       draws with its own rows; rows are rasterized independently, so the union
       is pixel-identical to a single-core render. */
    int row_lo = 0;
    int row_hi = 1 << 30;
    int band_rows = 0;
    int band_count = 1;
    int band_index = 0;
    bool banded = false; /* cached: not every row is owned (see fb_update_banded) */

    /* Color-key discard for pixel shaders (esr_set_discard_key): a shaded
       pixel equal to discard_key writes neither color nor depth. */
    bool discard = false;
    uint16_t discard_key = 0;
};

/** Recompute fb.banded after changing the row fields. */
inline void fb_update_banded(Framebuffer& fb) {
    fb.banded = fb.band_count > 1 || fb.row_lo > 0 || fb.row_hi < fb.height;
}

inline int bytes_per_pixel(PixelFormat f) { return f == PixelFormat::RGB565 ? 2 : 3; }

/** True if this view does not own every row. */
inline bool fb_banded(const Framebuffer& fb) { return fb.banded; }

/** True if row y belongs to this framebuffer view (always true when not banded). */
inline bool fb_row_owned(const Framebuffer& fb, int y) {
    if (!fb.banded) return true;
    if (y < fb.row_lo || y >= fb.row_hi) return false;
    return fb.band_count <= 1 || (y / fb.band_rows) % fb.band_count == fb.band_index;
}

/**
 * Incremental fb_row_owned() for consecutive rows starting at y0, without a
 * division per row: call owned() for the current row, then next().
 */
struct RowBands {
    bool on = false, stripes = false;
    int y = 0, row_lo = 0, row_hi = 0;
    int lo = 0, hi = 0, period = 1, pos = 0;
    RowBands(const Framebuffer& fb, int y0) {
        on = fb.banded;
        if (!on) return;
        y = y0;
        row_lo = fb.row_lo;
        row_hi = fb.row_hi;
        stripes = fb.band_count > 1;
        if (stripes) {
            period = fb.band_rows * fb.band_count;
            lo = fb.band_index * fb.band_rows;
            hi = lo + fb.band_rows;
            pos = y0 % period;
        }
    }
    bool owned() const {
        if (!on) return true;
        if (y < row_lo || y >= row_hi) return false;
        return !stripes || (pos >= lo && pos < hi);
    }
    void next() {
        if (!on) return;
        ++y;
        if (stripes && ++pos == period) pos = 0;
    }
};

/** True if any row in [y0, y1] belongs to this framebuffer view. */
inline bool fb_any_row_owned(const Framebuffer& fb, int y0, int y1) {
    if (!fb.banded) return y0 <= y1;
    if (y0 < fb.row_lo) y0 = fb.row_lo;
    if (y1 > fb.row_hi - 1) y1 = fb.row_hi - 1;
    if (y0 > y1) return false;
    if (fb.band_count <= 1) return true;
    const int period = fb.band_rows * fb.band_count;
    const int lo = fb.band_index * fb.band_rows;
    const int pos = y0 % period;
    if (pos >= lo && pos < lo + fb.band_rows) return true;
    const int d = (lo - pos + period) % period; // rows until the next owned band
    return y0 + d <= y1;
}

/* ------------------------------------------------------------------ */
/* Triangle rasterizer                                                  */
/* ------------------------------------------------------------------ */

/**
 * Sub-pixel precision of the rasterizer: screen coordinates are snapped to
 * 1 / (1 << ESR_SUBPIXEL_BITS) of a pixel (28.4 fixed point) before edge setup.
 */
constexpr int ESR_SUBPIXEL_BITS = 4;

/**
 * Triangles with any vertex further than this many pixels from the origin
 * (or with NaN/Inf coordinates) are rejected. Keeps all edge-function math
 * inside 64-bit integer range. Ordinary geometry never comes close to it.
 */
constexpr float ESR_RASTER_GUARD_BAND = 4194304.0f; // 2^22 px

/**
 * Rasterize one screen-space triangle into the framebuffer with
 * linearly interpolated vertex colors and optional 16-bit depth testing.
 *
 * Algorithm:
 *  - Vertices are snapped to 28.4 fixed point.
 *  - Only pixels inside the triangle's Axis-Aligned Bounding Box, clamped to
 *    the framebuffer [0, width) x [0, height), are visited.
 *  - Coverage uses Pineda edge functions E(x, y) = A*x + B*y + C evaluated
 *    incrementally: one integer add per edge per pixel, no per-pixel division.
 *  - Top-Left fill rule: a pixel center that lies exactly on an edge is
 *    covered only if that edge is a top or left edge. Triangles sharing an
 *    edge therefore never leave gaps and never draw a pixel twice.
 *  - Colors and depth are stepped with per-triangle gradients (one reciprocal of the
 *    area per triangle).
 *  - Early-Z: if a DepthBuffer is provided, depth comparison is evaluated before
 *    pixel shading, immediately discarding hidden/occluded fragments.
 *  - Attribute interpolation (colors and shader varyings) follows `interp_mode`:
 *      Flat        : attributes of tri.v[0] (provoking vertex), zero gradients.
 *      ScreenSpace : affine barycentric stepping (fixed-point fast path when no
 *                    pixel shader is bound).
 *      Perspective : A*inv_w and inv_w are stepped linearly, A = (A*inv_w) / inv_w
 *                    is recovered per shaded pixel (Hecker). Needs valid inv_w > 0.
 *
 * Both clockwise and counter-clockwise winding are accepted.
 * Degenerate (zero-area) triangles draw nothing.
 *
 * @param tri         Screen-space triangle.
 * @param fb          Target color framebuffer.
 * @param db          Optional target 16-bit depth buffer (nullptr to disable depth testing).
 * @param depth_func  Depth comparison function (defaults to DepthFunc::Less).
 * @return Number of pixels written.
 */
/**
 * Rasterize a 2D screen-space line between two vertices using Bresenham's integer line algorithm.
 * Interpolates RGB vertex colors and varyings according to `interp_mode`
 * (Flat uses v0), depth is always linear in screen space.
 *
 * @param v0          Start vertex.
 * @param v1          End vertex.
 * @param fb          Target color framebuffer.
 * @param db          Optional target 16-bit depth buffer (nullptr to disable depth testing).
 * @param depth_func  Depth comparison function (defaults to DepthFunc::Less).
 * @return Number of pixels written.
 */
int rasterize_line(const ScreenVertex& v0,
                   const ScreenVertex& v1,
                   Framebuffer& fb,
                   DepthBuffer* db = nullptr,
                   DepthFunc depth_func = DepthFunc::Less,
                   PixelShader pixel_shader = nullptr,
                   const void* uniforms = nullptr,
                   InterpMode interp_mode = InterpMode::ScreenSpace);

int rasterize_triangle(const ScreenTriangle& tri,
                       Framebuffer& fb,
                       DepthBuffer* db = nullptr,
                       DepthFunc depth_func = DepthFunc::Less,
                       PolygonMode polygon_mode = PolygonMode::Fill,
                       PixelShader pixel_shader = nullptr,
                       const void* uniforms = nullptr,
                       InterpMode interp_mode = InterpMode::ScreenSpace);

} // namespace esr

#endif // ESR_RASTER_HPP
