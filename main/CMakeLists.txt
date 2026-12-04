idf_component_register(
    SRCS "src/main.c"
    INCLUDE_DIRS "inc"
    REQUIRES
        nvs_flash
        esp_system
        espressif__mdns
        hal_i2c
        app_settings
        led_ctrl
        calibration
        console_cli
        ip_announce
        esp_driver_gpio
        sensor_hub
        study_engine
        wifi_manager
        web_server
)
