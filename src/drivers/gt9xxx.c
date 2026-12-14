/*
 * GT9xxx capacitive touch controller driver (GT911 / GT9147 / GT928 / GT1151).
 *
 * Ported from the 慧勤智远 board support package (components/BSP/TOUCH
 * gt9xxx.c). The controller exposes 16-bit register addresses; every touch
 * point occupies an 8-byte slot starting at 0x8150 (TP1), TP2 at 0x8158 and
 * so on. Within a slot the payload is little-endian:
 *
 *   byte 0..1  X coordinate
 *   byte 2..3  Y coordinate
 *   byte 4     touch size
 *
 * The 0x814E status register reports "data ready" in bit 7 and the number of
 * valid points in bits 3..0; writing 0 clears the ready flag.
 */
#include "gt9xxx.h"

#include <string.h>

#include "driver/gpio.h"
#include "esp_check.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "solar_os_buses.h"

static const char *TAG = "gt9xxx";

#define GT9XXX_REG_GSTID   0x814EU
#define GT9XXX_REG_TP1     0x8150U
#define GT9XXX_TP_STRIDE   8U

static char gt9xxx_i2c_bus[SOLAR_OS_BUS_NAME_MAX];
static uint8_t gt9xxx_address;
static bool gt9xxx_ready;

/* GT9xxx register addresses are 16 bit, so the bus helper (8-bit reg) is
 * bypassed in favour of a raw transmit/receive with a 2-byte register prefix. */
static esp_err_t gt9xxx_rd_reg(uint16_t reg, uint8_t *data, size_t len)
{
    uint8_t reg_buf[2] = {(uint8_t)(reg >> 8), (uint8_t)(reg & 0xFFU)};

    if (!gt9xxx_ready) {
        return ESP_ERR_INVALID_STATE;
    }
    return solar_os_bus_i2c_transmit_receive(gt9xxx_i2c_bus,
                                             gt9xxx_address,
                                             reg_buf, sizeof(reg_buf),
                                             data, len);
}

static esp_err_t gt9xxx_wr_reg(uint16_t reg, const uint8_t *data, size_t len)
{
    uint8_t buf[3];

    if (!gt9xxx_ready) {
        return ESP_ERR_INVALID_STATE;
    }
    buf[0] = (uint8_t)(reg >> 8);
    buf[1] = (uint8_t)(reg & 0xFFU);
    buf[2] = (len > 0U) ? data[0] : 0U;
    return solar_os_bus_i2c_transmit(gt9xxx_i2c_bus,
                                     gt9xxx_address,
                                     buf, 2U + len);
}

esp_err_t gt9xxx_init(const char *i2c_bus,
                      uint8_t address,
                      int reset_gpio,
                      int irq_gpio)
{
    if (i2c_bus == NULL || i2c_bus[0] == '\0') {
        return ESP_ERR_INVALID_ARG;
    }

    strlcpy(gt9xxx_i2c_bus, i2c_bus, sizeof(gt9xxx_i2c_bus));
    gt9xxx_address = address;

    /* The controller samples the INT line while reset is released to choose
     * its I2C address. INT must idle high during the reset pulse to select
     * 0x14 (the board's wiring); a floating line can latch 0x5D instead. */
    if (reset_gpio >= 0) {
        gpio_config_t io_conf = {
            .pin_bit_mask = 1ULL << (unsigned)reset_gpio,
            .mode = GPIO_MODE_OUTPUT,
            .pull_up_en = GPIO_PULLUP_ENABLE,
        };
        ESP_ERROR_CHECK(gpio_config(&io_conf));
    }

    if (irq_gpio >= 0) {
        gpio_config_t input_conf = {
            .pin_bit_mask = 1ULL << (unsigned)irq_gpio,
            .mode = GPIO_MODE_INPUT,
            .pull_up_en = GPIO_PULLUP_ENABLE,
        };
        ESP_ERROR_CHECK(gpio_config(&input_conf));
    }

    if (reset_gpio >= 0) {
        gpio_set_level(reset_gpio, 0);
        vTaskDelay(pdMS_TO_TICKS(10));
        gpio_set_level(reset_gpio, 1);
        vTaskDelay(pdMS_TO_TICKS(10));
    }

    if (irq_gpio >= 0) {
        gpio_config_t input_conf = {
            .pin_bit_mask = 1ULL << (unsigned)irq_gpio,
            .mode = GPIO_MODE_INPUT,
            .pull_up_en = GPIO_PULLUP_DISABLE,
            .pull_down_en = GPIO_PULLDOWN_DISABLE,
        };
        ESP_ERROR_CHECK(gpio_config(&input_conf));
    }
    /* The controller needs about 100 ms after reset before it answers I2C. */
    vTaskDelay(pdMS_TO_TICKS(100));

    gt9xxx_ready = true;

    /* Probe the controller so a dead bus is reported at attach time. */
    uint8_t status = 0;
    ESP_RETURN_ON_ERROR(gt9xxx_rd_reg(GT9XXX_REG_GSTID, &status, 1),
                        TAG, "status register read failed");

    ESP_LOGI(TAG, "GT9xxx ready (addr 0x%02X, bus %s)", address, i2c_bus);
    return ESP_OK;
}

void gt9xxx_deinit(void)
{
    gt9xxx_ready = false;
    gt9xxx_i2c_bus[0] = '\0';
}

esp_err_t gt9xxx_read(gt9xxx_point_t *points,
                      uint8_t max_points,
                      uint8_t *point_count,
                      bool *pressed)
{
    uint8_t status = 0;

    if (points == NULL || point_count == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    *point_count = 0;
    if (pressed != NULL) {
        *pressed = false;
    }
    if (!gt9xxx_ready) {
        return ESP_ERR_INVALID_STATE;
    }

    ESP_RETURN_ON_ERROR(gt9xxx_rd_reg(GT9XXX_REG_GSTID, &status, 1),
                        TAG, "status register read failed");

    /* The vendor BSP treats the low nibble as the live touch count and only
     * uses bit 7 to know whether the flag must be cleared. Deriving "pressed"
     * from bit 6 makes the state flap while a finger is held, which the input
     * layer sees as repeated press/release pairs (double key presses). */
    uint8_t count = status & 0x0FU;
    if (count > max_points) {
        count = max_points;
    }

    if (count > 0U) {
        uint8_t raw[GT9XXX_MAX_TOUCHES * GT9XXX_TP_STRIDE];

        /* Clear the data-ready flag before fetching the points, exactly like
         * the vendor BSP: clearing afterwards can drop the flag of the next
         * scan, which makes the controller re-report the finished contact as a
         * second press/release pair (~170 ms later on this panel). */
        if ((status & 0x80U) != 0U) {
            uint8_t clear = 0;
            gt9xxx_wr_reg(GT9XXX_REG_GSTID, &clear, 1);
        }
        ESP_RETURN_ON_ERROR(gt9xxx_rd_reg(GT9XXX_REG_TP1, raw,
                                          (size_t)count * GT9XXX_TP_STRIDE),
                            TAG, "touch point read failed");
        for (uint8_t i = 0; i < count; i++) {
            const uint8_t *slot = &raw[(size_t)i * GT9XXX_TP_STRIDE];
            points[i].x = (uint16_t)((uint16_t)slot[0] | ((uint16_t)slot[1] << 8));
            points[i].y = (uint16_t)((uint16_t)slot[2] | ((uint16_t)slot[3] << 8));
            points[i].size = slot[4];
            points[i].id = i;
        }
    } else if ((status & 0x80U) != 0U) {
        uint8_t clear = 0;
        gt9xxx_wr_reg(GT9XXX_REG_GSTID, &clear, 1);
    }

    *point_count = count;
    if (pressed != NULL) {
        *pressed = count > 0U;
    }
    return ESP_OK;
}
