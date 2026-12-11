#include "st7789.h"
#include <stdio.h>
#include <string.h>
#include <stdbool.h>
#include <stdlib.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "driver/spi_master.h"
#include "driver/gpio.h"
#include "esp_log.h"
#include "esp_heap_caps.h"

static const char *TAG = "ST7789";

static spi_device_handle_t s_spi = NULL;
static int s_rotation = 0;

// MADCTL bits: MY (row order), MX (column order), MV (row/column exchange).
// The panel is a full 240x320 ST7789, so no RAM offsets are needed.
#define MADCTL_MY 0x80
#define MADCTL_MX 0x40
#define MADCTL_MV 0x20
static const uint8_t s_madctl[4] = {
    0x00,                   // 0:   portrait
    MADCTL_MX | MADCTL_MV,  // 90:  landscape
    MADCTL_MX | MADCTL_MY,  // 180: portrait, upside down
    MADCTL_MY | MADCTL_MV,  // 270: landscape, other way
};

// ---------------------------------------------------------------------------
// Async frame presentation state
//
// The CPU converts the RGB888 render target into a persistent RGB565 DMA
// buffer, then queues the pixel data with spi_device_queue_trans() and
// returns immediately. The GDMA engine streams the frame to the panel in the
// background while the CPU renders the next frame.
//
// Two RGB565 "front" buffers are used in ping-pong fashion when memory allows,
// so the conversion of frame N+1 also overlaps the transfer of frame N. If the
// second buffer cannot be allocated, a single buffer is used and the CPU waits
// for the previous transfer before overwriting it (still non-blocking for the
// whole render phase).
//
// A single SPI transaction on the ESP32-S3 is limited to 2^18 bits (32 KB),
// so each frame is split into several queued transactions of whole lines.
// ---------------------------------------------------------------------------
#define ST7789_MAX_TRANS_BYTES   32000
#define ST7789_MAX_FRAME_CHUNKS  12
#define ST7789_QUEUE_SIZE        (ST7789_MAX_FRAME_CHUNKS + 2)

static uint16_t *s_front_buf[2] = {NULL, NULL};
static int s_front_count = 0;          // 1 or 2 buffers allocated
static size_t s_front_cap_px = 0;      // capacity of each buffer in pixels
static int s_front_idx = 0;            // buffer to write the next frame into
static spi_transaction_t s_frame_trans[ST7789_MAX_FRAME_CHUNKS];
static int s_pending = 0;              // queued transactions not yet reaped

// Scaling lookup table (destination column -> source column)
static uint16_t *s_xmap = NULL;
static int s_xmap_dst_w = 0;
static int s_xmap_src_w = 0;

void st7789_wait_idle(void)
{
    while (s_pending > 0) {
        spi_transaction_t *done = NULL;
        esp_err_t ret = spi_device_get_trans_result(s_spi, &done, portMAX_DELAY);
        if (ret != ESP_OK) {
            ESP_LOGE(TAG, "spi_device_get_trans_result failed: %s", esp_err_to_name(ret));
            s_pending = 0;
            return;
        }
        s_pending--;
    }
}

static void lcd_cmd(uint8_t cmd)
{
    st7789_wait_idle(); // polling transfers are illegal while queued DMA is pending
    gpio_set_level((gpio_num_t)ST7789_PIN_DC, 0);
    spi_transaction_t t = {
        .length = 8,
        .tx_buffer = &cmd,
    };
    spi_device_polling_transmit(s_spi, &t);
}

static void lcd_data(const uint8_t *data, size_t len)
{
    if (len == 0) return;
    st7789_wait_idle();
    gpio_set_level((gpio_num_t)ST7789_PIN_DC, 1);
    spi_transaction_t t = {
        .length = len * 8,
        .tx_buffer = data,
    };
    spi_device_polling_transmit(s_spi, &t);
}

static void lcd_byte(uint8_t b)
{
    lcd_data(&b, 1);
}

static void lcd_set_window(uint16_t x0, uint16_t y0, uint16_t x1, uint16_t y1)
{
    uint8_t d[4];

    lcd_cmd(0x2A); // CASET
    d[0] = (x0 >> 8) & 0xFF;
    d[1] = x0 & 0xFF;
    d[2] = (x1 >> 8) & 0xFF;
    d[3] = x1 & 0xFF;
    lcd_data(d, 4);

    lcd_cmd(0x2B); // RASET
    d[0] = (y0 >> 8) & 0xFF;
    d[1] = y0 & 0xFF;
    d[2] = (y1 >> 8) & 0xFF;
    d[3] = y1 & 0xFF;
    lcd_data(d, 4);

    lcd_cmd(0x2C); // RAMWR
}

esp_err_t st7789_init(void)
{
    ESP_LOGI(TAG, "Initializing ST7789 SPI on MOSI:%d SCLK:%d CS:%d DC:%d RST:%d",
             ST7789_PIN_MOSI, ST7789_PIN_SCLK, ST7789_PIN_CS, ST7789_PIN_DC, ST7789_PIN_RST);

    // 1. Configure DC and RST GPIOs
    gpio_config_t io_conf = {
        .pin_bit_mask = (1ULL << ST7789_PIN_DC) | (1ULL << ST7789_PIN_RST),
        .mode = GPIO_MODE_OUTPUT,
        .pull_up_en = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    gpio_config(&io_conf);

    // 2. Hardware reset
    gpio_set_level((gpio_num_t)ST7789_PIN_RST, 0);
    vTaskDelay(pdMS_TO_TICKS(50));
    gpio_set_level((gpio_num_t)ST7789_PIN_RST, 1);
    vTaskDelay(pdMS_TO_TICKS(50));

    // 3. Configure SPI Bus
    spi_bus_config_t buscfg = {
        .mosi_io_num = ST7789_PIN_MOSI,
        .miso_io_num = -1,
        .sclk_io_num = ST7789_PIN_SCLK,
        .quadwp_io_num = -1,
        .quadhd_io_num = -1,
        .max_transfer_sz = ST7789_MAX_TRANS_BYTES,
    };

    esp_err_t ret = spi_bus_initialize(SPI2_HOST, &buscfg, SPI_DMA_CH_AUTO);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "spi_bus_initialize failed: %s", esp_err_to_name(ret));
        return ret;
    }

    // 4. Attach ST7789 SPI Device
    spi_device_interface_config_t devcfg = {
        .clock_speed_hz = ST7789_SPI_CLOCK_HZ,
        .mode = 0, // SPI mode 0
        .spics_io_num = ST7789_PIN_CS,
        .queue_size = ST7789_QUEUE_SIZE,
    };

    ret = spi_bus_add_device(SPI2_HOST, &devcfg, &s_spi);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "spi_bus_add_device failed: %s", esp_err_to_name(ret));
        return ret;
    }

    // 5. ST7789 Initialization Sequence
    lcd_cmd(0x01); // Software Reset
    vTaskDelay(pdMS_TO_TICKS(150));

    lcd_cmd(0x11); // Sleep Out
    vTaskDelay(pdMS_TO_TICKS(120));

    lcd_cmd(0x3A); // Interface Pixel Format: 16-bit/pixel (RGB565)
    lcd_byte(0x55);

    s_rotation = 0;
    lcd_cmd(0x36); // Memory Data Access Control (MADCTL)
    lcd_byte(s_madctl[0]); // Default portrait RGB order

    lcd_cmd(0x21); // Display Inversion ON (required on most ST7789 panels)
    vTaskDelay(pdMS_TO_TICKS(10));

    lcd_cmd(0x13); // Normal Display Mode On
    vTaskDelay(pdMS_TO_TICKS(10));

    lcd_cmd(0x29); // Display On
    vTaskDelay(pdMS_TO_TICKS(50));

    ESP_LOGI(TAG, "ST7789 initialized successfully (%dx%d)", ST7789_WIDTH, ST7789_HEIGHT);
    return ESP_OK;
}

void st7789_set_rotation(int rotation)
{
    rotation &= 3;
    if (!s_spi) {
        s_rotation = rotation;
        return;
    }
    st7789_wait_idle(); // never change orientation under an in-flight frame
    lcd_cmd(0x36);      // MADCTL
    lcd_byte(s_madctl[rotation]);
    s_rotation = rotation;
    ESP_LOGI(TAG, "Rotation %d deg -> %dx%d", rotation * 90, st7789_width(), st7789_height());
}

int st7789_get_rotation(void) { return s_rotation; }
int st7789_width(void)  { return (s_rotation & 1) ? ST7789_HEIGHT : ST7789_WIDTH; }
int st7789_height(void) { return (s_rotation & 1) ? ST7789_WIDTH : ST7789_HEIGHT; }

void st7789_fill_color(uint16_t rgb565)
{
    if (!s_spi) return;

    // Swap bytes for SPI big-endian transmission
    uint16_t color_be = (rgb565 >> 8) | (rgb565 << 8);

    const int w = st7789_width();
    const int h = st7789_height();
    const int chunk_lines = 16;
    size_t chunk_pixels = (size_t)w * chunk_lines;
    uint16_t *buf = heap_caps_malloc(chunk_pixels * sizeof(uint16_t), MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL);
    if (!buf) {
        ESP_LOGE(TAG, "Failed to allocate DMA chunk buffer");
        return;
    }

    for (size_t i = 0; i < chunk_pixels; ++i) {
        buf[i] = color_be;
    }

    st7789_wait_idle(); // don't move the window under an in-flight async frame
    lcd_set_window(0, 0, w - 1, h - 1);

    for (int y = 0; y < h; y += chunk_lines) {
        int lines = (y + chunk_lines <= h) ? chunk_lines : (h - y);
        lcd_data((const uint8_t *)buf, (size_t)w * lines * sizeof(uint16_t));
    }

    free(buf);
}

void st7789_draw_bitmap(uint16_t x, uint16_t y, uint16_t w, uint16_t h, const uint16_t *data)
{
    if (!s_spi || !data || w == 0 || h == 0) return;

    lcd_set_window(x, y, x + w - 1, y + h - 1);

    // Allocate DMA-capable chunk buffer (16 lines at a time)
    const int chunk_lines = 16;
    size_t chunk_pixels = w * chunk_lines;
    uint16_t *dma_buf = heap_caps_malloc(chunk_pixels * sizeof(uint16_t), MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL);
    if (!dma_buf) {
        ESP_LOGE(TAG, "Failed to allocate DMA buffer for draw_bitmap");
        return;
    }

    size_t total_pixels = (size_t)w * h;
    size_t pixels_sent = 0;

    while (pixels_sent < total_pixels) {
        size_t to_send = (total_pixels - pixels_sent < chunk_pixels) ? (total_pixels - pixels_sent) : chunk_pixels;
        // Copy chunk into SRAM DMA buffer (allows data to reside in Flash / RODATA)
        memcpy(dma_buf, data + pixels_sent, to_send * sizeof(uint16_t));
        lcd_data((const uint8_t *)dma_buf, to_send * sizeof(uint16_t));
        pixels_sent += to_send;
    }

    free(dma_buf);
}

static bool ensure_front_buffers(size_t pixels)
{
    if (s_front_count > 0 && s_front_cap_px >= pixels) return true;

    st7789_wait_idle();
    for (int i = 0; i < 2; ++i) {
        if (s_front_buf[i]) heap_caps_free(s_front_buf[i]);
        s_front_buf[i] = NULL;
    }
    s_front_count = 0;
    s_front_cap_px = 0;
    s_front_idx = 0;

    const size_t bytes = pixels * sizeof(uint16_t);
    for (int i = 0; i < 2; ++i) {
        s_front_buf[i] = (uint16_t *)heap_caps_malloc(bytes, MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL);
        if (!s_front_buf[i]) break;
        s_front_count++;
    }

    if (s_front_count == 0) {
        ESP_LOGE(TAG, "Failed to allocate %u-byte DMA front buffer", (unsigned)bytes);
        return false;
    }
    s_front_cap_px = pixels;
    ESP_LOGI(TAG, "Async present: %d x %u-byte DMA front buffer(s) in internal SRAM (%s), SPI %d MHz",
             s_front_count, (unsigned)bytes, s_front_count == 2 ? "ping-pong" : "single",
             ST7789_SPI_CLOCK_HZ / 1000000);
    if (s_front_count < 2) {
        // Not an error: presenting still works, but the RGB565 conversion of the
        // next frame can no longer overlap the DMA transfer of the current one.
        ESP_LOGW(TAG, "Double buffering disabled: second %u-byte DMA buffer does not fit "
                      "(largest free internal DMA block: %u bytes). Free internal SRAM or "
                      "lower the output resolution to enable ping-pong.",
                 (unsigned)bytes,
                 (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL));
    }
    return true;
}

static bool ensure_xmap(int dst_w, int src_w)
{
    if (s_xmap && s_xmap_dst_w == dst_w && s_xmap_src_w == src_w) return true;

    if (s_xmap) free(s_xmap);
    s_xmap = (uint16_t *)malloc((size_t)dst_w * sizeof(uint16_t));
    if (!s_xmap) {
        s_xmap_dst_w = s_xmap_src_w = 0;
        return false;
    }
    for (int x = 0; x < dst_w; ++x) {
        s_xmap[x] = (uint16_t)(((uint32_t)x * (uint32_t)src_w) / (uint32_t)dst_w);
    }
    s_xmap_dst_w = dst_w;
    s_xmap_src_w = src_w;
    return true;
}

static inline uint16_t rgb888_to_565_be(const uint8_t *p)
{
    uint16_t c = (uint16_t)(((p[0] & 0xF8) << 8) | ((p[1] & 0xFC) << 3) | (p[2] >> 3));
    return (uint16_t)((c >> 8) | (c << 8)); // byte-swap for big-endian SPI
}

void st7789_draw_rgb888_scaled(int dst_x, int dst_y, int dst_w, int dst_h,
                               int src_w, int src_h, const uint8_t *rgb888_data)
{
    if (!s_spi || !rgb888_data || dst_w <= 0 || dst_h <= 0 || src_w <= 0 || src_h <= 0) return;

    const size_t frame_px = (size_t)dst_w * dst_h;
    if (!ensure_front_buffers(frame_px)) return;

    const bool scaled = (dst_w != src_w) || (dst_h != src_h);
    if (scaled && !ensure_xmap(dst_w, src_w)) {
        ESP_LOGE(TAG, "Failed to allocate scaling table");
        return;
    }

    // With a single front buffer we must wait until DMA has finished reading it.
    // With ping-pong buffers the in-flight transfer reads the *other* buffer.
    if (s_front_count < 2) st7789_wait_idle();

    // 1. Convert RGB888 -> RGB565 (optionally nearest-neighbour upscale)
    uint16_t *dst = s_front_buf[s_front_idx];
    if (!scaled) {
        const uint8_t *src = rgb888_data;
        for (size_t i = 0; i < frame_px; ++i, src += 3) {
            dst[i] = rgb888_to_565_be(src);
        }
    } else {
        int prev_sy = -1;
        for (int y = 0; y < dst_h; ++y) {
            uint16_t *dst_row = dst + (size_t)y * dst_w;
            const int sy = (int)(((uint32_t)y * (uint32_t)src_h) / (uint32_t)dst_h);
            if (sy == prev_sy) {
                // Duplicate line: reuse the row converted just above
                memcpy(dst_row, dst_row - dst_w, (size_t)dst_w * sizeof(uint16_t));
                continue;
            }
            const uint8_t *src_row = rgb888_data + (size_t)sy * src_w * 3;
            for (int x = 0; x < dst_w; ++x) {
                dst_row[x] = rgb888_to_565_be(src_row + s_xmap[x] * 3);
            }
            prev_sy = sy;
        }
    }

    // 2. Previous frame must be fully on the wire before we change the LCD window
    st7789_wait_idle();

    // 3. Set LCD window (short polling command transfers)
    lcd_set_window(dst_x, dst_y, dst_x + dst_w - 1, dst_y + dst_h - 1);

    // 4. Fire-and-forget: queue the frame as whole-line DMA chunks
    int lines_per_chunk = ST7789_MAX_TRANS_BYTES / (dst_w * (int)sizeof(uint16_t));
    if (lines_per_chunk < 1) lines_per_chunk = 1;
    const int min_lines = (dst_h + ST7789_MAX_FRAME_CHUNKS - 1) / ST7789_MAX_FRAME_CHUNKS;
    if (lines_per_chunk < min_lines) {
        ESP_LOGE(TAG, "Frame %dx%d too large for async present", dst_w, dst_h);
        return;
    }

    gpio_set_level((gpio_num_t)ST7789_PIN_DC, 1); // pixel data
    int chunk = 0;
    for (int row = 0; row < dst_h; row += lines_per_chunk, ++chunk) {
        const int lines = (row + lines_per_chunk <= dst_h) ? lines_per_chunk : (dst_h - row);
        spi_transaction_t *t = &s_frame_trans[chunk];
        memset(t, 0, sizeof(*t));
        t->length = (size_t)dst_w * lines * sizeof(uint16_t) * 8;
        t->tx_buffer = dst + (size_t)row * dst_w;

        esp_err_t ret = spi_device_queue_trans(s_spi, t, portMAX_DELAY);
        if (ret != ESP_OK) {
            ESP_LOGE(TAG, "spi_device_queue_trans failed: %s", esp_err_to_name(ret));
            break;
        }
        s_pending++;
    }

    if (s_front_count == 2) s_front_idx ^= 1;
}

void st7789_draw_rgb888_buffer(int dst_x, int dst_y, int w, int h, const uint8_t *rgb888_data)
{
    st7789_draw_rgb888_scaled(dst_x, dst_y, w, h, w, h, rgb888_data);
}
