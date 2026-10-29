idf_component_register(
    SRCS "src/sensor_hub.c"
    INCLUDE_DIRS "inc"
    REQUIRES hal_i2c spectral_sensors app_settings common
    PRIV_REQUIRES esp_driver_i2c
)
