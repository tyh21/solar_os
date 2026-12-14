/*
 * SolarOS pointer service for the GT9xxx capacitive touch controller.
 *
 * The controller reports coordinates in the panel's native orientation; the
 * `rotation` binding rotates them into the orientation the display service
 * presents, mirroring the behaviour of the FT6336 service.
 */
#include <string.h>

#include "esp_check.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "gt9xxx.h"
#include "solar_os_display.h"
#include "solar_os_expansion.h"
#include "solar_os_gt9xxx.h"
#include "solar_os_input.h"

static const char *TAG = "gt9xxx_touch";

#define GT9XXX_ADDRESS 0x14

typedef struct {
    char i2c_bus[SOLAR_OS_EXPANSION_TARGET_MAX];
    uint8_t address;
    int reset_pin;
    int irq_pin;
    uint8_t rotation;
    uint16_t target_width;
    uint16_t target_height;
    uint8_t pointer_id;
    int16_t x;
    int16_t y;
    bool pressed;
    int64_t last_release_us;
    int16_t last_release_x;
    int16_t last_release_y;
    solar_os_input_source_t input_source;
    bool active;
    char name[SOLAR_OS_EXPANSION_DEVICE_NAME_MAX];
} solar_os_gt9xxx_device_t;

static solar_os_gt9xxx_device_t touch;

static esp_err_t parse_bindings(const solar_os_expansion_binding_t *bindings,
                                size_t binding_count,
                                solar_os_gt9xxx_device_t *device)
{
    bool have_i2c = false;
    bool have_address = false;
    bool have_rotation = false;
    bool have_reset = false;
    bool have_irq = false;

    if (bindings == NULL || device == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    device->reset_pin = -1;
    device->irq_pin = -1;

    for (size_t i = 0; i < binding_count; i++) {
        const solar_os_expansion_binding_t *binding = &bindings[i];
        switch (binding->kind) {
        case SOLAR_OS_EXPANSION_BINDING_I2C_BUS:
            if (have_i2c) {
                return ESP_ERR_INVALID_ARG;
            }
            strlcpy(device->i2c_bus, binding->target, sizeof(device->i2c_bus));
            have_i2c = true;
            break;
        case SOLAR_OS_EXPANSION_BINDING_I2C_ADDRESS:
            if (have_address || binding->value != GT9XXX_ADDRESS) {
                return ESP_ERR_INVALID_ARG;
            }
            device->address = (uint8_t)binding->value;
            have_address = true;
            break;
        case SOLAR_OS_EXPANSION_BINDING_GPIO:
            if (strcmp(binding->role, "irq") == 0 && !have_irq) {
                device->irq_pin = binding->value;
                have_irq = true;
            } else if (strcmp(binding->role, "reset") == 0 && !have_reset) {
                device->reset_pin = binding->value;
                have_reset = true;
            } else {
                return ESP_ERR_INVALID_ARG;
            }
            break;
        case SOLAR_OS_EXPANSION_BINDING_PARAMETER:
            if (strcmp(binding->role, "rotation") != 0 ||
                have_rotation || binding->value < 0 || binding->value > 3) {
                return ESP_ERR_INVALID_ARG;
            }
            device->rotation = (uint8_t)binding->value;
            have_rotation = true;
            break;
        default:
            return ESP_ERR_INVALID_ARG;
        }
    }

    if (!have_i2c || !have_address || !have_irq || !have_rotation) {
        return ESP_ERR_INVALID_ARG;
    }
    return ESP_OK;
}

esp_err_t solar_os_gt9xxx_attach(const char *name,
                                 const solar_os_expansion_binding_t *bindings,
                                 size_t binding_count)
{
    if (name == NULL || name[0] == '\0') {
        return ESP_ERR_INVALID_ARG;
    }
    if (touch.active) {
        return ESP_ERR_INVALID_STATE;
    }

    solar_os_gt9xxx_device_t candidate = {0};
    ESP_RETURN_ON_ERROR(parse_bindings(bindings, binding_count, &candidate), TAG,
                        "invalid bindings");

    solar_os_display_target_t target;
    if (!solar_os_display_find_target(SOLAR_OS_DISPLAY_PRIMARY_TARGET, &target) ||
        target.width == 0 || target.height == 0) {
        return ESP_ERR_NOT_FOUND;
    }
    candidate.target_width = target.width;
    candidate.target_height = target.height;

    ESP_RETURN_ON_ERROR(gt9xxx_init(candidate.i2c_bus,
                                    candidate.address,
                                    candidate.reset_pin,
                                    candidate.irq_pin),
                        TAG, "controller init failed");

    strlcpy(candidate.name, name, sizeof(candidate.name));
    esp_err_t err = solar_os_input_touch_source_open(candidate.name,
                                                     &candidate.input_source);
    if (err != ESP_OK) {
        gt9xxx_deinit();
        return err;
    }

    candidate.active = true;
    touch = candidate;
    return ESP_OK;
}

esp_err_t solar_os_gt9xxx_detach(const char *name)
{
    if (!touch.active || name == NULL || strcmp(touch.name, name) != 0) {
        return ESP_ERR_NOT_FOUND;
    }
    gt9xxx_deinit();
    touch.active = false;
    return ESP_OK;
}

void solar_os_gt9xxx_poll(void)
{
    if (!touch.active) {
        return;
    }

    gt9xxx_point_t points[GT9XXX_MAX_TOUCHES];
    uint8_t count = 0;
    bool pressed = false;

    if (gt9xxx_read(points, GT9XXX_MAX_TOUCHES, &count, &pressed) != ESP_OK) {
        return;
    }

    const bool touching = (count > 0U) && pressed;
    uint16_t sample_x = (uint16_t)touch.x;
    uint16_t sample_y = (uint16_t)touch.y;

    if (touching) {
        const uint16_t native_width = (touch.rotation & 1U) != 0U
            ? touch.target_height : touch.target_width;
        const uint16_t native_height = (touch.rotation & 1U) != 0U
            ? touch.target_width : touch.target_height;
        const uint16_t raw_x = points[0].x;
        const uint16_t raw_y = points[0].y;

        if (raw_x >= native_width || raw_y >= native_height) {
            return;   /* out-of-range report, ignore it */
        }

        switch (touch.rotation) {
        case 0:
            sample_x = raw_x;
            sample_y = raw_y;
            break;
        case 1:
            sample_x = raw_y;
            sample_y = (native_width - 1U) - raw_x;
            break;
        case 2:
            sample_x = (native_width - 1U) - raw_x;
            sample_y = (native_height - 1U) - raw_y;
            break;
        default:
            sample_x = (native_height - 1U) - raw_y;
            sample_y = raw_x;
            break;
        }
    }

    if (touching && !touch.pressed && touch.last_release_us != 0) {
        /* Some GT9xxx panels re-send the last contact frame about 170 ms after
         * the finger is lifted (same coordinates and touch size). Left alone
         * that reads as a second tap on the same spot, so ignore a press that
         * arrives right after a release at essentially the same place. */
        const int64_t since_us = esp_timer_get_time() - touch.last_release_us;
        const int dx = (int)sample_x - (int)touch.last_release_x;
        const int dy = (int)sample_y - (int)touch.last_release_y;
        if (since_us >= 0 && since_us < 250000 &&
            dx >= -2 && dx <= 2 && dy >= -2 && dy <= 2) {
            return;
        }
    }

    solar_os_input_pointer_action_t action;
    if (touching && !touch.pressed) {
        action = SOLAR_OS_INPUT_POINTER_PRESS;
    } else if (!touching && touch.pressed) {
        action = SOLAR_OS_INPUT_POINTER_RELEASE;
    } else if (touching &&
               (sample_x != (uint16_t)touch.x || sample_y != (uint16_t)touch.y)) {
        action = SOLAR_OS_INPUT_POINTER_MOVE;
    } else {
        return;
    }

    const int16_t next_x = touching ? (int16_t)sample_x : touch.x;
    const int16_t next_y = touching ? (int16_t)sample_y : touch.y;

    solar_os_input_pointer_event_t event = {
        .source = touch.input_source,
        .pointer_id = touching ? points[0].id : touch.pointer_id,
        .buttons = touching ? SOLAR_OS_INPUT_POINTER_BUTTON_PRIMARY : 0,
        .mode = SOLAR_OS_INPUT_POINTER_ABSOLUTE,
        .action = action,
        .x = next_x,
        .y = next_y,
    };
    solar_os_input_write_pointer(touch.input_source, &event);

    if (!touching && action == SOLAR_OS_INPUT_POINTER_RELEASE) {
        touch.last_release_us = esp_timer_get_time();
        touch.last_release_x = (int16_t)sample_x;
        touch.last_release_y = (int16_t)sample_y;
    }
    if (touching) {
        touch.pointer_id = points[0].id;
    }
    touch.x = next_x;
    touch.y = next_y;
    touch.pressed = touching;
}

static const solar_os_expansion_binding_spec_t binding_specs[] = {
    {.key = "i2c", .value_hint = "bus", .kind = SOLAR_OS_EXPANSION_BINDING_I2C_BUS, .required = true},
    {.key = "addr", .value_hint = "0x14", .kind = SOLAR_OS_EXPANSION_BINDING_I2C_ADDRESS, .required = true,
     .allowed_values = (const int[]){GT9XXX_ADDRESS}, .allowed_value_count = 1},
    {.key = "irq", .value_hint = "gpio", .kind = SOLAR_OS_EXPANSION_BINDING_GPIO, .role = "irq", .required = true},
    {.key = "reset", .value_hint = "gpio", .kind = SOLAR_OS_EXPANSION_BINDING_GPIO, .role = "reset"},
    {.key = "rotation", .value_hint = "0..3", .kind = SOLAR_OS_EXPANSION_BINDING_PARAMETER, .role = "rotation",
     .required = true, .has_value_range = true, .min_value = 0, .max_value = 3},
};

const solar_os_expansion_driver_t solar_os_gt9xxx_expansion_driver = {
    .name = "gt9xxx",
    .category = SOLAR_OS_EXPANSION_CATEGORY_INPUT,
    .summary = "GT9xxx capacitive touch",
    .required_capabilities = SOLAR_OS_BOARD_CAP_EXPANSION_I2C |
                            SOLAR_OS_BOARD_CAP_EXPANSION_GPIO |
                            SOLAR_OS_BOARD_CAP_GFX,
    .probe_supported = false,
    /* Not early: the pointer service needs the display target to be
     * registered, which happens after the early expansion phase. */
    .binding_specs = binding_specs,
    .binding_spec_count = sizeof(binding_specs) / sizeof(binding_specs[0]),
    .attach = solar_os_gt9xxx_attach,
    .detach = solar_os_gt9xxx_detach,
};
