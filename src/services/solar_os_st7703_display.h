#pragma once

#include <stddef.h>

#include "esp_err.h"
#include "solar_os_expansion.h"

extern const solar_os_expansion_driver_t solar_os_st7703_expansion_driver;

esp_err_t solar_os_st7703_attach(const char *name,
                                 const solar_os_expansion_binding_t *bindings,
                                 size_t binding_count);
esp_err_t solar_os_st7703_detach(const char *name);
