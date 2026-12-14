#include "solar_os_sdmmc.h"

#include <stdbool.h>
#include <string.h>

#include "driver/gpio.h"
#include "esp_check.h"
#include "soc/soc_caps.h"
#if SOC_GP_LDO_SUPPORTED
#include "esp_ldo_regulator.h"
#endif
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "sd_card.h"
#include "solar_os_board_caps.h"

typedef struct {
    bool active;
    int power_pin;
    int power_active_level;
#if SOC_GP_LDO_SUPPORTED
    esp_ldo_channel_handle_t ldo;
#endif
    char name[SOLAR_OS_EXPANSION_DEVICE_NAME_MAX];
} solar_os_sdmmc_device_t;

static solar_os_sdmmc_device_t sdmmc;

typedef struct {
    int pins[6];
    int power_pin;
    int power_active_level;
    int ldo_chan;
} sdmmc_bindings_t;

static esp_err_t parse_bindings(const solar_os_expansion_binding_t *bindings,
                                size_t binding_count,
                                sdmmc_bindings_t *parsed)
{
    static const char *const roles[] = {"clk", "cmd", "d0", "d1", "d2", "d3"};
    bool present[6] = {false};
    bool have_power = false;
    bool have_power_active = false;

    if (bindings == NULL || parsed == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    memset(parsed, 0, sizeof(*parsed));
    for (size_t i = 0; i < 6; i++) {
        parsed->pins[i] = -1;
    }
    parsed->power_pin = -1;
    parsed->power_active_level = 1;
    parsed->ldo_chan = -1;

    for (size_t i = 0; i < binding_count; i++) {
        const solar_os_expansion_binding_t *binding = &bindings[i];
        if (binding->kind == SOLAR_OS_EXPANSION_BINDING_PARAMETER) {
            if (strcmp(binding->role, "ldo") == 0) {
                if (parsed->ldo_chan >= 0 || binding->value < 0 ||
                    binding->value > 7) {
                    return ESP_ERR_INVALID_ARG;
                }
                parsed->ldo_chan = binding->value;
                continue;
            }
            if (strcmp(binding->role, "power_active") != 0 || have_power_active ||
                binding->value < 0 || binding->value > 1) {
                return ESP_ERR_INVALID_ARG;
            }
            parsed->power_active_level = binding->value;
            have_power_active = true;
            continue;
        }
        if (binding->kind != SOLAR_OS_EXPANSION_BINDING_GPIO) {
            return ESP_ERR_INVALID_ARG;
        }
        if (strcmp(binding->role, "power") == 0) {
            if (have_power) {
                return ESP_ERR_INVALID_ARG;
            }
            parsed->power_pin = binding->value;
            have_power = true;
            continue;
        }
        size_t role = 0;
        while (role < 6 && strcmp(binding->role, roles[role]) != 0) {
            role++;
        }
        if (role == 6 || present[role]) {
            return ESP_ERR_INVALID_ARG;
        }
        parsed->pins[role] = binding->value;
        present[role] = true;
    }

    if (!present[0] || !present[1] || !present[2] ||
        (present[3] != present[4]) || (present[3] != present[5])) {
        return ESP_ERR_INVALID_ARG;
    }
    if (have_power_active && !have_power) {
        return ESP_ERR_INVALID_ARG;
    }
    if (parsed->ldo_chan >= 0 && !have_power) {
        return ESP_ERR_INVALID_ARG;
    }
    return ESP_OK;
}

static esp_err_t sdmmc_power_enable(int pin, int active_level)
{
    if (pin < 0) {
        return ESP_OK;
    }
    if (!GPIO_IS_VALID_OUTPUT_GPIO(pin)) {
        return ESP_ERR_INVALID_ARG;
    }
    const gpio_config_t config = {
        .pin_bit_mask = 1ULL << (unsigned)pin,
        .mode = GPIO_MODE_OUTPUT,
    };
    ESP_RETURN_ON_ERROR(gpio_config(&config), "sdmmc", "power GPIO config failed");
    /* Make sure the rail is discharged before switching it on so the card sees
     * a clean power-on reset. */
    ESP_RETURN_ON_ERROR(gpio_set_level(pin, !active_level), "sdmmc",
                        "power GPIO drive failed");
    vTaskDelay(pdMS_TO_TICKS(20));
    ESP_RETURN_ON_ERROR(gpio_set_level(pin, active_level), "sdmmc",
                        "power GPIO drive failed");
    vTaskDelay(pdMS_TO_TICKS(50));
    return ESP_OK;
}

/* Some boards derive the card socket rail (VDD and the IO pull-ups) from an
 * on-chip LDO that is only powered when a hosted coprocessor or another driver
 * enables it. Bring it up explicitly so the card is reachable either way. */
static esp_err_t sdmmc_ldo_enable(int chan)
{
#if SOC_GP_LDO_SUPPORTED
    if (chan < 0 || sdmmc.ldo != NULL) {
        return ESP_OK;
    }
    const esp_ldo_channel_config_t config = {
        .chan_id = chan,
        .voltage_mv = 3300,
    };
    return esp_ldo_acquire_channel(&config, &sdmmc.ldo);
#else
    (void)chan;
    return ESP_OK;
#endif
}

static void sdmmc_ldo_disable(void)
{
#if SOC_GP_LDO_SUPPORTED
    if (sdmmc.ldo != NULL) {
        (void)esp_ldo_release_channel(sdmmc.ldo);
        sdmmc.ldo = NULL;
    }
#endif
}

esp_err_t solar_os_sdmmc_attach(const char *name,
                                const solar_os_expansion_binding_t *bindings,
                                size_t binding_count)
{
    sdmmc_bindings_t parsed;
    if (name == NULL || name[0] == '\0' || sdmmc.active) {
        return ESP_ERR_INVALID_ARG;
    }
    esp_err_t ret = parse_bindings(bindings, binding_count, &parsed);
    if (ret != ESP_OK) {
        return ret;
    }

    memset(&sdmmc, 0, sizeof(sdmmc));

    ret = sdmmc_ldo_enable(parsed.ldo_chan);
    if (ret != ESP_OK) {
        return ret;
    }

    ret = sdmmc_power_enable(parsed.power_pin, parsed.power_active_level);
    if (ret != ESP_OK) {
        sdmmc_ldo_disable();
        return ret;
    }

    ret = sd_card_configure_sdmmc(parsed.pins[0], parsed.pins[1], parsed.pins[2],
                                  parsed.pins[3], parsed.pins[4], parsed.pins[5]);
    if (ret != ESP_OK) {
        (void)sdmmc_power_enable(parsed.power_pin, !parsed.power_active_level);
        sdmmc_ldo_disable();
        return ret;
    }

    /* Built-in cards mount during normal storage initialization. */
    if (!solar_os_board_has(SOLAR_OS_BOARD_CAP_SD)) {
        ret = sd_card_init();
        if (ret != ESP_OK) {
            (void)sd_card_unmount();
            (void)sd_card_clear_sdmmc_config();
            (void)sdmmc_power_enable(parsed.power_pin, !parsed.power_active_level);
            sdmmc_ldo_disable();
            return ret;
        }
    }

    sdmmc.active = true;
    sdmmc.power_pin = parsed.power_pin;
    sdmmc.power_active_level = parsed.power_active_level;
    strlcpy(sdmmc.name, name, sizeof(sdmmc.name));
    return ESP_OK;
}

esp_err_t solar_os_sdmmc_detach(const char *name)
{
    if (!sdmmc.active || name == NULL || strcmp(sdmmc.name, name) != 0) {
        return ESP_ERR_NOT_FOUND;
    }
    if (sd_card_has_mounts()) {
        return ESP_ERR_INVALID_STATE;
    }

    (void)sd_card_unmount();
    const esp_err_t ret = sd_card_clear_sdmmc_config();
    if (ret == ESP_OK) {
        (void)sdmmc_power_enable(sdmmc.power_pin, !sdmmc.power_active_level);
        sdmmc_ldo_disable();
        memset(&sdmmc, 0, sizeof(sdmmc));
    }
    return ret;
}