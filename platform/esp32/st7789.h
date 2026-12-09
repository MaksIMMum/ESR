#pragma once

#include <stdint.h>
#include <stddef.h>
#include "esp_err.h"

#define ST7789_WIDTH   240
#define ST7789_HEIGHT  320

#define ST7789_PIN_MOSI 11
#define ST7789_PIN_SCLK 12
#define ST7789_PIN_CS   10
#define ST7789_PIN_DC   13
#define ST7789_PIN_RST  14

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Initialize SPI bus, GPIOs, and ST7789 display controller
 */
esp_err_t st7789_init(void);

/**
 * @brief Fill the entire 240x320 display with a single RGB565 color
 */
void st7789_fill_color(uint16_t rgb565);

/**
 * @brief Push a rectangular RGB565 pixel buffer to the display
 */
void st7789_draw_bitmap(uint16_t x, uint16_t y, uint16_t w, uint16_t h, const uint16_t *data);

/**
 * @brief Convert an RGB888 framebuffer to RGB565 and present it asynchronously.
 *
 * The pixels are converted into a persistent DMA buffer and queued to the SPI
 * DMA engine; the call returns without waiting for the transfer, so the source
 * buffer may be overwritten immediately (it is fully consumed before return).
 */
void st7789_draw_rgb888_buffer(int dst_x, int dst_y, int w, int h, const uint8_t *rgb888_data);

/**
 * @brief Same as st7789_draw_rgb888_buffer(), with nearest-neighbour scaling of a
 *        src_w x src_h framebuffer to a dst_w x dst_h window (e.g. 160x120 -> 240x180)
 *        done during the RGB888 -> RGB565 conversion.
 */
void st7789_draw_rgb888_scaled(int dst_x, int dst_y, int dst_w, int dst_h,
                               int src_w, int src_h, const uint8_t *rgb888_data);

/**
 * @brief Same as st7789_draw_rgb888_scaled() for a native-endian RGB565 source
 *        (e.g. an ESR_FORMAT_RGB565 framebuffer): only a byte swap per pixel,
 *        no colour conversion. Pixels match the RGB888 path exactly.
 */
void st7789_draw_rgb565_scaled(int dst_x, int dst_y, int dst_w, int dst_h,
                               int src_w, int src_h, const uint16_t *rgb565_data);

/**
 * @brief Block until all queued asynchronous display transfers have completed.
 */
void st7789_wait_idle(void);

#ifdef __cplusplus
}
#endif
