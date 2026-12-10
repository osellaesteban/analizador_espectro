idf_component_register(
    SRCS "src/web_server.c"
    INCLUDE_DIRS "inc"
    # La interfaz web se embebe en el binario (terminada en NUL): simbolos _binary_<archivo>_start
    EMBED_TXTFILES "www/index.html" "www/app.js" "www/calib.js" "www/barridos.js" "www/app.css"
    REQUIRES esp_http_server
    PRIV_REQUIRES calibration meas_log meas_run app_settings json_lite led_ctrl sensor_hub study_engine wifi_manager common esp_timer
)
