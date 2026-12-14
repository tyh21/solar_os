/*
 * ST7703 MIPI-DSI panel driver (5.5" 720x1280) for ESP32-P4.
 *
 * Ported from the 慧勤智远 board support package (components/BSP/LCD
 * mipi_lcd.c / mipilcd_ex.h) into the SolarOS driver model: the panel is
 * brought up over DBI (command) and DPI (pixel) interfaces and refreshed in
 * video mode from a PSRAM RGB565 frame buffer.
 */
#include "st7703_dsi.h"

#include <string.h>

#include "driver/gpio.h"
#include "esp_cache.h"
#include "esp_check.h"
#include "esp_heap_caps.h"
#include "esp_ldo_regulator.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static const char *TAG = "st7703_dsi";

/* Panel commands used around the power-on sequence. */
#define ST7703_CMD_MADCTL   0x36
#define ST7703_CMD_COLMOD   0x3A
#define ST7703_CMD_SWRESET  0x01
#define ST7703_CMD_SLPIN    0x10
#define ST7703_CMD_SLPOUT   0x11
#define ST7703_CMD_DISPOFF  0x28
#define ST7703_CMD_DISPON   0x29

#define ST7703_RGB565_BLACK 0x0000
#define ST7703_RGB565_WHITE 0xFFFF

typedef struct {
    int cmd;
    const void *data;
    size_t data_bytes;
} st7703_cmd_t;

/* 5.5" 720P ST7703 power-on sequence (慧勤智远 mipilcd_ex.h). */
static const st7703_cmd_t st7703_init_cmds[] = {
    {0xB9, (uint8_t[]){0xF1, 0x12, 0x83}, 3},
    {0xB1, (uint8_t[]){0x00, 0x00, 0x00, 0xDA, 0x80}, 5},
    {0xB2, (uint8_t[]){0xC8, 0x02, 0xF0}, 3},
    {0xB3, (uint8_t[]){0x10, 0x10, 0x28, 0x28, 0x03, 0xFF, 0x00, 0x00, 0x00, 0x00}, 10},
    {0xB4, (uint8_t[]){0x80}, 1},
    {0xB5, (uint8_t[]){0x0A, 0x0A}, 2},
    {0xB6, (uint8_t[]){0xA3, 0xA3}, 2},
    {0xB8, (uint8_t[]){0x26, 0x22, 0xF0, 0x13}, 4},
    {0xBA, (uint8_t[]){0x31, 0x81, 0x05, 0xF9, 0x0E, 0x0E, 0x20, 0x00, 0x00, 0x00,
                        0x00, 0x00, 0x00, 0x00, 0x44, 0x25, 0x00, 0x90, 0x0A, 0x00,
                        0x00, 0x01, 0x4F, 0x01, 0x00, 0x00, 0x37}, 27},
    {0xBC, (uint8_t[]){0x47}, 1},
    {0xBF, (uint8_t[]){0x02, 0x11, 0x00}, 3},
    {0xC0, (uint8_t[]){0x73, 0x73, 0x50, 0x50, 0x00, 0x00, 0x12, 0x70, 0x00}, 9},
    {0xC1, (uint8_t[]){0x54, 0xC0, 0x32, 0x32, 0x77, 0xF1, 0xFF, 0xFF, 0xCC, 0xCC, 0x77, 0x77}, 12},
    {0xC6, (uint8_t[]){0x82, 0x00, 0xBF, 0xFF, 0x00, 0xFF}, 6},
    {0xC7, (uint8_t[]){0xB8, 0x00, 0x0A, 0x00, 0x00, 0x02}, 6},
    {0xC8, (uint8_t[]){0x10, 0x40, 0x1E, 0x02}, 4},
    {0xCC, (uint8_t[]){0x0B}, 1},
    {0xE0, (uint8_t[]){0x00, 0x0C, 0x0F, 0x3F, 0x3F, 0x3F, 0x3F, 0x42, 0x05, 0x0B,
                        0x0B, 0x0D, 0x0E, 0x0C, 0x0F, 0x17, 0x1F, 0x00, 0x0C, 0x0F,
                        0x3F, 0x3F, 0x3F, 0x3F, 0x42, 0x05, 0x0B, 0x0B, 0x0D, 0x0E,
                        0x0C, 0x0F, 0x17, 0x1F}, 34},
    {0xE3, (uint8_t[]){0x07, 0x07, 0x0B, 0x0B, 0x0B, 0x0B, 0x00, 0x00, 0x00, 0x00,
                        0xFF, 0x00, 0xC0, 0x10}, 14},
    {0xE9, (uint8_t[]){0xC8, 0x10, 0x03, 0x05, 0x01, 0x80, 0x81, 0x12, 0x31, 0x23,
                        0x37, 0x81, 0x80, 0x81, 0x37, 0x00, 0x00, 0x81, 0x00, 0x00,
                        0x00, 0x00, 0x00, 0x81, 0x00, 0x00, 0x00, 0x00, 0xF8, 0xBA,
                        0x02, 0x46, 0x08, 0x88, 0x88, 0x84, 0x88, 0x88, 0x88, 0xF8,
                        0xBA, 0x13, 0x57, 0x18, 0x88, 0x88, 0x85, 0x88, 0x88, 0x88,
                        0x00, 0x00, 0x00, 0x00, 0x00, 0x00}, 56},
    {0xEA, (uint8_t[]){0x96, 0x12, 0x01, 0x01, 0x00, 0x3C, 0x00, 0x00, 0x00, 0x00,
                        0x00, 0x00, 0x8F, 0xAB, 0x75, 0x31, 0x58, 0x88, 0x88, 0x81,
                        0x88, 0x88, 0x88, 0x8F, 0xAB, 0x64, 0x20, 0x48, 0x88, 0x88,
                        0x80, 0x88, 0x88, 0x88, 0x23, 0x00, 0x00, 0x00, 0x6B, 0x00,
                        0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
                        0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x30, 0x80, 0x81, 0x00,
                        0x00, 0x00, 0x00, 0x00, 0x00}, 67},
    {0xEF, (uint8_t[]){0xFF, 0xFF, 0x01}, 3},
    {0x11, (uint8_t[]){}, 0},              /* sleep out   */
    {0xFF, (uint8_t[]){0x00}, 0},          /* delay 250ms */
    {0x29, (uint8_t[]){}, 0},              /* display on  */
    {0xFF, (uint8_t[]){0x01}, 0},          /* delay 50ms  */
};

static const u8x8_display_info_t st7703_display_info_template = {
    .chip_enable_level = 0,
    .chip_disable_level = 1,
    .post_chip_enable_wait_ns = 0,
    .pre_chip_disable_wait_ns = 0,
    .reset_pulse_width_ms = 20,
    .post_reset_wait_ms = 120,
    .sda_setup_time_ns = 0,
    .sck_pulse_width_ns = 0,
    .sck_clock_hz = 40000000,
    .spi_mode = 0,
    .i2c_bus_clock_100kHz = 4,
    .data_setup_time_ns = 0,
    .write_pulse_width_ns = 0,
    .tile_width = 0,
    .tile_height = 0,
    .default_x_offset = 0,
    .flipmode_x_offset = 0,
    .pixel_width = 0,
    .pixel_height = 0,
};

/* The u8g2 text shell talks to the panel through this single global handle,
 * mirroring the approach used by the other SolarOS display drivers. */
static st7703_dsi_t *active_device;

/* IRAM_ATTR: the DPI panel invokes this from the VSYNC / DMA-trans-done ISR.
 * It sets refresh_done so the flush path knows the current frame buffer has
 * been fully streamed to the panel and can be safely overwritten. This mirrors
 * the 慧勤智远 BSP (lcd_panel_refresh_done_callback in lcd.c), which uses a
 * plain volatile flag rather than a semaphore — a semaphore can lose an edge
 * when the DMA/VSYNC races with the draw path, causing the "2/3 of one page,
 * 1/3 of the next" tearing we saw. */
static IRAM_ATTR bool st7703_dpi_refresh_done_cb(esp_lcd_panel_handle_t panel,
                                                 esp_lcd_dpi_panel_event_data_t *edata,
                                                 void *user_ctx)
{
    (void)panel;
    (void)edata;
    st7703_dsi_t *dev = (st7703_dsi_t *)user_ctx;
    if (dev != NULL) {
        dev->refresh_count++;
        dev->refresh_done_flag = 1;
    }
    return false;
}

static bool gpio_valid(int pin)
{
    return pin >= 0 && pin < (int)GPIO_NUM_MAX;
}

static uint16_t rgb888_to_rgb565(uint32_t rgb888)
{
    /* RGB888 (0xRRGGBB) -> RGB565 (RRRRR GGGGGG BBBBB). */
    return (uint16_t)((((rgb888 >> 19) & 0x1FU) << 11) |
                      (((rgb888 >> 10) & 0x3FU) << 5) |
                      ((rgb888 >> 3) & 0x1FU));
}

static esp_err_t st7703_tx_param(esp_lcd_panel_io_handle_t io, int cmd,
                                 const void *data, size_t len)
{
    return esp_lcd_panel_io_tx_param(io, cmd, data, len);
}

static esp_err_t st7703_run_init_cmds(esp_lcd_panel_io_handle_t io)
{
    for (size_t i = 0; i < sizeof(st7703_init_cmds) / sizeof(st7703_init_cmds[0]); i++) {
        const st7703_cmd_t *entry = &st7703_init_cmds[i];

        if (entry->cmd == 0x11) {
            ESP_RETURN_ON_ERROR(st7703_tx_param(io, entry->cmd, NULL, 0), TAG,
                                "sleep out failed");
            vTaskDelay(pdMS_TO_TICKS(250));
        } else if (entry->cmd == 0x29) {
            ESP_RETURN_ON_ERROR(st7703_tx_param(io, entry->cmd, NULL, 0), TAG,
                                "display on failed");
            vTaskDelay(pdMS_TO_TICKS(50));
        } else if (entry->cmd == 0xFF) {
            /* 0xFF entries in the table are delay markers, not panel commands. */
            const uint8_t *delay = (const uint8_t *)entry->data;
            if (delay != NULL) {
                if (delay[0] == 0x00) {
                    vTaskDelay(pdMS_TO_TICKS(250));
                } else if (delay[0] == 0x01) {
                    vTaskDelay(pdMS_TO_TICKS(50));
                }
            }
        } else {
            ESP_RETURN_ON_ERROR(st7703_tx_param(io, entry->cmd, entry->data,
                                                entry->data_bytes),
                                TAG, "init cmd 0x%02X failed", entry->cmd);
        }
    }
    return ESP_OK;
}

/* ---- u8g2 (text shell) plumbing ------------------------------------- */

/* Correct vertical_top_lsb low-level hvline for this driver. u8g2's speed
 * optimized u8g2_ll_hvline_vertical_top_lsb has a bug in its dir=1 (vertical
 * line) branch: after completing an 8-pixel column it advances the pointer by
 * pixel_buf_width (= tile_width*8) instead of tile_width. That corrupts every
 * vertical line longer than 8 pixels. In R1 rotation the logical horizontal
 * lines (DrawBox fills, glyph scanlines) become vertical lines, so long fills
 * and frame edges land in the wrong buffer rows (text glyphs are short enough
 * to survive). We therefore implement the correct per-pixel version here,
 * mirroring u8g2's non-optimized u8g2_draw_pixel_vertical_top_lsb. */
static void st7703_ll_hvline_vertical_top_lsb(u8g2_t *u8g2, u8g2_uint_t x,
                                              u8g2_uint_t y, u8g2_uint_t len,
                                              uint8_t dir)
{
    const u8x8_t *u8x8 = u8g2_GetU8x8(u8g2);
    const uint8_t tile_width = u8x8->display_info->tile_width;
    uint8_t *buf = u8g2->tile_buf_ptr;

    if (dir == 0) {
        while (len != 0) {
            uint8_t bit_pos = (uint8_t)(y & 7U);
            uint8_t mask = (uint8_t)(1U << bit_pos);
            uint8_t *ptr = buf + (size_t)((y & ~7U) * tile_width) + x;
            if (u8g2->draw_color <= 1) {
                *ptr |= mask;
            }
            if (u8g2->draw_color != 1) {
                *ptr ^= mask;
            }
            x++;
            len--;
        }
    } else {
        while (len != 0) {
            uint8_t bit_pos = (uint8_t)(y & 7U);
            uint8_t mask = (uint8_t)(1U << bit_pos);
            uint8_t *ptr = buf + (size_t)((y & ~7U) * tile_width) + x;
            if (u8g2->draw_color <= 1) {
                *ptr |= mask;
            }
            if (u8g2->draw_color != 1) {
                *ptr ^= mask;
            }
            y++;
            len--;
        }
    }
}

static void st7703_write_pixel(st7703_dsi_t *dev, int x, int y, uint16_t color)
{
    if (x < 0 || y < 0 || x >= dev->width || y >= dev->height) {
        return;
    }
    uint16_t *fb = dev->compose_buffer;
    if (fb == NULL) {
        return;
    }
    fb[(size_t)y * (size_t)dev->width + (size_t)x] = color;
}

/* u8g2 tile layout for u8g2_ll_hvline_vertical_top_lsb: each byte holds one
 * column of eight pixels, bit 0 being the topmost row. */
static esp_err_t st7703_flush_framebuffer(st7703_dsi_t *dev)
{
    /* Compose into an independent buffer and copy into the DMA-scanned frame
     * buffer via the do_copy path. The do_copy path does a CPU memcpy into
     * fbs[cur_fb_index] and does NOT touch cur_fb_index, so the DMA keeps
     * scanning buffer 0 continuously and never switches mid-frame. This
     * eliminates the fast-path cur_fb_index switch that produced the
     * "top 2/3 one frame, bottom 1/3 another frame" tearing. */
    uint16_t *compose = dev->compose_buffer;
    if (compose == NULL) {
        return ESP_ERR_INVALID_STATE;
    }


    esp_err_t err = esp_lcd_panel_draw_bitmap(dev->dpi_panel, 0, 0,
                                              dev->width, dev->height, compose);
    if (err != ESP_OK) {
        return err;
    }

    /* draw_bitmap on a DPI panel with a copy buffer performs the CPU copy into
     * the DMA-scanned frame buffer synchronously, then returns. The compose
     * buffer is independent, so it can be reused immediately; waiting for the
     * VSYNC callback here only added latency (and timed out on this panel). */
    return ESP_OK;
}

static esp_err_t st7703_draw_tile(st7703_dsi_t *dev, const u8x8_tile_t *tile)
{
    if (dev == NULL || tile == NULL || tile->tile_ptr == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    if (tile->x_pos >= dev->tile_width || tile->y_pos >= dev->tile_height) {
        return ESP_OK;
    }

    uint8_t count = tile->cnt;
    if (tile->x_pos + count > dev->tile_width) {
        count = (uint8_t)(dev->tile_width - tile->x_pos);
    }
    if (count == 0U) {
        return ESP_OK;
    }

    /* u8g2 submits a full tile row: x_pos is the starting tile column, cnt is
     * the number of tiles, and tile_ptr points at a contiguous run of
     * cnt*8 bytes (8 bytes = 8 columns per tile, one bit per pixel stacked
     * vertically, bit 0 = topmost row). The R1 rotation callback has already
     * folded the logical landscape coordinates into the native portrait tile
     * buffer, so we blit the bytes straight to the native frame buffer —
     * exactly like tft_ili9341's axs_compose_tile.
     *
     * Polarity: bit=1 is BACKGROUND, bit=0 is FOREGROUND. We write BOTH
     * colours per pixel (not just foreground), so every tile row fully
     * refreshes its band of the frame buffer and no stale content from a
     * previous frame can linger. This mirrors axs_compose_tile, which calls
     * expand(..., fg, bg, 8) for every row and is the proven-correct path. */
    const int base_x = (int)tile->x_pos * 8; /* native column of first tile */
    const int base_y = (int)tile->y_pos * 8; /* native row of the band      */


    uint16_t *fb = dev->compose_buffer;
    if (fb == NULL) {
        return ESP_ERR_INVALID_STATE;
    }

    for (uint8_t t = 0; t < count; t++) {
        for (uint8_t c = 0; c < 8; c++) {
            const uint8_t column_bits = tile->tile_ptr[(size_t)t * 8U + c];
            const int x = base_x + (int)t * 8 + (int)c;
            for (int r = 0; r < 8; r++) {
                const int y = base_y + r;
                if (x < 0 || y < 0 || x >= dev->width || y >= dev->height) {
                    continue;
                }
                const uint16_t color = ((column_bits & (1U << r)) != 0U)
                                           ? dev->background_rgb565
                                           : dev->foreground_rgb565;
                fb[(size_t)y * (size_t)dev->width + (size_t)x] = color;
            }
        }
    }

    return ESP_OK;
}

static uint8_t st7703_u8x8_display_cb(u8x8_t *u8x8, uint8_t message,
                                       uint8_t arg_int, void *arg_ptr)
{
    st7703_dsi_t *dev = active_device;

    if (dev == NULL) {
        return 0;
    }

    switch (message) {
    case U8X8_MSG_DISPLAY_SETUP_MEMORY:
        u8x8_d_helper_display_setup_memory(u8x8, &dev->display_info);
        return 1;
    case U8X8_MSG_DISPLAY_INIT:
        return 1;
    case U8X8_MSG_DISPLAY_SET_POWER_SAVE:
        (void)st7703_dsi_set_backlight(dev, arg_int == 0 ? dev->backlight_percent : 0);
        return 1;
    case U8X8_MSG_DISPLAY_DRAW_TILE:
        return st7703_draw_tile(dev, (const u8x8_tile_t *)arg_ptr) == ESP_OK ? 1 : 0;
    case U8X8_MSG_DISPLAY_REFRESH:
        (void)st7703_flush_framebuffer(dev);
        return 1;
    default:
        return 0;
    }
}

static uint8_t st7703_u8x8_byte_cb(u8x8_t *u8x8, uint8_t message,
                                    uint8_t arg_int, void *arg_ptr)
{
    (void)u8x8;
    (void)message;
    (void)arg_int;
    (void)arg_ptr;
    return 1;
}

u8g2_t *st7703_dsi_get_u8g2(st7703_dsi_t *dev)
{
    return (dev != NULL) ? &dev->u8g2 : NULL;
}

/* ---- panel bring-up -------------------------------------------------- */


esp_err_t st7703_dsi_init(st7703_dsi_t *dev, const st7703_dsi_config_t *config)
{
    if (dev == NULL || config == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    memset(dev, 0, sizeof(*dev));
    dev->width = config->width;
    dev->height = config->height;
    dev->rotation = config->rotation;
    dev->backlight_gpio = config->backlight_gpio;
    dev->backlight_active_level = config->backlight_active_level;
    dev->backlight_percent = 100;
    dev->foreground_rgb565 = ST7703_RGB565_BLACK;
    dev->background_rgb565 = ST7703_RGB565_WHITE;

    /* The MIPI DPHY needs its own rail before the panel is powered up. */
    if (config->ldo_channel >= 0) {
        esp_ldo_channel_handle_t ldo = NULL;
        esp_ldo_channel_config_t ldo_config = {
            .chan_id = config->ldo_channel,
            .voltage_mv = config->ldo_voltage_mv,
        };
        ESP_RETURN_ON_ERROR(esp_ldo_acquire_channel(&ldo_config, &ldo), TAG,
                            "failed to enable MIPI DPHY LDO");
    }

    /* Keep the backlight off until the panel is configured. */
    if (gpio_valid(config->backlight_gpio)) {
        gpio_config_t bl_cfg = {
            .pin_bit_mask = 1ULL << (unsigned)config->backlight_gpio,
            .mode = GPIO_MODE_OUTPUT,
        };
        ESP_ERROR_CHECK(gpio_config(&bl_cfg));
        gpio_set_level(config->backlight_gpio,
                       config->backlight_active_level ? 0 : 1);
    }

    /* The panel is powered through a dedicated enable line. It must be on
     * before the DSI link comes up, otherwise the host stalls while waiting
     * for the command FIFO to drain. */
    if (gpio_valid(config->power_gpio)) {
        gpio_config_t pwr_cfg = {
            .pin_bit_mask = 1ULL << (unsigned)config->power_gpio,
            .mode = GPIO_MODE_OUTPUT,
        };
        ESP_ERROR_CHECK(gpio_config(&pwr_cfg));
        gpio_set_level(config->power_gpio, config->power_active_level ? 1 : 0);
        vTaskDelay(pdMS_TO_TICKS(20));
    }

    esp_lcd_dsi_bus_config_t bus_config = {
        .bus_id = 0,
        .num_data_lanes = config->num_data_lanes,
        .phy_clk_src = MIPI_DSI_PHY_PLLREF_CLK_SRC_DEFAULT,
        .lane_bit_rate_mbps = config->lane_bit_rate_mbps,
    };
    ESP_RETURN_ON_ERROR(esp_lcd_new_dsi_bus(&bus_config, &dev->bus), TAG,
                        "failed to create DSI bus");

    esp_lcd_dbi_io_config_t dbi_config = {
        .virtual_channel = 0,
        .lcd_cmd_bits = 8,
        .lcd_param_bits = 8,
    };
    ESP_RETURN_ON_ERROR(esp_lcd_new_panel_io_dbi(dev->bus, &dbi_config, &dev->dbi_io),
                        TAG, "failed to create DBI IO");

    /* Hardware reset through the panel reset pin. */
    if (gpio_valid(config->reset_gpio)) {
        gpio_config_t rst_cfg = {
            .pin_bit_mask = 1ULL << (unsigned)config->reset_gpio,
            .mode = GPIO_MODE_OUTPUT,
        };
        ESP_ERROR_CHECK(gpio_config(&rst_cfg));
        gpio_set_level(config->reset_gpio, 0);
        vTaskDelay(pdMS_TO_TICKS(100));
        gpio_set_level(config->reset_gpio, 1);
        vTaskDelay(pdMS_TO_TICKS(100));
    } else {
        ESP_RETURN_ON_ERROR(st7703_tx_param(dev->dbi_io, ST7703_CMD_SWRESET, NULL, 0),
                            TAG, "software reset failed");
        vTaskDelay(pdMS_TO_TICKS(20));
    }

    ESP_RETURN_ON_ERROR(st7703_run_init_cmds(dev->dbi_io), TAG,
                        "panel init sequence failed");

    /* MADCTL stays at 0x00: the panel scans in its native portrait
     * orientation (720 columns x 1280 rows). Landscape is achieved purely in
     * software (see the logical->native pixel mapping below); the ST7703 does
     * not support swapping X/Y in video mode (per the 慧勤智远 BSP). */
    ESP_RETURN_ON_ERROR(st7703_tx_param(dev->dbi_io, ST7703_CMD_MADCTL,
                                        (uint8_t[]){0x00}, 1),
                        TAG, "MADCTL failed");
    ESP_RETURN_ON_ERROR(st7703_tx_param(dev->dbi_io, ST7703_CMD_COLMOD,
                                        (uint8_t[]){0x55}, 1),
                        TAG, "COLMOD failed");

    esp_lcd_dpi_panel_config_t dpi_config = {
        .virtual_channel = 0,
        .dpi_clk_src = MIPI_DSI_DPI_CLK_SRC_DEFAULT,
        .dpi_clock_freq_mhz = (float)config->dpi_clock_mhz,
        .in_color_format = LCD_COLOR_FMT_RGB565,
        .out_color_format = LCD_COLOR_FMT_RGB565,
        .num_fbs = 2,
        .video_timing = {
            /* Native 720x1280 timing from the 慧勤智远 BSP. */
            .h_size = (uint32_t)config->width,
            .v_size = (uint32_t)config->height,
            .hsync_back_porch = 52,
            .hsync_pulse_width = 8,
            .hsync_front_porch = 48,
            .vsync_back_porch = 15,
            .vsync_pulse_width = 5,
            .vsync_front_porch = 16,
        },
    };
    ESP_RETURN_ON_ERROR(esp_lcd_new_panel_dpi(dev->bus, &dpi_config, &dev->dpi_panel),
                        TAG, "failed to create DPI panel");
    ESP_RETURN_ON_ERROR(esp_lcd_panel_init(dev->dpi_panel), TAG,
                        "DPI panel init failed");

    /* Use the DPI panel's internal frame buffers directly (the same approach
     * as the 慧勤智远 BSP: esp_lcd_dpi_panel_get_frame_buffer). Each buffer is
     * RGB565, width*height*2 bytes, allocated by the DPI driver with DMA-capable
     * memory and cache-coherent. Drawing into them and flushing with draw_bitmap
     * takes the fast "already in frame buffer" path. */
    void *fb0 = NULL;
    void *fb1 = NULL;
    ESP_RETURN_ON_ERROR(esp_lcd_dpi_panel_get_frame_buffer(dev->dpi_panel, 2,
                                                           &fb0, &fb1),
                        TAG, "failed to get DPI frame buffers");
    if (fb0 == NULL || fb1 == NULL) {
        return ESP_ERR_NO_MEM;
    }
    dev->framebuffer[0] = (uint16_t *)fb0;
    dev->framebuffer[1] = (uint16_t *)fb1;
    dev->fb_index = 0;
    dev->refresh_count = 0;
    dev->refresh_done_flag = 0;
    const size_t pixels = (size_t)config->width * (size_t)config->height;
    memset(dev->framebuffer[0], 0, pixels * sizeof(uint16_t));
    memset(dev->framebuffer[1], 0, pixels * sizeof(uint16_t));

    /* Independent compose buffer (NOT the DMA-scanned frame buffer), so
     * draw_bitmap takes the do_copy path and cur_fb_index stays stable. */
    dev->compose_buffer = (uint16_t *)heap_caps_malloc(pixels * sizeof(uint16_t),
                                                        MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (dev->compose_buffer == NULL) {
        dev->compose_buffer = (uint16_t *)heap_caps_malloc(pixels * sizeof(uint16_t),
                                                            MALLOC_CAP_8BIT);
    }
    if (dev->compose_buffer == NULL) {
        return ESP_ERR_NO_MEM;
    }
    memset(dev->compose_buffer, 0, pixels * sizeof(uint16_t));



    /* VSYNC callback: on_refresh_done sets refresh_done so the flush path can
     * synchronise against the panel's vertical refresh (see st7703_flush_*). */
    esp_lcd_dpi_panel_event_callbacks_t dpi_cbs = {
        .on_refresh_done = st7703_dpi_refresh_done_cb,
    };
    ESP_RETURN_ON_ERROR(
        esp_lcd_dpi_panel_register_event_callbacks(dev->dpi_panel, &dpi_cbs, dev),
        TAG, "failed to register DPI refresh callback");

    /* u8g2 backing store for the text shell (1 bit per pixel).
     * The tile grid is always expressed in the panel's NATIVE orientation:
     * u8g2 applies software rotation through the callback (U8G2_R1 etc.)
     * at a higher layer, and the tile buffer layout never changes with
     * rotation (same as tft_ili9341). */
    dev->tile_width = (config->width + 7) / 8;
    dev->tile_height = (config->height + 7) / 8;
    /* u8g2_ll_hvline_vertical_top_lsb stores one byte per column (8 pixels),
     * so the buffer is tile_width * 8 bytes per row, i.e. tile_width*8*tile_height
     * total. Sizing it as tile_width*tile_height under-allocates by 8x and
     * corrupts the PSRAM heap (the "Store access fault" in tlsf). */
    const size_t mono_size = (size_t)dev->tile_width * 8U * (size_t)dev->tile_height;
    dev->mono_buffer = (uint8_t *)heap_caps_malloc(mono_size,
                                                    MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (dev->mono_buffer == NULL) {
        dev->mono_buffer = (uint8_t *)heap_caps_malloc(mono_size, MALLOC_CAP_8BIT);
    }
    if (dev->mono_buffer == NULL) {
        return ESP_ERR_NO_MEM;
    }
    memset(dev->mono_buffer, 0, mono_size);

    dev->display_info = st7703_display_info_template;
    dev->display_info.tile_width = (uint8_t)dev->tile_width;
    dev->display_info.tile_height = (uint8_t)dev->tile_height;
    dev->display_info.pixel_width = (uint16_t)config->width;
    dev->display_info.pixel_height = (uint16_t)config->height;

    /* Map the logical rotation (0/90/180/270 -> 0..3) onto u8g2's callback
     * rotation. The panel stays in its native portrait orientation (MADCTL
     * 0x00); rotation happens in software exactly like the other SolarOS
     * colour drivers (tft_ili9341 uses U8G2_R1 for a portrait panel). */
    const u8g2_cb_t *rotation_cb = U8G2_R0;
    switch (dev->rotation & 3) {
    case 1:
        rotation_cb = U8G2_R1;
        break;
    case 2:
        rotation_cb = U8G2_R2;
        break;
    case 3:
        rotation_cb = U8G2_R3;
        break;
    default:
        rotation_cb = U8G2_R0;
        break;
    }

    active_device = dev;
    u8g2_SetupDisplay(&dev->u8g2, st7703_u8x8_display_cb, u8x8_dummy_cb,
                       st7703_u8x8_byte_cb, u8x8_dummy_cb);
    u8g2_SetupBuffer(&dev->u8g2, dev->mono_buffer, dev->tile_height,
                      st7703_ll_hvline_vertical_top_lsb, rotation_cb);
    u8g2_InitDisplay(&dev->u8g2);
    u8g2_SetPowerSave(&dev->u8g2, 0);

    dev->ready = true;


    ESP_LOGI(TAG, "ST7703 %dx%d ready (%d lanes, %u Mbps, pclk %u MHz, rot R%d)",
             config->width, config->height, config->num_data_lanes,
             (unsigned)config->lane_bit_rate_mbps, (unsigned)config->dpi_clock_mhz,
             dev->rotation & 3);
    return ESP_OK;
}

esp_err_t st7703_dsi_resume(st7703_dsi_t *dev)
{
    if (dev == NULL || !dev->ready) {
        return ESP_ERR_INVALID_STATE;
    }
    ESP_RETURN_ON_ERROR(st7703_tx_param(dev->dbi_io, ST7703_CMD_SLPOUT, NULL, 0), TAG,
                        "sleep out failed");
    vTaskDelay(pdMS_TO_TICKS(120));
    ESP_RETURN_ON_ERROR(st7703_tx_param(dev->dbi_io, ST7703_CMD_DISPON, NULL, 0), TAG,
                        "display on failed");
    vTaskDelay(pdMS_TO_TICKS(20));
    return st7703_dsi_set_backlight(dev, dev->backlight_percent);
}

void st7703_dsi_deinit(st7703_dsi_t *dev)
{
    if (dev == NULL) {
        return;
    }
    if (active_device == dev) {
        active_device = NULL;
    }
    if (dev->dpi_panel != NULL) {
        esp_lcd_panel_del(dev->dpi_panel);
        dev->dpi_panel = NULL;
    }
    if (dev->dbi_io != NULL) {
        esp_lcd_panel_io_del(dev->dbi_io);
        dev->dbi_io = NULL;
    }
    if (dev->bus != NULL) {
        esp_lcd_del_dsi_bus(dev->bus);
        dev->bus = NULL;
    }
    /* The frame buffers are owned by the DPI panel driver (released by
     * esp_lcd_panel_del above); only the mono buffer is ours to free. */
    dev->framebuffer[0] = NULL;
    dev->framebuffer[1] = NULL;
    dev->fb_index = 0;
    if (dev->compose_buffer != NULL) {
        heap_caps_free(dev->compose_buffer);
        dev->compose_buffer = NULL;
    }
    if (dev->mono_buffer != NULL) {
        heap_caps_free(dev->mono_buffer);
        dev->mono_buffer = NULL;
    }
    dev->ready = false;
}


esp_err_t st7703_dsi_get_backlight(const st7703_dsi_t *dev, uint8_t *percent)
{
    if (dev == NULL || percent == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    *percent = dev->backlight_percent;
    return ESP_OK;
}

esp_err_t st7703_dsi_set_backlight(st7703_dsi_t *dev, uint8_t percent)
{
    if (dev == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    if (percent > 100U) {
        percent = 100U;
    }
    dev->backlight_percent = percent;
    if (!gpio_valid(dev->backlight_gpio)) {
        return ESP_OK;
    }
    const int level = (percent > 0U)
        ? dev->backlight_active_level : !dev->backlight_active_level;
    return gpio_set_level(dev->backlight_gpio, level);
}

esp_err_t st7703_dsi_set_colors(st7703_dsi_t *dev,
                                 uint32_t foreground_rgb888,
                                 uint32_t background_rgb888)
{
    if (dev == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    dev->foreground_rgb565 = rgb888_to_rgb565(foreground_rgb888);
    dev->background_rgb565 = rgb888_to_rgb565(background_rgb888);
    return ESP_OK;
}

/* ---- frame presentation --------------------------------------------- */

static uint8_t raster_pixel(const solar_os_display_raster_t *frame, uint16_t x, uint16_t y)
{
    switch (frame->format) {
    case SOLAR_OS_DISPLAY_FORMAT_MONO1: {
        const size_t offset = (size_t)y * frame->source_stride + (x >> 3);
        const uint8_t byte = frame->data[offset];
        return (uint8_t)((byte >> (x & 7U)) & 1U);
    }
    case SOLAR_OS_DISPLAY_FORMAT_INDEX2: {
        const size_t offset = (size_t)y * frame->source_stride + (x >> 2);
        const uint8_t byte = frame->data[offset];
        return (uint8_t)((byte >> ((x & 3U) * 2U)) & 3U);
    }
    case SOLAR_OS_DISPLAY_FORMAT_INDEX8:
    default: {
        const size_t offset = (size_t)y * frame->source_stride + x;
        return frame->data[offset];
    }
    }
}

esp_err_t st7703_dsi_present_frame(st7703_dsi_t *dev,
                                   const solar_os_display_raster_t *frame)
{
    if (dev == NULL || frame == NULL || frame->data == NULL ||
        dev->framebuffer[0] == NULL || dev->framebuffer[1] == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    if (!dev->ready) {
        return ESP_ERR_INVALID_STATE;
    }

    size_t palette_count = frame->palette_size;
    if (palette_count == 0U) {
        palette_count = (frame->format == SOLAR_OS_DISPLAY_FORMAT_MONO1) ? 2U : 4U;
    }

    const bool quarter_turn = (dev->rotation & 1) != 0;
    const int logical_width = quarter_turn ? dev->height : dev->width;
    const int logical_height = quarter_turn ? dev->width : dev->height;

    if ((uint32_t)frame->x + frame->width > (uint32_t)logical_width ||
        (uint32_t)frame->y + frame->height > (uint32_t)logical_height) {
        return ESP_ERR_INVALID_SIZE;
    }

    for (uint16_t sy = 0; sy < frame->height; sy++) {
        for (uint16_t sx = 0; sx < frame->width; sx++) {
            const uint8_t index = raster_pixel(frame, sx, sy);
            uint16_t color = dev->background_rgb565;
            if (index < palette_count) {
                color = frame->palette_rgb565[index];
            }

            /* Logical (frame space) to native (panel space). */
            const int logical_x = (int)frame->x + sx;
            const int logical_y = (int)frame->y + sy;
            int nx = logical_x;
            int ny = logical_y;
            switch (dev->rotation) {
            case 1:
                nx = dev->width - 1 - logical_y;
                ny = logical_x;
                break;
            case 2:
                nx = dev->width - 1 - logical_x;
                ny = dev->height - 1 - logical_y;
                break;
            case 3:
                nx = logical_y;
                ny = dev->height - 1 - logical_x;
                break;
            default:
                break;
            }
            st7703_write_pixel(dev, nx, ny, color);
        }
    }

    /* Push the whole frame to the panel (the DPI driver copies it into its
     * own frame buffer). */
    return st7703_flush_framebuffer(dev);
}
