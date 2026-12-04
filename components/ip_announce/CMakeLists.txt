idf_component_register(
    SRCS "src/ip_announce.c"
    INCLUDE_DIRS "inc"
    PRIV_REQUIRES console_cli wifi_manager web_server app_settings lwip esp_netif
)
