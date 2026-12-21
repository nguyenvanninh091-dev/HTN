idf_component_register(
    SRCS "gpio_link.c" "gpio_phy.c"
    INCLUDE_DIRS "include"
    REQUIRES esp_driver_gpio
    PRIV_REQUIRES esp_timer esp_hw_support esp_rom soc freertos log
)
