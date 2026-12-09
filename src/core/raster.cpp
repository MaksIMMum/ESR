#include "esr/esr_raster.hpp"

#include <type_traits>
#include "esr/esr_depth.hpp"

#include <cmath>
#include <cstdint>
#include <cstring>

namespace esr {

namespace {

constexpr int SUB_BITS = ESR_SUBPIXEL_BITS;
constexpr int32_t SUB_ONE = 1 << SUB_BITS;   // 1 pixel in fixed point
constexpr int32_t SUB_HALF = SUB_ONE >> 1;   // pixel center offset

/** Snap a pixel coordinate to 28.4 fixed point (round to nearest). */
inline int32_t to_fixed(float v) {
    return static_cast<int32_t>(std::floor(v * static_cast<float>(SUB_ONE) + 0.5f));
}

/** floor(v / SUB_ONE) for signed v, without relying on arithmetic right shift. */
inline int32_t floor_div_sub(int32_t v) {
    return v >= 0 ? (v >> SUB_BITS) : -((-v + SUB_ONE - 1) >> SUB_BITS);
}

/** ceil(v / SUB_ONE) for signed v. */
inline int32_t ceil_div_sub(int32_t v) {
    return -floor_div_sub(-v);
}

inline int32_t min3(int32_t a, int32_t b, int32_t c) {
    const int32_t m = a < b ? a : b;
    return m < c ? m : c;
}

inline int32_t max3(int32_t a, int32_t b, int32_t c) {
    const int32_t m = a > b ? a : b;
    return m > c ? m : c;
}

/** Colors are stepped as 8.16 fixed point: 255 << 16 is full intensity. */
constexpr int COLOR_FRAC_BITS = 16;
constexpr int32_t COLOR_MAX = 255 << COLOR_FRAC_BITS;
constexpr float COLOR_SCALE = 255.0f * (1 << COLOR_FRAC_BITS);

inline int32_t to_color_fixed(float v) {
    // Clamp before converting so wild gradients can never overflow int32.
    const float s = v * COLOR_SCALE;
    if (s > 1.0e9f) return 1000000000;
    if (s < -1.0e9f) return -1000000000;
    return static_cast<int32_t>(std::floor(s + 0.5f));
}

inline uint8_t to_u8(int32_t v) {
    if (v <= 0) return 0;
    if (v >= COLOR_MAX) return 255;
    return static_cast<uint8_t>((v + (1 << (COLOR_FRAC_BITS - 1))) >> COLOR_FRAC_BITS);
}

/**
 * 16-bit depth buffer values are in [0, 65535].
 * Stepped in 16.15 fixed point so depth values and gradients fit in signed int32_t.
 * 65535 * 32768 = 2,147,450,880 <= INT32_MAX (2,147,483,647).
 */
constexpr float DEPTH_SCALE = 65535.0f * 32768.0f;

inline uint16_t to_u16_depth(int32_t v) {
    if (v <= 0) return 0;
    if (v >= 2147450880) return 65535;
    return static_cast<uint16_t>((v + (1 << 14)) >> 15);
}

inline int32_t to_depth_fixed(float v) {
    const float s = v * DEPTH_SCALE;
    if (s > 2147450880.0f) return 2147450880;
    if (s < 0.0f) return 0;
    return static_cast<int32_t>(std::floor(s + 0.5f));
}

/**
 * Depth at the AABB origin for the span walkers. The origin is often outside
 * the triangle, where the extrapolated depth can leave [0, 1]; clamping it
 * would shift the depth of every pixel. Instead the value is kept modulo 2^32
 * (the walkers accumulate in uint32_t), so inside the triangle it is exact.
 * Equal to to_depth_fixed() whenever the value is in range.
 */
inline int32_t to_depth_fixed_wrap(float v) {
    const float s = v * DEPTH_SCALE;
    if (!(s > -9.0e18f && s < 9.0e18f)) return to_depth_fixed(v); // NaN / absurd: clamp
    const int64_t i = static_cast<int64_t>(std::floor(s + 0.5f));
    return static_cast<int32_t>(static_cast<uint32_t>(static_cast<uint64_t>(i)));
}

inline int32_t to_depth_gradient_fixed(float v) {
    const float s = v * DEPTH_SCALE;
    if (s > 1.0e9f) return 1000000000;
    if (s < -1.0e9f) return -1000000000;
    return static_cast<int32_t>(std::floor(s + 0.5f));
}

/**
 * One Pineda edge function E(p) = (p.x - a.x) * (b.y - a.y) - (p.y - a.y) * (b.x - a.x),
 * stored as its value at the first pixel center of the AABB plus per-pixel steps.
 */
struct Edge {
    int64_t step_x;   // E(x + 1, y) - E(x, y)
    int64_t step_y;   // E(x, y + 1) - E(x, y)
    int64_t raw;      // Unbiased E at the AABB origin pixel center (for interpolation)
    int64_t biased;   // raw + fill-rule bias (for the coverage test)
};

/**
 * Set up edge a -> b for a triangle with positive area (interior has E > 0).
 *
 * Screen Y points down. With positive area the vertices run counter-clockwise
 * on screen, so:
 *   left edge : b.y > a.y (edge goes down)
 *   top edge  : b.y == a.y and b.x < a.x (horizontal, goes left)
 * Pixels exactly on a top/left edge (E == 0) are covered, on any other edge
 * they are not. With integer E that is "E + bias >= 0", bias in {0, -1}.
 */
inline Edge make_edge(int32_t ax, int32_t ay, int32_t bx, int32_t by, int64_t px, int64_t py) {
    const int64_t A = static_cast<int64_t>(by) - ay;
    const int64_t B = static_cast<int64_t>(ax) - bx;

    Edge e;
    e.step_x = A * SUB_ONE;
    e.step_y = B * SUB_ONE;
    e.raw = (px - ax) * A + (py - ay) * B;

    const bool top_left = (A > 0) || (A == 0 && B > 0);
    e.biased = e.raw + (top_left ? 0 : -1);
    return e;
}

/** True if every value the inner loops will produce for this edge fits in int32. */
inline bool fits_int32(const Edge& e, int span_x, int span_y) {
    const int64_t c[4] = {
        e.biased,
        e.biased + e.step_x * span_x,
        e.biased + e.step_y * span_y,
        e.biased + e.step_x * span_x + e.step_y * span_y,
    };
    for (int64_t v : c) {
        if (v < INT32_MIN || v > INT32_MAX) {
            return false;
        }
    }
    return true;
}

struct ColorSetup {
    int32_t r, g, b;          // 8.16 color at the AABB origin pixel center
    int32_t drdx, dgdx, dbdx; // Per-pixel step in x
    int32_t drdy, dgdy, dbdy; // Per-pixel step in y
};

struct DepthSetup {
    DepthBuffer* db = nullptr;
    DepthFunc func = DepthFunc::Less;
    int32_t z = 0;          // 16.15 depth at the AABB origin pixel center
    int32_t dzdx = 0;       // Per-pixel depth step in x
    int32_t dzdy = 0;       // Per-pixel depth step in y
};

/**
 * Float attribute stepping state. For perspective-correct interpolation the
 * stepped values are A * (1/w) and `q` = 1/w; otherwise they are A directly.
 */
struct VaryingSetup {
    float start[ESR_MAX_VARYINGS] = {0.0f};
    float dvdx[ESR_MAX_VARYINGS]  = {0.0f};
    float dvdy[ESR_MAX_VARYINGS]  = {0.0f};
    uint8_t count = 0;
    float q = 1.0f;     // 1/w at the AABB origin pixel center (Perspective only)
    float dqdx = 0.0f;  // Per-pixel 1/w step in x
    float dqdy = 0.0f;  // Per-pixel 1/w step in y
};

/** Clamp a normalized float color channel to [0, 255]. */
inline uint8_t unit_to_u8(float v) {
    if (!(v > 0.0f)) return 0;   // Also maps NaN to 0.
    if (v >= 1.0f) return 255;
    return static_cast<uint8_t>(v * 255.0f + 0.5f);
}

/**
 * Walk the AABB with float attribute interpolation.
 *
 * Perspective : step A/w and 1/w, recover A = (A/w) * w per shaded pixel.
 * UseShader   : true  -> call pixel_shader(varyings), write RGB565 result;
 *               false -> varyings[0..2] are RGB in [0, 1], written directly.
 */
/**
 * Pixel store for the two framebuffer formats (chosen at compile time so the
 * inner loops stay branch-free). RGB565 is stored as a native uint16_t with
 * the same truncating pack the ST7789 driver uses for RGB888 frames, so an
 * RGB565 render equals an RGB888 render converted for the display.
 */
template <bool P565>
struct PixelWriter;

template <>
struct PixelWriter<false> {
    static constexpr int BPP = 3;
    static inline void rgb(uint8_t* p, uint8_t r, uint8_t g, uint8_t b) {
        p[0] = r;
        p[1] = g;
        p[2] = b;
    }
    static inline void c565(uint8_t* p, uint16_t c) {
        p[0] = esr_rgb565_r(c);
        p[1] = esr_rgb565_g(c);
        p[2] = esr_rgb565_b(c);
    }
};

template <>
struct PixelWriter<true> {
    static constexpr int BPP = 2;
    static inline void rgb(uint8_t* p, uint8_t r, uint8_t g, uint8_t b) {
        const uint16_t v = static_cast<uint16_t>(((r & 0xF8) << 8) | ((g & 0xFC) << 3) | (b >> 3));
        memcpy(p, &v, sizeof(v));
    }
    static inline void c565(uint8_t* p, uint16_t c) { memcpy(p, &c, sizeof(c)); }
};

/**
 * Covered pixel span of one row: the k in [0, n) with w_i + k * s_i >= 0 for
 * all three edges (the exact per-pixel coverage test, solved with integer
 * math). The triangle is convex, so the covered set is one interval.
 * Returns false if the row covers nothing. U is the unsigned type of T.
 */
template <typename T, typename U>
inline bool row_span(const T w[3], const T s[3], int n, int& k0, int& k1) {
    int lo = 0, hi = n - 1;
    for (int i = 0; i < 3; ++i) {
        const T wi = w[i], si = s[i];
        if (si > 0) {
            if (wi < 0) { // first k with wi + k*si >= 0: ceil(-wi / si)
                const U num = static_cast<U>(U(0) - static_cast<U>(wi));
                const U k = (num + static_cast<U>(si) - 1) / static_cast<U>(si);
                if (k > static_cast<U>(hi)) return false;
                if (static_cast<int>(k) > lo) lo = static_cast<int>(k);
            }
        } else if (si < 0) {
            if (wi < 0) return false; // only decreases from here
            // last k with wi + k*si >= 0: floor(wi / -si)
            const U k = static_cast<U>(wi) / static_cast<U>(U(0) - static_cast<U>(si));
            if (k < static_cast<U>(hi)) hi = static_cast<int>(k);
        } else if (wi < 0) {
            return false; // edge parallel to the row and outside
        }
    }
    k0 = lo;
    k1 = hi;
    return lo <= hi;
}

template <typename T, bool HasDepth, bool Perspective, bool UseShader, bool P565>
int walk_shader(Framebuffer& fb, int minx, int miny, int maxx, int maxy,
                const Edge e[3], const VaryingSetup& v_setup, const DepthSetup& d,
                PixelShader pixel_shader, const void* uniforms) {
    const T sx0 = static_cast<T>(e[0].step_x);
    const T sx1 = static_cast<T>(e[1].step_x);
    const T sx2 = static_cast<T>(e[2].step_x);
    const T sy0 = static_cast<T>(e[0].step_y);
    const T sy1 = static_cast<T>(e[1].step_y);
    const T sy2 = static_cast<T>(e[2].step_y);

    T row0 = static_cast<T>(e[0].biased);
    T row1 = static_cast<T>(e[1].biased);
    T row2 = static_cast<T>(e[2].biased);
    // Depth is stepped across the whole AABB, so outside the triangle the
    // 16.15 value can run past INT32_MAX. Accumulate in uint32_t (wrapping is
    // well defined) and reinterpret as signed when used: inside the triangle
    // the value is always back in range.
    uint32_t row_z = static_cast<uint32_t>(d.z);

    float row_v[ESR_MAX_VARYINGS];
    for (uint8_t k = 0; k < v_setup.count; ++k) {
        row_v[k] = v_setup.start[k];
    }
    float row_q = v_setup.q;

    using PW = PixelWriter<P565>;
    const int pitch = fb.width * PW::BPP;
    uint8_t* row_ptr = fb.color + (static_cast<long>(miny) * fb.width + minx) * PW::BPP;

    uint16_t* depth_row_ptr = nullptr;
    int depth_pitch = 0;
    if constexpr (HasDepth) {
        depth_pitch = d.db->width;
        depth_row_ptr = d.db->data + (static_cast<long>(miny) * d.db->width + minx);
    }

    int written = 0;
    using U = typename std::make_unsigned<T>::type;
    const T sx[3] = {sx0, sx1, sx2};
    const int n = maxx - minx + 1;

    RowBands bands(fb, miny);
    for (int y = miny; y <= maxy; ++y) {
        const T wrow[3] = {row0, row1, row2};
        int k0 = 0, k1 = -1;
        const bool own = bands.owned();
        bands.next();
        if (!own || !row_span<T, U>(wrow, sx, n, k0, k1)) {
            k0 = 0; // empty row: no pixel is visited
            k1 = -1;
        }

        float cur_v[ESR_MAX_VARYINGS];
        for (uint8_t k = 0; k < v_setup.count; ++k) {
            cur_v[k] = row_v[k];
        }
        float q = row_q;
        // Skip the uncovered start of the row. The float attributes are
        // advanced with the same additions the per-pixel walk would do, so
        // the result stays bit-identical; coverage and depth work is skipped.
        if (k1 >= k0) {
            for (int s = 0; s < k0; ++s) {
                for (uint8_t k = 0; k < v_setup.count; ++k) {
                    cur_v[k] += v_setup.dvdx[k];
                }
                if constexpr (Perspective) {
                    q += v_setup.dqdx;
                }
            }
        }
        uint32_t z = row_z + static_cast<uint32_t>(k0) * static_cast<uint32_t>(d.dzdx);
        uint8_t* p = row_ptr + k0 * PW::BPP;
        uint16_t* dp = depth_row_ptr ? depth_row_ptr + k0 : nullptr;

        for (int x = k0; x <= k1; ++x) {
            {
                bool pass = true;
                uint16_t frag_z = 0;
                if constexpr (HasDepth) {
                    frag_z = to_u16_depth(static_cast<int32_t>(z));
                    pass = eval_depth_test(frag_z, *dp, d.func);
                }

                if (pass) {
                    const float* frag = cur_v;
                    float persp_v[ESR_MAX_VARYINGS];
                    if constexpr (Perspective) {
                        // Recover A = (A/w) / (1/w): one reciprocal per shaded pixel.
                        const float w = 1.0f / q;
                        for (uint8_t k = 0; k < v_setup.count; ++k) {
                            persp_v[k] = cur_v[k] * w;
                        }
                        frag = persp_v;
                    }
                    if constexpr (UseShader) {
                        const uint16_t col565 = pixel_shader(frag, uniforms);
                        // Depth is written only for kept pixels, so a discarded
                        // (see-through) pixel leaves what is behind it visible.
                        if (!(fb.discard && col565 == fb.discard_key)) {
                            if constexpr (HasDepth) {
                                *dp = frag_z;
                            }
                            PW::c565(p, col565);
                            ++written;
                        }
                    } else {
                        if constexpr (HasDepth) {
                            *dp = frag_z;
                        }
                        PW::rgb(p, unit_to_u8(frag[0]), unit_to_u8(frag[1]), unit_to_u8(frag[2]));
                        ++written;
                    }
                }
            }

            for (uint8_t k = 0; k < v_setup.count; ++k) {
                cur_v[k] += v_setup.dvdx[k];
            }
            if constexpr (Perspective) {
                q += v_setup.dqdx;
            }
            if constexpr (HasDepth) {
                z += static_cast<uint32_t>(d.dzdx);
                ++dp;
            }
            p += PW::BPP;
        }

        row0 += sy0; row1 += sy1; row2 += sy2;
        for (uint8_t k = 0; k < v_setup.count; ++k) {
            row_v[k] += v_setup.dvdy[k];
        }
        if constexpr (Perspective) {
            row_q += v_setup.dqdy;
        }
        row_ptr += pitch;
        if constexpr (HasDepth) {
            row_z += static_cast<uint32_t>(d.dzdy);
            depth_row_ptr += depth_pitch;
        }
    }

    return written;
}

/**
 * Fixed-point (Flat / ScreenSpace Gouraud) walker. For each row the covered
 * span is computed directly from the edge functions (row_span), so the inner
 * loop has no coverage test and never visits empty pixels of the AABB.
 * Produces exactly the pixels of a per-pixel edge test.
 *   ConstColor : all color gradients are zero (flat faces) - no color stepping.
 *   DepthLess  : depth func is Less (the default) - no per-pixel switch.
 * Depth / color are accumulated in uint32_t: outside the covered span the
 * extrapolated 16.15 / 8.16 values may exceed int32, wrapping is well defined
 * and the values are back in range inside the triangle.
 */
template <typename T, bool HasDepth, bool ConstColor, bool DepthLess, bool P565, bool Stripes>
int walk_spans(Framebuffer& fb, int minx, int miny, int maxx, int maxy, const Edge e[3],
               const ColorSetup& c, const DepthSetup& d) {
    using U = typename std::make_unsigned<T>::type;
    const T sx[3] = {static_cast<T>(e[0].step_x), static_cast<T>(e[1].step_x),
                     static_cast<T>(e[2].step_x)};
    const T sy[3] = {static_cast<T>(e[0].step_y), static_cast<T>(e[1].step_y),
                     static_cast<T>(e[2].step_y)};
    T row[3] = {static_cast<T>(e[0].biased), static_cast<T>(e[1].biased),
                static_cast<T>(e[2].biased)};

    uint32_t row_r = static_cast<uint32_t>(c.r), row_g = static_cast<uint32_t>(c.g),
             row_b = static_cast<uint32_t>(c.b);
    uint32_t row_z = static_cast<uint32_t>(d.z);
    const uint32_t drdx = static_cast<uint32_t>(c.drdx), dgdx = static_cast<uint32_t>(c.dgdx),
                   dbdx = static_cast<uint32_t>(c.dbdx), dzdx = static_cast<uint32_t>(d.dzdx);

    const int n = maxx - minx + 1;
    using PW = PixelWriter<P565>;
    const int pitch = fb.width * PW::BPP;
    uint8_t* row_ptr = fb.color + (static_cast<long>(miny) * fb.width + minx) * PW::BPP;
    uint16_t* depth_row_ptr = nullptr;
    int depth_pitch = 0;
    if constexpr (HasDepth) {
        depth_pitch = d.db->width;
        depth_row_ptr = d.db->data + (static_cast<long>(miny) * d.db->width + minx);
    }

    // Constant color: convert once.
    const uint8_t cr = to_u8(c.r), cg = to_u8(c.g), cb = to_u8(c.b);

    // Multi-core row range: start at the first owned row and stop after the
    // last one. Every accumulator is an integer stepped by a constant per row,
    // so jumping k rows (wrapping arithmetic) gives exactly the stepped values.
    int y_first = miny, y_last = maxy;
    if (fb.banded) {
        if (y_first < fb.row_lo) y_first = fb.row_lo;
        if (y_last > fb.row_hi - 1) y_last = fb.row_hi - 1;
        const uint32_t k = static_cast<uint32_t>(y_first > miny ? y_first - miny : 0);
        if (k > 0) {
            for (int i = 0; i < 3; ++i)
                row[i] = static_cast<T>(static_cast<U>(row[i]) + static_cast<U>(sy[i]) * static_cast<U>(k));
            if constexpr (!ConstColor) {
                row_r += static_cast<uint32_t>(c.drdy) * k;
                row_g += static_cast<uint32_t>(c.dgdy) * k;
                row_b += static_cast<uint32_t>(c.dbdy) * k;
            }
            row_ptr += static_cast<long>(pitch) * k;
            if constexpr (HasDepth) {
                row_z += static_cast<uint32_t>(d.dzdy) * k;
                depth_row_ptr += static_cast<long>(depth_pitch) * k;
            }
        }
    }

    int written = 0;
    RowBands bands(fb, y_first); // only consulted for stripes
    for (int y = y_first; y <= y_last; ++y) {
        int k0, k1;
        bool own = true;
        if constexpr (Stripes) {
            own = bands.owned();
            bands.next();
        }
        if (own && row_span<T, U>(row, sx, n, k0, k1)) {
            const uint32_t k = static_cast<uint32_t>(k0);
            uint8_t* p = row_ptr + k0 * PW::BPP;
            uint16_t* dp = nullptr;
            uint32_t z = 0;
            if constexpr (HasDepth) {
                dp = depth_row_ptr + k0;
                z = row_z + k * dzdx;
            }
            uint32_t r = 0, g = 0, b = 0;
            if constexpr (!ConstColor) {
                r = row_r + k * drdx;
                g = row_g + k * dgdx;
                b = row_b + k * dbdx;
            }
            for (int x = k0; x <= k1; ++x) {
                bool pass = true;
                if constexpr (HasDepth) {
                    const uint16_t frag_z = to_u16_depth(static_cast<int32_t>(z));
                    pass = DepthLess ? (frag_z < *dp) : eval_depth_test(frag_z, *dp, d.func);
                    if (pass) *dp = frag_z;
                    z += dzdx;
                    ++dp;
                }
                if (pass) {
                    if constexpr (ConstColor) {
                        PW::rgb(p, cr, cg, cb);
                    } else {
                        PW::rgb(p, to_u8(static_cast<int32_t>(r)), to_u8(static_cast<int32_t>(g)),
                                to_u8(static_cast<int32_t>(b)));
                    }
                    ++written;
                }
                if constexpr (!ConstColor) {
                    r += drdx;
                    g += dgdx;
                    b += dbdx;
                }
                p += PW::BPP;
            }
        }
        row[0] += sy[0];
        row[1] += sy[1];
        row[2] += sy[2];
        if constexpr (!ConstColor) {
            row_r += static_cast<uint32_t>(c.drdy);
            row_g += static_cast<uint32_t>(c.dgdy);
            row_b += static_cast<uint32_t>(c.dbdy);
        }
        row_ptr += pitch;
        if constexpr (HasDepth) {
            row_z += static_cast<uint32_t>(d.dzdy);
            depth_row_ptr += depth_pitch;
        }
    }
    return written;
}

/** Walk the AABB. T is int32_t (fast path) or int64_t (huge triangles). */
template <typename T, bool HasDepth, bool P565>
int walk(Framebuffer& fb, int minx, int miny, int maxx, int maxy, const Edge e[3],
         const ColorSetup& c, const DepthSetup& d) {
    const bool const_color = (c.drdx | c.dgdx | c.dbdx | c.drdy | c.dgdy | c.dbdy) == 0;
    const bool less = !HasDepth || d.func == DepthFunc::Less;
    if (fb.band_count > 1) { // row stripes: per-row ownership test
        if (const_color) {
            return less ? walk_spans<T, HasDepth, true, true, P565, true>(fb, minx, miny, maxx, maxy, e, c, d)
                        : walk_spans<T, HasDepth, true, false, P565, true>(fb, minx, miny, maxx, maxy, e, c, d);
        }
        return less ? walk_spans<T, HasDepth, false, true, P565, true>(fb, minx, miny, maxx, maxy, e, c, d)
                    : walk_spans<T, HasDepth, false, false, P565, true>(fb, minx, miny, maxx, maxy, e, c, d);
    }
    if (const_color) {
        return less ? walk_spans<T, HasDepth, true, true, P565, false>(fb, minx, miny, maxx, maxy, e, c, d)
                    : walk_spans<T, HasDepth, true, false, P565, false>(fb, minx, miny, maxx, maxy, e, c, d);
    }
    return less ? walk_spans<T, HasDepth, false, true, P565, false>(fb, minx, miny, maxx, maxy, e, c, d)
                : walk_spans<T, HasDepth, false, false, P565, false>(fb, minx, miny, maxx, maxy, e, c, d);
}

/** Instantiate walk_shader for the runtime (fits_32, has_depth) combination. */
template <bool Perspective, bool UseShader, bool P565>
int dispatch_walk_shader(bool fits_32, bool has_depth,
                         Framebuffer& fb, int minx, int miny, int maxx, int maxy,
                         const Edge e[3], const VaryingSetup& v, const DepthSetup& d,
                         PixelShader ps, const void* uniforms) {
    if (has_depth) {
        return fits_32
            ? walk_shader<int32_t, true, Perspective, UseShader, P565>(fb, minx, miny, maxx, maxy, e, v, d, ps, uniforms)
            : walk_shader<int64_t, true, Perspective, UseShader, P565>(fb, minx, miny, maxx, maxy, e, v, d, ps, uniforms);
    }
    return fits_32
        ? walk_shader<int32_t, false, Perspective, UseShader, P565>(fb, minx, miny, maxx, maxy, e, v, d, ps, uniforms)
        : walk_shader<int64_t, false, Perspective, UseShader, P565>(fb, minx, miny, maxx, maxy, e, v, d, ps, uniforms);
}

/** True if inv_w is usable for perspective-correct interpolation (finite, > 0). */
inline bool valid_inv_w(float q) {
    return q > 0.0f && std::isfinite(q);
}

} // namespace

int rasterize_line(const ScreenVertex& v0,
                   const ScreenVertex& v1,
                   Framebuffer& fb,
                   DepthBuffer* db,
                   DepthFunc depth_func,
                   PixelShader pixel_shader,
                   const void* uniforms,
                   InterpMode interp_mode) {
    const bool is565 = (fb.format == PixelFormat::RGB565);
    auto put_rgb = [is565](uint8_t* p, uint8_t r, uint8_t g, uint8_t b) {
        if (is565) PixelWriter<true>::rgb(p, r, g, b);
        else PixelWriter<false>::rgb(p, r, g, b);
    };
    if (fb.color == nullptr || fb.width <= 0 || fb.height <= 0) {
        return 0;
    }

    if (!std::isfinite(v0.x) || !std::isfinite(v0.y) ||
        !std::isfinite(v1.x) || !std::isfinite(v1.y)) {
        return 0;
    }

    int x0 = static_cast<int>(std::floor(v0.x + 0.5f));
    int y0 = static_cast<int>(std::floor(v0.y + 0.5f));
    int x1 = static_cast<int>(std::floor(v1.x + 0.5f));
    int y1 = static_cast<int>(std::floor(v1.y + 0.5f));

    int dx = std::abs(x1 - x0);
    int dy = std::abs(y1 - y0);
    int sx = (x0 < x1) ? 1 : -1;
    int sy = (y0 < y1) ? 1 : -1;
    int err = dx - dy;

    int steps = (dx > dy) ? dx : dy;
    float inv_steps = (steps > 0) ? (1.0f / static_cast<float>(steps)) : 0.0f;

    const bool flat = (interp_mode == InterpMode::Flat);
    const bool persp = (interp_mode == InterpMode::Perspective) &&
                       valid_inv_w(v0.inv_w) && valid_inv_w(v1.inv_w);
    // Flat: zero gradients, so every pixel keeps v0 (provoking vertex) attributes.
    if (flat) {
        inv_steps = 0.0f;
    }

    // Fixed-point color and depth interpolation
    int32_t r = to_color_fixed(v0.color.x);
    int32_t g = to_color_fixed(v0.color.y);
    int32_t b = to_color_fixed(v0.color.z);
    int32_t dr = to_color_fixed((v1.color.x - v0.color.x) * inv_steps);
    int32_t dg = to_color_fixed((v1.color.y - v0.color.y) * inv_steps);
    int32_t db_col = to_color_fixed((v1.color.z - v0.color.z) * inv_steps);

    // Depth is screen-linear in every mode (flat lines still need a sloped z).
    const float z_steps = (steps > 0) ? (1.0f / static_cast<float>(steps)) : 0.0f;
    int32_t z = to_depth_fixed(v0.z);
    int32_t dz = to_depth_gradient_fixed((v1.z - v0.z) * z_steps);

    // Float attribute stepping: color in slots [0..2], varyings in [3..].
    // Perspective: step A/w and 1/w, recover A per pixel. Screen-space/Flat: step A.
    constexpr int MAX_ATTR = 3 + ESR_MAX_VARYINGS;
    const uint8_t var_count = v0.varying_count;
    const int attr_count = 3 + var_count;
    float a0[MAX_ATTR], a1[MAX_ATTR];
    a0[0] = v0.color.x; a0[1] = v0.color.y; a0[2] = v0.color.z;
    a1[0] = v1.color.x; a1[1] = v1.color.y; a1[2] = v1.color.z;
    for (uint8_t k = 0; k < var_count; ++k) {
        a0[3 + k] = v0.varyings[k];
        a1[3 + k] = v1.varyings[k];
    }
    const float q0 = persp ? v0.inv_w : 1.0f;
    const float q1 = persp ? v1.inv_w : 1.0f;
    float cur_a[MAX_ATTR], da[MAX_ATTR];
    for (int k = 0; k < attr_count; ++k) {
        cur_a[k] = a0[k] * q0;
        da[k] = (a1[k] * q1 - a0[k] * q0) * inv_steps;
    }
    float cur_q = q0;
    const float dq = (q1 - q0) * inv_steps;
    float cur_v[ESR_MAX_VARYINGS];

    int written = 0;
    const bool has_depth = (db != nullptr && db->data != nullptr &&
                            db->width == fb.width && db->height == fb.height);

    while (true) {
        if (x0 >= 0 && x0 < fb.width && y0 >= 0 && y0 < fb.height && fb_row_owned(fb, y0)) {
            bool pass = true;
            if (has_depth) {
                uint16_t frag_z = to_u16_depth(z);
                uint16_t* dp = db->data + (y0 * db->width + x0);
                if (eval_depth_test(frag_z, *dp, depth_func)) {
                    *dp = frag_z;
                } else {
                    pass = false;
                }
            }

            if (pass) {
                uint8_t* p = fb.color + (y0 * fb.width + x0) * (is565 ? 2 : 3);
                const float w = persp ? 1.0f / cur_q : 1.0f;
                for (uint8_t k = 0; k < var_count; ++k) {
                    cur_v[k] = cur_a[3 + k] * w;
                }
                if (persp && pixel_shader == nullptr) {
                    put_rgb(p, unit_to_u8(cur_a[0] * w), unit_to_u8(cur_a[1] * w),
                            unit_to_u8(cur_a[2] * w));
                } else if (pixel_shader != nullptr) {
                    uint16_t col565 = pixel_shader(cur_v, uniforms);
                    if (is565) PixelWriter<true>::c565(p, col565);
                    else PixelWriter<false>::c565(p, col565);
                } else {
                    put_rgb(p, to_u8(static_cast<int32_t>(r)), to_u8(static_cast<int32_t>(g)),
                            to_u8(static_cast<int32_t>(b)));
                }
                ++written;
            }
        }

        if (x0 == x1 && y0 == y1) break;

        int e2 = 2 * err;
        if (e2 > -dy) {
            err -= dy;
            x0 += sx;
        }
        if (e2 < dx) {
            err += dx;
            y0 += sy;
        }

        r += dr;
        g += dg;
        b += db_col;
        z += dz;
        for (int k = 0; k < attr_count; ++k) {
            cur_a[k] += da[k];
        }
        cur_q += dq;
    }

    return written;
}

namespace {
template <bool P565>
int rasterize_triangle_impl(const ScreenTriangle& tri,
                       Framebuffer& fb,
                       DepthBuffer* db,
                       DepthFunc depth_func,
                       PolygonMode polygon_mode,
                       PixelShader pixel_shader,
                       const void* uniforms,
                       InterpMode interp_mode) {
    if (fb.color == nullptr || fb.width <= 0 || fb.height <= 0) {
        return 0;
    }

    // Wireframe polygon mode: rasterize 3 edges with Bresenham line algorithm
    if (polygon_mode == PolygonMode::Wireframe) {
        int w = 0;
        if (interp_mode == InterpMode::Flat) {
            // Every edge takes the provoking vertex (v0) attributes.
            ScreenVertex e1 = tri.v[1], e2 = tri.v[2];
            e1.color = tri.v[0].color;
            e2.color = tri.v[0].color;
            for (uint8_t k = 0; k < tri.v[0].varying_count; ++k) {
                e1.varyings[k] = tri.v[0].varyings[k];
                e2.varyings[k] = tri.v[0].varyings[k];
            }
            w += rasterize_line(tri.v[0], e1, fb, db, depth_func, pixel_shader, uniforms, interp_mode);
            w += rasterize_line(e1, e2, fb, db, depth_func, pixel_shader, uniforms, InterpMode::ScreenSpace);
            w += rasterize_line(e2, tri.v[0], fb, db, depth_func, pixel_shader, uniforms, InterpMode::ScreenSpace);
            return w;
        }
        w += rasterize_line(tri.v[0], tri.v[1], fb, db, depth_func, pixel_shader, uniforms, interp_mode);
        w += rasterize_line(tri.v[1], tri.v[2], fb, db, depth_func, pixel_shader, uniforms, interp_mode);
        w += rasterize_line(tri.v[2], tri.v[0], fb, db, depth_func, pixel_shader, uniforms, interp_mode);
        return w;
    }

    for (int i = 0; i < 3; ++i) {
        // Negated comparison also rejects NaN.
        if (!(std::fabs(tri.v[i].x) <= ESR_RASTER_GUARD_BAND) ||
            !(std::fabs(tri.v[i].y) <= ESR_RASTER_GUARD_BAND)) {
            return 0;
        }
    }

    // 1. Snap to 28.4 fixed point.
    int32_t X[3], Y[3];
    const Vec3* col[3];
    const float* var[3];
    float Z[3];
    float Q[3]; // 1/w per vertex (perspective-correct interpolation)
    for (int i = 0; i < 3; ++i) {
        X[i] = to_fixed(tri.v[i].x);
        Y[i] = to_fixed(tri.v[i].y);
        col[i] = &tri.v[i].color;
        var[i] = tri.v[i].varyings;
        Z[i] = tri.v[i].z;
        Q[i] = tri.v[i].inv_w;
    }

    // 2. Signed doubled area; normalize winding so the interior is E > 0.
    int64_t area = (static_cast<int64_t>(X[2]) - X[0]) * (static_cast<int64_t>(Y[1]) - Y[0]) -
                   (static_cast<int64_t>(Y[2]) - Y[0]) * (static_cast<int64_t>(X[1]) - X[0]);
    if (area == 0) {
        return 0;
    }
    if (area < 0) {
        int32_t t;
        t = X[1]; X[1] = X[2]; X[2] = t;
        t = Y[1]; Y[1] = Y[2]; Y[2] = t;
        const Vec3* tc = col[1]; col[1] = col[2]; col[2] = tc;
        const float* tv = var[1]; var[1] = var[2]; var[2] = tv;
        float tz = Z[1]; Z[1] = Z[2]; Z[2] = tz;
        float tq = Q[1]; Q[1] = Q[2]; Q[2] = tq;
        area = -area;
    }

    // 3. AABB of pixel centers (x + 0.5) inside the triangle's extent,
    //    clamped to the framebuffer.
    int minx = ceil_div_sub(min3(X[0], X[1], X[2]) - SUB_HALF);
    int miny = ceil_div_sub(min3(Y[0], Y[1], Y[2]) - SUB_HALF);
    int maxx = floor_div_sub(max3(X[0], X[1], X[2]) - SUB_HALF);
    int maxy = floor_div_sub(max3(Y[0], Y[1], Y[2]) - SUB_HALF);
    if (minx < 0) minx = 0;
    if (miny < 0) miny = 0;
    if (maxx > fb.width - 1) maxx = fb.width - 1;
    if (maxy > fb.height - 1) maxy = fb.height - 1;
    if (minx > maxx || miny > maxy || !fb_any_row_owned(fb, miny, maxy)) {
        return 0; // Off-screen, covers no pixel center, or only other cores' rows.
    }

    // 4. Edge functions at the first pixel center. Edge i is opposite vertex i,
    //    so E_i / area is the barycentric weight of vertex i.
    const int64_t px = static_cast<int64_t>(minx) * SUB_ONE + SUB_HALF;
    const int64_t py = static_cast<int64_t>(miny) * SUB_ONE + SUB_HALF;
    const Edge e[3] = {
        make_edge(X[1], Y[1], X[2], Y[2], px, py),
        make_edge(X[2], Y[2], X[0], Y[0], px, py),
        make_edge(X[0], Y[0], X[1], Y[1], px, py),
    };

    // 5. Color & depth gradients: one reciprocal per triangle instead of per-pixel divisions.
    const float inv_area = 1.0f / static_cast<float>(area);
    const float w0 = static_cast<float>(e[0].raw) * inv_area;
    const float w1 = static_cast<float>(e[1].raw) * inv_area;
    const float w2 = static_cast<float>(e[2].raw) * inv_area;
    const float dx0 = static_cast<float>(e[0].step_x) * inv_area;
    const float dx1 = static_cast<float>(e[1].step_x) * inv_area;
    const float dx2 = static_cast<float>(e[2].step_x) * inv_area;
    const float dy0 = static_cast<float>(e[0].step_y) * inv_area;
    const float dy1 = static_cast<float>(e[1].step_y) * inv_area;
    const float dy2 = static_cast<float>(e[2].step_y) * inv_area;

    DepthSetup d;
    const bool has_depth = (db != nullptr && db->data != nullptr &&
                            db->width == fb.width && db->height == fb.height);
    if (has_depth) {
        d.db = db;
        d.func = depth_func;
        // Depth (z_ndc = z/w) is linear in screen space in every interpolation mode.
        const float z0 = w0 * Z[0] + w1 * Z[1] + w2 * Z[2];
        const float dz_dx = dx0 * Z[0] + dx1 * Z[1] + dx2 * Z[2];
        const float dz_dy = dy0 * Z[0] + dy1 * Z[1] + dy2 * Z[2];
        d.z = to_depth_fixed_wrap(z0);
        d.dzdx = to_depth_gradient_fixed(dz_dx);
        d.dzdy = to_depth_gradient_fixed(dz_dy);
    }

    // 6. Walk the box. 32-bit accumulators whenever they cannot overflow
    //    (always true for normal on-screen geometry), 64-bit otherwise.
    const int span_x = maxx - minx + 1;
    const int span_y = maxy - miny + 1;
    const bool fits_32 = fits_int32(e[0], span_x, span_y) &&
                         fits_int32(e[1], span_x, span_y) &&
                         fits_int32(e[2], span_x, span_y);

    const bool use_shader = (pixel_shader != nullptr);

    // Perspective-correct mode needs a usable 1/w on every vertex; otherwise
    // (e.g. hand-built screen triangles with inv_w == 0) fall back to affine.
    InterpMode mode = interp_mode;
    if (mode == InterpMode::Perspective &&
        !(valid_inv_w(Q[0]) && valid_inv_w(Q[1]) && valid_inv_w(Q[2]))) {
        mode = InterpMode::ScreenSpace;
    }

    // ---- 7a. Flat: provoking vertex tri.v[0], zero gradients. --------------
    // tri.v[0] is never swapped by the winding normalization above.
    if (mode == InterpMode::Flat) {
        if (use_shader) {
            VaryingSetup v_setup;
            v_setup.count = tri.v[0].varying_count;
            for (uint8_t k = 0; k < v_setup.count; ++k) {
                v_setup.start[k] = tri.v[0].varyings[k];
            }
            return dispatch_walk_shader<false, true, P565>(fits_32, has_depth, fb, minx, miny, maxx, maxy,
                                                     e, v_setup, d, pixel_shader, uniforms);
        }
        ColorSetup c{};
        c.r = to_color_fixed(tri.v[0].color.x);
        c.g = to_color_fixed(tri.v[0].color.y);
        c.b = to_color_fixed(tri.v[0].color.z);
        if (has_depth) {
            return fits_32 ? walk<int32_t, true, P565>(fb, minx, miny, maxx, maxy, e, c, d)
                           : walk<int64_t, true, P565>(fb, minx, miny, maxx, maxy, e, c, d);
        }
        return fits_32 ? walk<int32_t, false, P565>(fb, minx, miny, maxx, maxy, e, c, d)
                       : walk<int64_t, false, P565>(fb, minx, miny, maxx, maxy, e, c, d);
    }

    // ---- 7b. Perspective-correct: step A/w and 1/w, divide per pixel. -----
    if (mode == InterpMode::Perspective) {
        VaryingSetup v_setup;
        const float* src[3];
        float color_attr[3][3];
        if (use_shader) {
            v_setup.count = tri.v[0].varying_count;
            for (int i = 0; i < 3; ++i) src[i] = var[i];
        } else {
            v_setup.count = 3; // RGB written directly by the walker
            for (int i = 0; i < 3; ++i) {
                color_attr[i][0] = col[i]->x;
                color_attr[i][1] = col[i]->y;
                color_attr[i][2] = col[i]->z;
                src[i] = color_attr[i];
            }
        }
        for (uint8_t k = 0; k < v_setup.count; ++k) {
            const float a0 = src[0][k] * Q[0];
            const float a1 = src[1][k] * Q[1];
            const float a2 = src[2][k] * Q[2];
            v_setup.start[k] = w0 * a0 + w1 * a1 + w2 * a2;
            v_setup.dvdx[k]  = dx0 * a0 + dx1 * a1 + dx2 * a2;
            v_setup.dvdy[k]  = dy0 * a0 + dy1 * a1 + dy2 * a2;
        }
        v_setup.q    = w0 * Q[0] + w1 * Q[1] + w2 * Q[2];
        v_setup.dqdx = dx0 * Q[0] + dx1 * Q[1] + dx2 * Q[2];
        v_setup.dqdy = dy0 * Q[0] + dy1 * Q[1] + dy2 * Q[2];

        if (use_shader) {
            return dispatch_walk_shader<true, true, P565>(fits_32, has_depth, fb, minx, miny, maxx, maxy,
                                                    e, v_setup, d, pixel_shader, uniforms);
        }
        return dispatch_walk_shader<true, false, P565>(fits_32, has_depth, fb, minx, miny, maxx, maxy,
                                                 e, v_setup, d, nullptr, nullptr);
    }

    // ---- 7c. Screen-space (affine) barycentric interpolation. -------------
    if (use_shader) {
        VaryingSetup v_setup;
        v_setup.count = tri.v[0].varying_count;
        for (uint8_t k = 0; k < v_setup.count; ++k) {
            float val0 = var[0][k];
            float val1 = var[1][k];
            float val2 = var[2][k];
            v_setup.start[k] = w0 * val0 + w1 * val1 + w2 * val2;
            v_setup.dvdx[k]  = dx0 * val0 + dx1 * val1 + dx2 * val2;
            v_setup.dvdy[k]  = dy0 * val0 + dy1 * val1 + dy2 * val2;
        }
        return dispatch_walk_shader<false, true, P565>(fits_32, has_depth, fb, minx, miny, maxx, maxy,
                                                 e, v_setup, d, pixel_shader, uniforms);
    }

    // Fast-path: default fixed-point Gouraud rasterization
    ColorSetup c;
    c.r = to_color_fixed(w0 * col[0]->x + w1 * col[1]->x + w2 * col[2]->x);
    c.g = to_color_fixed(w0 * col[0]->y + w1 * col[1]->y + w2 * col[2]->y);
    c.b = to_color_fixed(w0 * col[0]->z + w1 * col[1]->z + w2 * col[2]->z);
    c.drdx = to_color_fixed(dx0 * col[0]->x + dx1 * col[1]->x + dx2 * col[2]->x);
    c.dgdx = to_color_fixed(dx0 * col[0]->y + dx1 * col[1]->y + dx2 * col[2]->y);
    c.dbdx = to_color_fixed(dx0 * col[0]->z + dx1 * col[1]->z + dx2 * col[2]->z);
    c.drdy = to_color_fixed(dy0 * col[0]->x + dy1 * col[1]->x + dy2 * col[2]->x);
    c.dgdy = to_color_fixed(dy0 * col[0]->y + dy1 * col[1]->y + dy2 * col[2]->y);
    c.dbdy = to_color_fixed(dy0 * col[0]->z + dy1 * col[1]->z + dy2 * col[2]->z);

    if (has_depth) {
        if (fits_32) {
            return walk<int32_t, true, P565>(fb, minx, miny, maxx, maxy, e, c, d);
        }
        return walk<int64_t, true, P565>(fb, minx, miny, maxx, maxy, e, c, d);
    }
    if (fits_32) {
        return walk<int32_t, false, P565>(fb, minx, miny, maxx, maxy, e, c, d);
    }
    return walk<int64_t, false, P565>(fb, minx, miny, maxx, maxy, e, c, d);
}
} // namespace

int rasterize_triangle(const ScreenTriangle& tri,
                       Framebuffer& fb,
                       DepthBuffer* db,
                       DepthFunc depth_func,
                       PolygonMode polygon_mode,
                       PixelShader pixel_shader,
                       const void* uniforms,
                       InterpMode interp_mode) {
    if (fb.format == PixelFormat::RGB565) {
        return rasterize_triangle_impl<true>(tri, fb, db, depth_func, polygon_mode, pixel_shader, uniforms, interp_mode);
    }
    return rasterize_triangle_impl<false>(tri, fb, db, depth_func, polygon_mode, pixel_shader, uniforms, interp_mode);
}

} // namespace esr
