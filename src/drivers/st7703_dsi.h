/*
 * ST7703 MIPI-DSI panel driver (5.5" 720x1280) for ESP32-P4.
 *
 * Ported from the 慧勤智远 board support package (components/BSP/LCD
 * mipi_lcd.c / mipilcd_ex.h) into the SolarOS driver model: the panel is
 * brought up over DBI (command) and DPI (pixel) interfaces and refreshed in
 * video mode from a PSRAM RGB565 frame buffer.
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "esp_err.h"
#include "esp_lcd_mipi_dsi.h"
#include "esp_lcd_panel_io.h"
#include "esp_lcd_panel_ops.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "solar_os_display_surface.h"
#include "u8g2.h"

typedef struct {
    int width;                   /* panel native width in pixels (DPI h_size) */
    int height;                  /* panel native height in pixels (DPI v_size) */
    int num_data_lanes;          /* MIPI DSI data lanes */
    uint32_t lane_bit_rate_mbps; /* per-lane bit rate */
    uint32_t dpi_clock_mhz;      /* pixel clock */
    int reset_gpio;              /* panel reset gpio, -1 to skip */
    int backlight_gpio;          /* backlight gpio, -1 to skip */
    int backlight_active_level;  /* active level of the backlight gpio */
    int power_gpio;              /* panel power enable gpio, -1 to skip */
    int power_active_level;      /* active level of the power enable gpio */
    int ldo_channel;             /* MIPI DPHY LDO channel, -1 to skip */
    int ldo_voltage_mv;          /* MIPI DPHY LDO voltage in mV */
    int rotation;                /* 0/90/180/270 */
} st7703_dsi_config_t;

typedef struct {
    esp_lcd_dsi_bus_handle_t bus;
    esp_lcd_panel_io_handle_t dbi_io;
    esp_lcd_panel_handle_t dpi_panel;
    /* We draw directly into the DPI panel's internal frame buffers (the same
     * mechanism the 慧勤智远 BSP uses via get_frame_buffer). This avoids the
     * CPU-copy path of draw_bitmap and keeps cache coherency simple. */
    uint16_t *framebuffer[2];    /* DPI internal RGB565 frame buffers (DMA scanned) */
    int fb_index;                /* active frame buffer index (ping-pong) */
    /* Independent compose buffer. We draw the whole frame here (not into the
     * DMA-scanned frame buffers), then draw_bitmap copies it into the DMA buffer
     * via the do_copy path. This keeps the DMA's cur_fb_index stable at 0 and
     * avoids the fast-path cur_fb_index switch that causes frame tearing. */
    uint16_t *compose_buffer;
    int width;                   /* native panel width */
    int height;                  /* native panel height */
    int rotation;
    int backlight_gpio;
    int backlight_active_level;
    uint8_t backlight_percent;
    uint16_t foreground_rgb565;
    uint16_t background_rgb565;
    /* u8g2 text shell backing store (1 bit per pixel) */
    u8g2_t u8g2;
    uint8_t *mono_buffer;
    int tile_width;
    int tile_height;
    u8x8_display_info_t display_info;
    /* VSYNC/DMA-trans-done sync: the DPI panel's on_refresh_done ISR sets this
     * volatile flag; the flush path clears it and polls until it is set again.
     * This is the exact model from the 慧勤智远 BSP lcd.c — a semaphore loses
     * VSYNC edges and causes frame tearing. */
    volatile uint8_t refresh_done_flag;
    volatile uint32_t refresh_count;
    bool ready;
    esp_err_t last_error;
} st7703_dsi_t;

esp_err_t st7703_dsi_init(st7703_dsi_t *dev, const st7703_dsi_config_t *config);
esp_err_t st7703_dsi_resume(st7703_dsi_t *dev);
void st7703_dsi_deinit(st7703_dsi_t *dev);
esp_err_t st7703_dsi_get_backlight(const st7703_dsi_t *dev, uint8_t *percent);
esp_err_t st7703_dsi_set_backlight(st7703_dsi_t *dev, uint8_t percent);
esp_err_t st7703_dsi_set_colors(st7703_dsi_t *dev,
                                 uint32_t foreground_rgb888,
                                 uint32_t background_rgb888);
esp_err_t st7703_dsi_present_frame(st7703_dsi_t *dev,
                                   const solar_os_display_raster_t *frame);
u8g2_t *st7703_dsi_get_u8g2(st7703_dsi_t *dev);
