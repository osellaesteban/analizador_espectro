idf_component_register(
    SRCS "src/meas_run.c"
    INCLUDE_DIRS "inc"
    REQUIRES meas_log
    PRIV_REQUIRES app_settings led_ctrl sensor_hub study_engine common
)
