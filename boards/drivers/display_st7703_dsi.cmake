set(SOLAR_OS_BOARD_DISPLAY_DRIVER "st7703_dsi")
list(APPEND SOLAR_OS_BOARD_REQUIRED_PACKAGES driver_display_st7703_dsi)
list(APPEND SOLAR_OS_BOARD_REQUIRES
    esp_driver_gpio
    esp_lcd
    esp_hw_support
)
