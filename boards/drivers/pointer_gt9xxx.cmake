include("${CMAKE_CURRENT_LIST_DIR}/i2c_esp_idf.cmake")

set(SOLAR_OS_BOARD_POINTER_DRIVER "gt9xxx")
set(SOLAR_OS_BOARD_POINTER_NEEDS_I2C ON)
list(APPEND SOLAR_OS_BOARD_REQUIRED_PACKAGES driver_gt9xxx_touch)
list(APPEND SOLAR_OS_BOARD_REQUIRES
    esp_driver_gpio
    esp_driver_i2c
)
