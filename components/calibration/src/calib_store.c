#include "calib_store.h"
#include <stdlib.h>
#include <string.h>
#include "esp_log.h"
#include "esp_partition.h"

static const char *TAG = "CALIB_STORE";

#define SECTOR      4096u
#define MAGIC       0xCA11B0A1u

typedef struct {
    uint32_t magic;
    uint32_t len;
    uint32_t crc;
    uint32_t reserved;
} hdr_t;

/* Disposicion dentro de la particion (192 KB). Multiplos de un sector. */
static const struct { uint32_t off, size; } REG[CAL_REG_COUNT] = {
    [CAL_REG_SENSOR_RAW] = { 0x00000, 0x14000 },    /* 80 KB */
    [CAL_REG_SENSOR_DOC] = { 0x14000, 0x08000 },    /* 32 KB */
    [CAL_REG_LED_DOC]    = { 0x1C000, 0x08000 },    /* 32 KB */
    [CAL_REG_LED_LUT]    = { 0x24000, 0x01000 },    /*  4 KB */
};

static const esp_partition_t *s_part;
static bool s_looked;

static const esp_partition_t *part(void)
{
    if (!s_looked) {
        s_looked = true;
        s_part = esp_partition_find_first(ESP_PARTITION_TYPE_DATA, (esp_partition_subtype_t)0x40, "calib");
        if (!s_part) ESP_LOGW(TAG, "No existe la particion \"calib\": falta partitions.csv en la configuracion");
        else if (s_part->size < REG[CAL_REG_LED_LUT].off + REG[CAL_REG_LED_LUT].size) {
            ESP_LOGE(TAG, "Particion \"calib\" demasiado chica (%u B)", (unsigned)s_part->size);
            s_part = NULL;
        }
    }
    return s_part;
}

static uint32_t crc32(uint32_t crc, const uint8_t *p, size_t n)
{
    crc = ~crc;
    while (n--) {
        crc ^= *p++;
        for (int k = 0; k < 8; k++) crc = (crc >> 1) ^ (0xEDB88320u & (0u - (crc & 1u)));
    }
    return ~crc;
}

bool calib_store_available(void) { return part() != NULL; }

size_t calib_store_capacity(cal_region_t r)
{
    return r < CAL_REG_COUNT ? REG[r].size - sizeof(hdr_t) : 0;
}

static esp_err_t read_hdr(cal_region_t r, hdr_t *h)
{
    const esp_partition_t *p = part();
    if (!p) return ESP_ERR_NOT_FOUND;
    if (r >= CAL_REG_COUNT) return ESP_ERR_INVALID_ARG;
    esp_err_t ret = esp_partition_read(p, REG[r].off, h, sizeof(*h));
    if (ret != ESP_OK) return ret;
    if (h->magic != MAGIC || h->len > calib_store_capacity(r)) return ESP_ERR_NOT_FOUND;
    return ESP_OK;
}

esp_err_t calib_store_size(cal_region_t r, size_t *len)
{
    hdr_t h;
    esp_err_t ret = read_hdr(r, &h);
    if (ret != ESP_OK) return ret;
    /* verificar CRC leyendo por tramos */
    const esp_partition_t *p = part();
    uint8_t buf[256];
    uint32_t crc = 0;
    for (uint32_t o = 0; o < h.len; ) {
        uint32_t n = h.len - o > sizeof(buf) ? sizeof(buf) : h.len - o;
        if (esp_partition_read(p, REG[r].off + sizeof(hdr_t) + o, buf, n) != ESP_OK) return ESP_FAIL;
        crc = crc32(crc, buf, n);
        o += n;
    }
    if (crc != h.crc) return ESP_ERR_NOT_FOUND;
    if (len) *len = h.len;
    return ESP_OK;
}

esp_err_t calib_store_read(cal_region_t r, void *buf, size_t cap, size_t *len)
{
    size_t n = 0;
    esp_err_t ret = calib_store_size(r, &n);
    if (ret != ESP_OK) return ret;
    if (n > cap) return ESP_ERR_INVALID_SIZE;
    ret = esp_partition_read(part(), REG[r].off + sizeof(hdr_t), buf, n);
    if (ret == ESP_OK && len) *len = n;
    return ret;
}

esp_err_t calib_store_read_at(cal_region_t r, size_t off, void *buf, size_t n)
{
    const esp_partition_t *p = part();
    if (!p) return ESP_ERR_NOT_FOUND;
    if (r >= CAL_REG_COUNT || off + n > calib_store_capacity(r)) return ESP_ERR_INVALID_SIZE;
    return esp_partition_read(p, REG[r].off + sizeof(hdr_t) + off, buf, n);
}

esp_err_t calib_store_write(cal_region_t r, const void *data, size_t len)
{
    const esp_partition_t *p = part();
    if (!p) return ESP_ERR_NOT_FOUND;
    if (r >= CAL_REG_COUNT || (len && !data)) return ESP_ERR_INVALID_ARG;
    if (len > calib_store_capacity(r)) return ESP_ERR_INVALID_SIZE;

    /* Se borra solo lo necesario (cabecera + datos), redondeado a sectores. */
    size_t span = sizeof(hdr_t) + len;
    size_t erase = (span + SECTOR - 1) / SECTOR * SECTOR;
    esp_err_t ret = esp_partition_erase_range(p, REG[r].off, erase);
    if (ret != ESP_OK) return ret;

    hdr_t h = { .magic = MAGIC, .len = (uint32_t)len, .crc = crc32(0, data, len), .reserved = 0 };
    if (len) {
        ret = esp_partition_write(p, REG[r].off + sizeof(hdr_t), data, len);
        if (ret != ESP_OK) return ret;
    }
    /* La cabecera va al final: si se corta la energia a mitad, la region queda invalida. */
    return esp_partition_write(p, REG[r].off, &h, sizeof(h));
}

esp_err_t calib_store_erase(cal_region_t r)
{
    const esp_partition_t *p = part();
    if (!p) return ESP_ERR_NOT_FOUND;
    if (r >= CAL_REG_COUNT) return ESP_ERR_INVALID_ARG;
    return esp_partition_erase_range(p, REG[r].off, SECTOR);
}
