/*
 * GT9xxx capacitive touch controller driver (GT911 / GT9147 / GT928 / GT1151).
 *
 * Ported from the 慧勤智远 board support package (components/BSP/TOUCH
 * gt9xxx.c) into the SolarOS driver model. The controller uses 16-bit
 * register addresses on a plain I2C bus; I/O goes through the SolarOS bus
 * abstraction so the driver stays board-agnostic.
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "esp_err.h"

#define GT9XXX_MAX_TOUCHES 5

typedef struct {
    uint16_t x;
    uint16_t y;
    uint8_t id;
    uint8_t size;
} gt9xxx_point_t;

/**
 * @brief  初始化触摸控制器
 *
 * @param  i2c_bus     SolarOS 总线名（如 "i2c0"）
 * @param  address     7 位从机地址（GT9xxx 固定为 0x14）
 * @param  reset_gpio  复位引脚，< 0 表示不操作
 * @param  irq_gpio    中断引脚，< 0 表示不使用
 */
esp_err_t gt9xxx_init(const char *i2c_bus,
                      uint8_t address,
                      int reset_gpio,
                      int irq_gpio);

/**
 * @brief  读取当前触摸点
 *
 * @param  points      触点数组
 * @param  max_points  数组容量
 * @param  point_count 实际触点数
 * @param  pressed     是否处于按下状态
 */
esp_err_t gt9xxx_read(gt9xxx_point_t *points,
                      uint8_t max_points,
                      uint8_t *point_count,
                      bool *pressed);

void gt9xxx_deinit(void);
