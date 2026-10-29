idf_component_register(
    SRCS "src/spectral_sensor_if.c"
         "src/as7341.c"
         "src/as7343.c"
    INCLUDE_DIRS "inc"
    REQUIRES hal_i2c common esp_timer
    PRIV_REQUIRES driver
)