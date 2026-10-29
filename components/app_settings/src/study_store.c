#include "app_settings.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "esp_log.h"
#include "settings_priv.h"

static const char *TAG = "STUDY_STORE";

typedef struct {
    bool         used;
    study_info_t info;
} slot_t;

static slot_t   s_slots[STUDY_RING];
static uint32_t s_next_id = 1;

static void slot_key(int i, char *k, size_t n) { snprintf(k, n, "st_%d", i); }

static void fill_info(study_info_t *in, const study_t *s)
{
    memset(in, 0, sizeof(*in));
    in->id = s->id;
    in->ts = s->ts;
    in->steps = s->n_steps;
    strlcpy(in->name, s->name, sizeof(in->name));
    strlcpy(in->note, s->note, sizeof(in->note));
}

static int find_slot(uint32_t id)
{
    for (int i = 0; i < STUDY_RING; i++) if (s_slots[i].used && s_slots[i].info.id == id) return i;
    return -1;
}

esp_err_t study_store_init(void)
{
    if (!g_nvs) return ESP_ERR_INVALID_STATE;
    study_t *tmp = malloc(sizeof(*tmp));
    if (!tmp) return ESP_ERR_NO_MEM;

    xSemaphoreTake(g_nvs_lock, portMAX_DELAY);
    memset(s_slots, 0, sizeof(s_slots));
    uint32_t max_id = 0;
    for (int i = 0; i < STUDY_RING; i++) {
        char key[8];
        slot_key(i, key, sizeof(key));
        size_t len = sizeof(*tmp);
        if (nvs_get_blob(g_nvs, key, tmp, &len) == ESP_OK && len == sizeof(*tmp) &&
            tmp->id != 0 && (tmp->id % STUDY_RING) == (uint32_t)i && tmp->n_steps <= STUDY_MAX_STEPS) {
            s_slots[i].used = true;
            fill_info(&s_slots[i].info, tmp);
            if (tmp->id > max_id) max_id = tmp->id;
        }
    }
    uint32_t stored = 0;
    nvs_get_u32(g_nvs, "st_next", &stored);
    s_next_id = (stored > max_id ? stored : max_id + 1);
    if (s_next_id == 0) s_next_id = 1;
    xSemaphoreGive(g_nvs_lock);

    free(tmp);
    ESP_LOGI(TAG, "%d estudios guardados, proximo id %u", study_store_count(), (unsigned)s_next_id);
    return ESP_OK;
}

esp_err_t study_store_save(study_t *s)
{
    if (!s || !g_nvs) return ESP_ERR_INVALID_ARG;

    xSemaphoreTake(g_nvs_lock, portMAX_DELAY);
    uint32_t id = s_next_id;
    int slot = (int)(id % STUDY_RING);
    s->id = id;

    char key[8];
    slot_key(slot, key, sizeof(key));
    esp_err_t ret = nvs_set_blob(g_nvs, key, s, sizeof(*s));
    if (ret == ESP_OK) ret = nvs_set_u32(g_nvs, "st_next", id + 1);
    if (ret == ESP_OK) ret = nvs_commit(g_nvs);
    if (ret == ESP_OK) {
        s_next_id = id + 1;
        s_slots[slot].used = true;
        fill_info(&s_slots[slot].info, s);
    } else {
        ESP_LOGE(TAG, "No se pudo guardar el estudio: %s", esp_err_to_name(ret));
    }
    xSemaphoreGive(g_nvs_lock);
    return ret;
}

int study_store_list(study_info_t *out, int max)
{
    int n = 0;
    xSemaphoreTake(g_nvs_lock, portMAX_DELAY);
    for (int i = 0; i < STUDY_RING; i++) if (s_slots[i].used && n < max) out[n++] = s_slots[i].info;
    xSemaphoreGive(g_nvs_lock);
    /* ordenar por id descendente (mas nuevo primero) */
    for (int a = 1; a < n; a++) {
        study_info_t t = out[a];
        int b = a - 1;
        while (b >= 0 && out[b].id < t.id) { out[b + 1] = out[b]; b--; }
        out[b + 1] = t;
    }
    return n;
}

int study_store_count(void)
{
    int n = 0;
    xSemaphoreTake(g_nvs_lock, portMAX_DELAY);
    for (int i = 0; i < STUDY_RING; i++) if (s_slots[i].used) n++;
    xSemaphoreGive(g_nvs_lock);
    return n;
}

esp_err_t study_store_load(uint32_t id, study_t *out)
{
    if (!out) return ESP_ERR_INVALID_ARG;
    esp_err_t ret = ESP_ERR_NOT_FOUND;
    xSemaphoreTake(g_nvs_lock, portMAX_DELAY);
    int i = find_slot(id);
    if (i >= 0) {
        char key[8];
        slot_key(i, key, sizeof(key));
        size_t len = sizeof(*out);
        ret = nvs_get_blob(g_nvs, key, out, &len);
        if (ret == ESP_OK && (len != sizeof(*out) || out->id != id)) ret = ESP_ERR_NOT_FOUND;
    }
    xSemaphoreGive(g_nvs_lock);
    return ret;
}

esp_err_t study_store_delete(uint32_t id)
{
    esp_err_t ret = ESP_ERR_NOT_FOUND;
    xSemaphoreTake(g_nvs_lock, portMAX_DELAY);
    int i = find_slot(id);
    if (i >= 0) {
        char key[8];
        slot_key(i, key, sizeof(key));
        ret = nvs_erase_key(g_nvs, key);
        if (ret == ESP_ERR_NVS_NOT_FOUND) ret = ESP_OK;
        if (ret == ESP_OK) ret = nvs_commit(g_nvs);
        if (ret == ESP_OK) s_slots[i].used = false;
    }
    xSemaphoreGive(g_nvs_lock);
    return ret;
}

esp_err_t study_store_save_blank(const study_t *s)
{
    if (!s || !g_nvs) return ESP_ERR_INVALID_ARG;
    xSemaphoreTake(g_nvs_lock, portMAX_DELAY);
    esp_err_t ret = nvs_set_blob(g_nvs, "blank", s, sizeof(*s));
    if (ret == ESP_OK) ret = nvs_commit(g_nvs);
    xSemaphoreGive(g_nvs_lock);
    return ret;
}

esp_err_t study_store_load_blank(study_t *out)
{
    if (!out || !g_nvs) return ESP_ERR_INVALID_ARG;
    xSemaphoreTake(g_nvs_lock, portMAX_DELAY);
    size_t len = sizeof(*out);
    esp_err_t ret = nvs_get_blob(g_nvs, "blank", out, &len);
    xSemaphoreGive(g_nvs_lock);
    if (ret == ESP_OK && len != sizeof(*out)) return ESP_ERR_NOT_FOUND;
    return ret == ESP_ERR_NVS_NOT_FOUND ? ESP_ERR_NOT_FOUND : ret;
}
