idf_component_register(
    SRCS "src/console_cli.c"
    INCLUDE_DIRS "inc"
    PRIV_REQUIRES console esp_system esp_hw_support app_settings led_ctrl sensor_hub calibration meas_log meas_run json_lite
                  study_engine wifi_manager common
)
