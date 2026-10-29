idf_component_register(
    SRCS "src/study_engine.c"
    INCLUDE_DIRS "inc"
    REQUIRES app_settings sensor_hub led_ctrl common
)
