idf_component_register(
    SRCS "src/app_settings.c"
         "src/study_store.c"
    INCLUDE_DIRS "inc"
    REQUIRES json_lite common nvs_flash esp_hw_support
)
