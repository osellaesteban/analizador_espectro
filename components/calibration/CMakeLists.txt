idf_component_register(
    SRCS "src/calib_store.c"
         "src/calib_led.c"
         "src/calib_sensor.c"
    INCLUDE_DIRS "inc"
    REQUIRES app_settings led_ctrl common
    PRIV_REQUIRES sensor_hub study_engine esp_partition
)
