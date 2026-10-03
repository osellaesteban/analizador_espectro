idf_component_register(
    SRCS 
        "src/main.c"
    INCLUDE_DIRS 
        "inc"
    REQUIRES 
        nvs_flash
        hal_i2c
        common
        spectral_sensors
        wifi_manager
        web_server
)

#idf_component_register(SRCS "main.c"
#                    INCLUDE_DIRS "."
#                    REQUIRES driver esp_driver_ledc esp_driver_i2c esp_wifi esp_event nvs_flash esp_http_server mdns)