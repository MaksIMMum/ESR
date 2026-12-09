/**

 * Controls on hardware:
 *   - Left Stick  (GPIO 4, 5)   : Move & bank/tilt the primary 3D cube in X/Y
 *   - Right Stick (GPIO 6, 7)   : Orbit 3D camera (yaw & pitch) around the scene
 *   - Left Click  (SW, GPIO 16) : Toggle Wireframe vs. Solid Fill
 *   - Right Click (SW, GPIO 15) : Reset camera & cycle Interpolation (Persp/Screen/Flat)
 *
 * Build & flash without touching default env:
 *   pio run -e joystick_test -t upload -t monitor
 */

#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "esr/esr.h"

#ifdef ESP_PLATFORM
#include "driver/gpio.h"
#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "joystick.h"
#include "st7789.h"
#endif

#define RENDER_W 160
#define RENDER_H 120
#define ST7789_PIN_BL 9

/* Static render targets in Internal SRAM (~96 KB total) */
static uint8_t  s_color_buf[RENDER_H][RENDER_W][3];
static uint16_t s_depth_buf[RENDER_H][RENDER_W];

/* Mesh 1: Unit Cube (CCW front faces) */
static const esr_vertex_t CUBE_VERTS[8] = {
    {{-0.5f, -0.5f,  0.5f}, {1.00f, 0.25f, 0.25f}},
    {{ 0.5f, -0.5f,  0.5f}, {0.25f, 1.00f, 0.35f}},
    {{ 0.5f,  0.5f,  0.5f}, {0.25f, 0.45f, 1.00f}},
    {{-0.5f,  0.5f,  0.5f}, {1.00f, 0.90f, 0.20f}},
    {{-0.5f, -0.5f, -0.5f}, {0.95f, 0.25f, 0.95f}},
    {{ 0.5f, -0.5f, -0.5f}, {0.20f, 0.95f, 0.95f}},
    {{ 0.5f,  0.5f, -0.5f}, {1.00f, 1.00f, 1.00f}},
    {{-0.5f,  0.5f, -0.5f}, {1.00f, 0.55f, 0.15f}},
};

static const uint16_t CUBE_INDICES[36] = {
    0, 1, 2,  0, 2, 3, /* +Z */
    5, 4, 7,  5, 7, 6, /* -Z */
    1, 5, 6,  1, 6, 2, /* +X */
    4, 0, 3,  4, 3, 7, /* -X */
    3, 2, 6,  3, 6, 7, /* +Y */
    4, 5, 1,  4, 1, 0, /* -Y */
};

/* Mesh 2: Reference Diamond / Octahedron (CCW front faces) */
static const esr_vertex_t DIAMOND_VERTS[6] = {
    {{ 0.0f,  0.65f,  0.0f}, {0.20f, 1.00f, 0.85f}}, /* Top    */
    {{ 0.0f, -0.65f,  0.0f}, {0.95f, 0.20f, 0.60f}}, /* Bottom */
    {{-0.45f, 0.0f,  0.45f}, {1.00f, 0.85f, 0.20f}}, /* FL     */
    {{ 0.45f, 0.0f,  0.45f}, {0.30f, 0.70f, 1.00f}}, /* FR     */
    {{ 0.45f, 0.0f, -0.45f}, {0.40f, 1.00f, 0.40f}}, /* BR     */
    {{-0.45f, 0.0f, -0.45f}, {1.00f, 0.40f, 0.25f}}, /* BL     */
};

static const uint16_t DIAMOND_INDICES[24] = {
    0, 2, 3,  0, 3, 4,  0, 4, 5,  0, 5, 2, /* Upper faces */
    1, 3, 2,  1, 4, 3,  1, 5, 4,  1, 2, 5, /* Lower faces */
};

/** Draw a small 2D joystick crosshair widget directly into s_color_buf. */
static void draw_stick_widget(int cx, int cy, int radius, float sx, float sy, bool btn_down,
                              uint8_t dot_r, uint8_t dot_g, uint8_t dot_b) {
    /* Outer box outline */
    for (int i = -radius; i <= radius; ++i) {
        int x0 = cx + i, x1 = cx - radius, x2 = cx + radius;
        int y0 = cy + i, y1 = cy - radius, y2 = cy + radius;
        uint8_t br = btn_down ? 255 : 70;
        uint8_t bg = btn_down ? 230 : 80;
        uint8_t bb = btn_down ? 60  : 100;
        if (x0 >= 0 && x0 < RENDER_W && y1 >= 0 && y1 < RENDER_H) {
            s_color_buf[y1][x0][0] = br; s_color_buf[y1][x0][1] = bg; s_color_buf[y1][x0][2] = bb;
        }
        if (x0 >= 0 && x0 < RENDER_W && y2 >= 0 && y2 < RENDER_H) {
            s_color_buf[y2][x0][0] = br; s_color_buf[y2][x0][1] = bg; s_color_buf[y2][x0][2] = bb;
        }
        if (x1 >= 0 && x1 < RENDER_W && y0 >= 0 && y0 < RENDER_H) {
            s_color_buf[y0][x1][0] = br; s_color_buf[y0][x1][1] = bg; s_color_buf[y0][x1][2] = bb;
        }
        if (x2 >= 0 && x2 < RENDER_W && y0 >= 0 && y0 < RENDER_H) {
            s_color_buf[y0][x2][0] = br; s_color_buf[y0][x2][1] = bg; s_color_buf[y0][x2][2] = bb;
        }
    }

    /* Live stick position dot (3x3 px) */
    int px = cx + (int)(sx * (float)(radius - 2));
    int py = cy + (int)(sy * (float)(radius - 2));
    for (int dy = -1; dy <= 1; ++dy) {
        for (int dx = -1; dx <= 1; ++dx) {
            int x = px + dx;
            int y = py + dy;
            if (x >= 0 && x < RENDER_W && y >= 0 && y < RENDER_H) {
                s_color_buf[y][x][0] = btn_down ? 255 : dot_r;
                s_color_buf[y][x][1] = btn_down ? 255 : dot_g;
                s_color_buf[y][x][2] = btn_down ? 255 : dot_b;
            }
        }
    }
}

extern "C" void app_main(void) {
    printf("\n=======================================================\n");
    printf("   ESR Dual-Joystick Hardware Test (Pure esr.h C API)  \n");
    printf("=======================================================\n");

#ifdef ESP_PLATFORM
    /* Drive backlight pin HIGH (GPIO 9 on perfboard schematic) */
    gpio_set_direction((gpio_num_t)ST7789_PIN_BL, GPIO_MODE_OUTPUT);
    gpio_set_level((gpio_num_t)ST7789_PIN_BL, 1);

    if (st7789_init() == ESP_OK) {
        st7789_fill_color(0x0842);
    }

    if (joystick_init() != ESP_OK) {
        printf("ERROR: joystick_init() failed! Check GPIO wiring.\n");
    }
#endif

    /* Initialize ESR exclusively via public esr.h C API */
    esr_config_t cfg = {
        &s_color_buf[0][0][0],
        &s_depth_buf[0][0],
        RENDER_W,
        RENDER_H,
    };
    if (esr_init(&cfg) != ESR_OK) {
        printf("FATAL: esr_init failed!\n");
        return;
    }

    esr_set_cull_mode(ESR_CULL_BACK);
    esr_set_front_face(ESR_FRONT_FACE_CCW);
    esr_set_interp_mode(ESR_INTERP_PERSPECTIVE);

    const esr_mat4_t proj = esr_mat4_perspective(
        1.0471976f /* 60 deg */, (float)RENDER_W / (float)RENDER_H, 0.1f, 100.0f);

    const int dst_x = (240 - RENDER_W) / 2;
    const int dst_y = (320 - RENDER_H) / 2;

    float pos_x = -0.55f;
    float pos_y = 0.0f;
    float cam_yaw = 0.0f;
    float cam_pitch = 0.25f;
    float spin = 0.0f;

    bool wireframe = false;
    int interp_idx = 2; /* 0 = Flat, 1 = ScreenSpace, 2 = Perspective */
    uint32_t frame = 0;

    while (1) {
        joystick_state_t joy;
        memset(&joy, 0, sizeof(joy));
#ifdef ESP_PLATFORM
        joystick_poll(&joy);
#endif

        /* Left button click: Toggle Wireframe vs Solid Fill */
        if (joy.l_pressed) {
            wireframe = !wireframe;
            esr_set_polygon_mode(wireframe ? ESR_POLYGON_WIREFRAME : ESR_POLYGON_FILL);
            printf("[BTN] Left SW clicked -> PolygonMode = %s\n", wireframe ? "WIREFRAME" : "FILL");
        }

        /* Right button click: Reset position/camera & cycle Interpolation mode */
        if (joy.r_pressed) {
            pos_x = -0.55f;
            pos_y = 0.0f;
            cam_yaw = 0.0f;
            cam_pitch = 0.25f;
            interp_idx = (interp_idx + 1) % 3;
            const esr_interp_mode_t modes[3] = {
                ESR_INTERP_FLAT, ESR_INTERP_SCREEN_SPACE, ESR_INTERP_PERSPECTIVE};
            const char* mode_names[3] = {"FLAT", "SCREEN_SPACE", "PERSPECTIVE"};
            esr_set_interp_mode(modes[interp_idx]);
            printf("[BTN] Right SW clicked -> Reset & InterpMode = %s\n", mode_names[interp_idx]);
        }

        /* Left stick: move & tilt primary cube */
        pos_x += joy.lx * 0.06f;
        pos_y -= joy.ly * 0.06f;
        if (pos_x < -1.8f) pos_x = -1.8f;
        if (pos_x >  1.8f) pos_x =  1.8f;
        if (pos_y < -1.3f) pos_y = -1.3f;
        if (pos_y >  1.3f) pos_y =  1.3f;

        /* Right stick: orbit camera yaw & pitch */
        cam_yaw   += joy.rx * 0.06f;
        cam_pitch += joy.ry * 0.04f;
        if (cam_pitch < -1.2f) cam_pitch = -1.2f;
        if (cam_pitch >  1.2f) cam_pitch =  1.2f;

        spin += 0.03f;

        /* Build Orbit Camera View-Projection matrix */
        const float cam_dist = 3.4f;
        esr_vec3_t eye = {
            cam_dist * cosf(cam_pitch) * sinf(cam_yaw),
            cam_dist * sinf(cam_pitch),
            cam_dist * cosf(cam_pitch) * cosf(cam_yaw),
        };
        esr_vec3_t target = {0.0f, 0.0f, 0.0f};
        esr_vec3_t up     = {0.0f, 1.0f, 0.0f};
        esr_mat4_t view   = esr_mat4_look_at(eye, target, up);
        esr_mat4_t vp     = esr_mat4_mul(&proj, &view);

        /* Clear frame */
        esr_clear_color(16, 18, 26);
        esr_clear_depth(1.0f);

        /* Object 1: Player Cube controlled + banked by Left Stick */
        {
            esr_mat4_t t  = esr_mat4_translate(pos_x, pos_y, 0.0f);
            esr_mat4_t rz = esr_mat4_rotate_z(-joy.lx * 0.65f);
            esr_mat4_t rx = esr_mat4_rotate_x(joy.ly * 0.65f + 0.35f);
            esr_mat4_t ry = esr_mat4_rotate_y(spin * 0.5f);
            esr_mat4_t r  = esr_mat4_mul(&rz, &rx);
            r             = esr_mat4_mul(&r, &ry);
            esr_mat4_t m  = esr_mat4_mul(&t, &r);
            esr_mat4_t mvp = esr_mat4_mul(&vp, &m);

            esr_bind_vertex_buffer(CUBE_VERTS, 8, sizeof(esr_vertex_t));
            esr_set_mvp(&mvp);
            esr_draw_indexed(CUBE_INDICES, 36);
        }

        /* Object 2: Spinning Reference Diamond on the right (tests Z-occlusion!) */
        {
            esr_mat4_t t   = esr_mat4_translate(0.75f, 0.0f, -0.2f);
            esr_mat4_t ry  = esr_mat4_rotate_y(-spin * 1.2f);
            esr_mat4_t m   = esr_mat4_mul(&t, &ry);
            esr_mat4_t mvp = esr_mat4_mul(&vp, &m);

            esr_bind_vertex_buffer(DIAMOND_VERTS, 6, sizeof(esr_vertex_t));
            esr_set_mvp(&mvp);
            esr_draw_indexed(DIAMOND_INDICES, 24);
        }

        /* Draw visual 2D stick indicator widgets in top-left & top-right corners */
        draw_stick_widget(14,            14, 10, joy.lx, joy.ly, joy.l_down, 80, 255, 120);
        draw_stick_widget(RENDER_W - 15, 14, 10, joy.rx, joy.ry, joy.r_down, 80, 200, 255);

#ifdef ESP_PLATFORM
        st7789_draw_rgb888_buffer(dst_x, dst_y, RENDER_W, RENDER_H, &s_color_buf[0][0][0]);

        if ((frame % 20) == 0) {
            printf("[JOY] L:(%+.2f, %+.2f) [raw %4d,%4d] sw=%d | R:(%+.2f, %+.2f) [raw %4d,%4d] sw=%d\n",
                   joy.lx, joy.ly, joy.raw_lx, joy.raw_ly, (int)joy.l_down,
                   joy.rx, joy.ry, joy.raw_rx, joy.raw_ry, (int)joy.r_down);
        }
        vTaskDelay(1);
#endif
        ++frame;
    }
}
