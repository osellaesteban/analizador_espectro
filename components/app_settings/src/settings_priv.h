#ifndef SETTINGS_PRIV_H
#define SETTINGS_PRIV_H

#include "nvs.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

/* Handle NVS y mutex compartidos entre app_settings.c y study_store.c */
extern nvs_handle_t      g_nvs;
extern SemaphoreHandle_t g_nvs_lock;

#endif
