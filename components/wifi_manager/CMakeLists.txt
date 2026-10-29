idf_component_register(
    SRCS "src/wifi_manager.c"
    INCLUDE_DIRS "inc"
    REQUIRES app_settings
    PRIV_REQUIRES esp_wifi esp_event esp_netif
)
