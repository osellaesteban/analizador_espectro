idf_component_register(
    SRCS "src/led_ctrl.c"
    INCLUDE_DIRS "inc"
    REQUIRES app_settings
    PRIV_REQUIRES esp_driver_ledc esp_driver_gpio
)
