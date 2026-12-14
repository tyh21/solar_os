#pragma once

#include <stddef.h>

#include "esp_err.h"
#include "solar_os_expansion.h"

extern const solar_os_expansion_driver_t solar_os_gt9xxx_expansion_driver;

esp_err_t solar_os_gt9xxx_attach(const char *name,
                                 const solar_os_expansion_binding_t *bindings,
                                 size_t binding_count);
esp_err_t solar_os_gt9xxx_detach(const char *name);
void solar_os_gt9xxx_poll(void);
