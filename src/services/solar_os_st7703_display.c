/*
 * SolarOS display service for the ST7703 MIPI-DSI panel (5.5" 720x1280)
 * used by the 慧勤智远 ESP32-P4 board.
 */
#include <string.h>

#include "esp_check.h"
#include "esp_log.h"
#include "solar_os_board_display.h"
#include "solar_os_display.h"
#include "solar_os_expansion.h"
#include "solar_os_st7703_display.h"
#include "st7703_dsi.h"

static const char *TAG = "st7703_disp";

#ifndef SOLAR_OS_BOARD_DISPLAY_WIDTH
#define SOLAR_OS_BOARD_DISPLAY_WIDTH 720
#endif
#ifndef SOLAR_OS_BOARD_DISPLAY_HEIGHT
#define SOLAR_OS_BOARD_DISPLAY_HEIGHT 1280
#endif
#ifndef SOLAR_OS_BOARD_DISPLAY_MIPI_LANES
#define SOLAR_OS_BOARD_DISPLAY_MIPI_LANES 2
#endif
#ifndef SOLAR_OS_BOARD_DISPLAY_MIPI_LANE_BITRATE_MBPS
#define SOLAR_OS_BOARD_DISPLAY_MIPI_LANE_BITRATE_MBPS 700
#endif
#ifndef SOLAR_OS_BOARD_DISPLAY_MIPI_PCLK_MHZ
#define SOLAR_OS_BOARD_DISPLAY_MIPI_PCLK_MHZ 55
#endif
#ifndef SOLAR_OS_BOARD_DISPLAY_MIPI_LDO_CHANNEL
#define SOLAR_OS_BOARD_DISPLAY_MIPI_LDO_CHANNEL 3
#endif
#ifndef SOLAR_OS_BOARD_DISPLAY_MIPI_LDO_MV
#define SOLAR_OS_BOARD_DISPLAY_MIPI_LDO_MV 2500
#endif
#ifndef SOLAR_OS_BOARD_DISPLAY_ROTATION
#define SOLAR_OS_BOARD_DISPLAY_ROTATION 0
#endif

typedef struct {
    st7703_dsi_t panel;
    solar_os_board_display_t display;
    bool active;
    char name[SOLAR_OS_EXPANSION_DEVICE_NAME_MAX];
} st7703_device_t;

static st7703_device_t device;

static esp_err_t runtime_ready(solar_os_board_display_t *display)
{
    (void)display;
    return device.active ? ESP_OK : ESP_ERR_INVALID_STATE;
}

static esp_err_t resume(solar_os_board_display_t *display)
{
    (void)display;
    if (!device.active) {
        return ESP_ERR_INVALID_STATE;
    }
    return st7703_dsi_resume(&device.panel);
}

static void deinit(solar_os_board_display_t *display)
{
    (void)display;
    if (!device.active) {
        return;
    }
    st7703_dsi_deinit(&device.panel);
    device.active = false;
}

static bool brightness_supported(const solar_os_board_display_t *display)
{
    (void)display;
    return device.panel.backlight_gpio >= 0;
}

static esp_err_t get_brightness(const solar_os_board_display_t *display,
                                uint8_t *percent)
{
    (void)display;
    return st7703_dsi_get_backlight(&device.panel, percent);
}

static esp_err_t set_brightness(solar_os_board_display_t *display,
                                uint8_t percent)
{
    (void)display;
    return st7703_dsi_set_backlight(&device.panel, percent);
}

static esp_err_t set_colors(solar_os_board_display_t *display,
                            uint32_t foreground_rgb888,
                            uint32_t background_rgb888)
{
    (void)display;
    return st7703_dsi_set_colors(&device.panel, foreground_rgb888, background_rgb888);
}

static esp_err_t present_mono_xbm(solar_os_board_display_t *display,
                                  const uint8_t *bitmap,
                                  size_t bitmap_size,
                                  uint16_t x,
                                  uint16_t y,
                                  uint16_t width,
                                  uint16_t height,
                                  uint16_t stride,
                                  bool palette_inverted)
{
    (void)display;
    (void)bitmap;
    (void)bitmap_size;
    (void)x;
    (void)y;
    (void)width;
    (void)height;
    (void)stride;
    (void)palette_inverted;
    return ESP_ERR_NOT_SUPPORTED;
}

static esp_err_t present_surface(solar_os_board_display_t *display,
                                 const solar_os_display_surface_t *surface)
{
    (void)display;
    (void)surface;
    return ESP_ERR_NOT_SUPPORTED;
}

static esp_err_t present_frame(solar_os_board_display_t *display,
                               const solar_os_display_raster_t *frame)
{
    (void)display;
    return st7703_dsi_present_frame(&device.panel, frame);
}

static const solar_os_board_display_ops_t display_ops = {
    .runtime_ready = runtime_ready,
    .resume = resume,
    .deinit = deinit,
    .brightness_supported = brightness_supported,
    .get_brightness = get_brightness,
    .set_brightness = set_brightness,
    .set_colors = set_colors,
    .present_mono_xbm = present_mono_xbm,
    .present_surface = present_surface,
    .present_frame = present_frame,
};

static esp_err_t parse_bindings(const solar_os_expansion_binding_t *bindings,
                                size_t binding_count,
                                st7703_dsi_config_t *config)
{
    bool have_reset = false;
    bool have_backlight = false;
    bool have_power = false;

    if (bindings == NULL || config == NULL) {
        return ESP_ERR_INVALID_ARG;
    }

    config->reset_gpio = -1;
    config->backlight_gpio = -1;
    config->power_gpio = -1;

    for (size_t i = 0; i < binding_count; i++) {
        const solar_os_expansion_binding_t *binding = &bindings[i];
        switch (binding->kind) {
        case SOLAR_OS_EXPANSION_BINDING_GPIO:
            if (strcmp(binding->role, "reset") == 0 && !have_reset) {
                config->reset_gpio = binding->value;
                have_reset = true;
            } else if (strcmp(binding->role, "backlight") == 0 && !have_backlight) {
                config->backlight_gpio = binding->value;
                config->backlight_active_level = 1;
                have_backlight = true;
            } else if (strcmp(binding->role, "power") == 0 && !have_power) {
                config->power_gpio = binding->value;
                config->power_active_level = 1;
                have_power = true;
            } else {
                return ESP_ERR_INVALID_ARG;
            }
            break;
        case SOLAR_OS_EXPANSION_BINDING_PARAMETER:
            if (strcmp(binding->role, "rotation") == 0) {
                config->rotation = binding->value & 3;
            }
            break;
        default:
            break;
        }
    }

    if (!have_reset || !have_backlight) {
        return ESP_ERR_INVALID_ARG;
    }
    return ESP_OK;
}

esp_err_t solar_os_st7703_attach(const char *name,
                                 const solar_os_expansion_binding_t *bindings,
                                 size_t binding_count)
{
    if (name == NULL || name[0] == '\0') {
        return ESP_ERR_INVALID_ARG;
    }
    if (device.active) {
        return ESP_ERR_INVALID_STATE;
    }

    st7703_dsi_config_t config = {
        .width = SOLAR_OS_BOARD_DISPLAY_NATIVE_WIDTH,
        .height = SOLAR_OS_BOARD_DISPLAY_NATIVE_HEIGHT,
        .num_data_lanes = SOLAR_OS_BOARD_DISPLAY_MIPI_LANES,
        .lane_bit_rate_mbps = SOLAR_OS_BOARD_DISPLAY_MIPI_LANE_BITRATE_MBPS,
        .dpi_clock_mhz = SOLAR_OS_BOARD_DISPLAY_MIPI_PCLK_MHZ,
        .reset_gpio = -1,
        .backlight_gpio = -1,
        .backlight_active_level = 1,
        .power_gpio = -1,
        .power_active_level = 1,
        .ldo_channel = SOLAR_OS_BOARD_DISPLAY_MIPI_LDO_CHANNEL,
        .ldo_voltage_mv = SOLAR_OS_BOARD_DISPLAY_MIPI_LDO_MV,
        .rotation = SOLAR_OS_BOARD_DISPLAY_ROTATION,
    };

    /* The device struct is static: the display registration keeps a pointer to
     * it, so it must not live on the stack. */
    memset(&device, 0, sizeof(device));
    ESP_RETURN_ON_ERROR(parse_bindings(bindings, binding_count, &config), TAG,
                        "invalid bindings");
    ESP_RETURN_ON_ERROR(st7703_dsi_init(&device.panel, &config), TAG,
                        "panel init failed");

    strlcpy(device.name, name, sizeof(device.name));
    u8g2_t *const u8g2 = st7703_dsi_get_u8g2(&device.panel);
    device.display.ops = &display_ops;
    device.display.driver = &device.panel;
    device.display.driver_name = "st7703_dsi";
    device.display.controller = "ST7703";
    device.display.u8g2 = u8g2;
    device.display.width = u8g2_GetDisplayWidth(u8g2);
    device.display.height = u8g2_GetDisplayHeight(u8g2);
    device.display.surface_formats = 0;
    device.display.frame_formats = SOLAR_OS_DISPLAY_FORMAT_INDEX8_BIT |
                                   SOLAR_OS_DISPLAY_FORMAT_MONO1_BIT |
                                   SOLAR_OS_DISPLAY_FORMAT_INDEX2_BIT;
    device.display.preferred_stream_fps = 30;
    device.display.max_stream_pixels_per_second = 0;
    device.display.ready = true;
    device.active = true;

    ESP_RETURN_ON_ERROR(solar_os_board_display_register_primary(&device.display),
                        TAG, "failed to register primary display");

    return ESP_OK;
}

esp_err_t solar_os_st7703_detach(const char *name)
{
    if (!device.active || name == NULL || strcmp(device.name, name) != 0) {
        return ESP_ERR_NOT_FOUND;
    }
    solar_os_board_display_unregister_primary(&device.display);
    st7703_dsi_deinit(&device.panel);
    device.active = false;
    return ESP_OK;
}

static const solar_os_expansion_binding_spec_t binding_specs[] = {
    {.key = "reset", .value_hint = "gpio", .kind = SOLAR_OS_EXPANSION_BINDING_GPIO, .role = "reset", .required = true},
    {.key = "backlight", .value_hint = "gpio", .kind = SOLAR_OS_EXPANSION_BINDING_GPIO, .role = "backlight", .required = true},
    {.key = "power", .value_hint = "gpio", .kind = SOLAR_OS_EXPANSION_BINDING_GPIO, .role = "power", .required = true},
    {.key = "rotation", .value_hint = "0..3", .kind = SOLAR_OS_EXPANSION_BINDING_PARAMETER, .role = "rotation", .required = true, .has_value_range = true, .min_value = 0, .max_value = 3},
};

const solar_os_expansion_driver_t solar_os_st7703_expansion_driver = {
    .name = "st7703_dsi",
    .category = SOLAR_OS_EXPANSION_CATEGORY_DISPLAY,
    .summary = "5.5\" 720x1280 MIPI-DSI colour TFT",
    .required_capabilities = SOLAR_OS_BOARD_CAP_GFX |
                            SOLAR_OS_BOARD_CAP_EXPANSION_GPIO,
    .probe_supported = false,
    .early = true,
    .binding_specs = binding_specs,
    .binding_spec_count = sizeof(binding_specs) / sizeof(binding_specs[0]),
    .attach = solar_os_st7703_attach,
    .detach = solar_os_st7703_detach,
};
