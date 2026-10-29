#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "i2c_master_mgr.h"
#include "spectral_sensor_if.h"
#include "as7343.h"

static const char *TAG = "AS7343_DRIVER";

/* Datos privados por instancia (dev->priv_data). */
typedef struct {
    AS7343_SmuxMode_t smux_mode;
    uint8_t  atime;
    uint16_t astep;
} as7343_priv_t;

/* ------------------------------------------------------------------ */
/* Helpers I2C                                                        */
/* ------------------------------------------------------------------ */

static inline as7343_priv_t *priv(spectral_sensor_dev_t *dev)
{
    return (as7343_priv_t *)dev->priv_data;
}

static inline bool dev_valid(const spectral_sensor_dev_t *dev)
{
    return dev && dev->i2c_dev_handle && dev->priv_data;
}

static esp_err_t rd(spectral_sensor_dev_t *dev, uint8_t reg, uint8_t *val)
{
    return hal_i2c_read_reg_stop(dev->i2c_dev_handle, reg, val, 1);
}

static esp_err_t wr(spectral_sensor_dev_t *dev, uint8_t reg, uint8_t val)
{
    return hal_i2c_write_reg(dev->i2c_dev_handle, reg, val);
}

/* Read-modify-write: reg = (reg & ~mask) | (value & mask) */
static esp_err_t update_bits(spectral_sensor_dev_t *dev, uint8_t reg, uint8_t mask, uint8_t value)
{
    uint8_t v = 0;
    esp_err_t ret = rd(dev, reg, &v);
    if (ret != ESP_OK) return ret;
    v = (uint8_t)((v & ~mask) | (value & mask));
    return wr(dev, reg, v);
}

static uint8_t smux_cycles(AS7343_SmuxMode_t mode)
{
    switch (mode) {
    case AS7343_SMUX_MODE_6CH:  return 1;
    case AS7343_SMUX_MODE_12CH: return 2;
    default:                    return 3;
    }
}

/* Volcado de registros para diagnostico. */
static void as7343_dump(spectral_sensor_dev_t *dev, const char *why)
{
    uint8_t en = 0xFF, st = 0xFF, st2 = 0xFF, st4 = 0xFF, cfg0 = 0xFF, cfg1 = 0xFF, cfg6 = 0xFF, cfg20 = 0xFF, at = 0xFF;
    rd(dev, AS7343_REG_ENABLE, &en);   rd(dev, AS7343_REG_STATUS, &st);
    rd(dev, AS7343_REG_STATUS2, &st2); rd(dev, AS7343_REG_STATUS4, &st4);
    rd(dev, AS7343_REG_CFG0, &cfg0);   rd(dev, AS7343_REG_CFG1, &cfg1);
    rd(dev, AS7343_REG_CFG6, &cfg6);   rd(dev, AS7343_REG_CFG20, &cfg20);
    rd(dev, AS7343_REG_ATIME, &at);
    ESP_LOGW(TAG, "[%s] mux=%u ENABLE=%02X STATUS=%02X STATUS2=%02X STATUS4=%02X CFG0=%02X CFG1=%02X CFG6=%02X CFG20=%02X ATIME=%02X",
             why, (unsigned)dev->mux_channel, en, st, st2, st4, cfg0, cfg1, cfg6, cfg20, at);
}

/* ------------------------------------------------------------------ */
/* Secuencia de inicio                                                */
/* ------------------------------------------------------------------ */

/* Ejecuta el comando "ROM code initialization of SMUX" y espera su fin. */
static esp_err_t as7343_init_smux(spectral_sensor_dev_t *dev)
{
    esp_err_t ret = update_bits(dev, AS7343_REG_CFG6, AS7343_CFG6_SMUX_CMD_MASK,
                                AS7343_SMUX_CMD_ROM_INIT << 3);
    if (ret != ESP_OK) return ret;

    ret = update_bits(dev, AS7343_REG_ENABLE, AS7343_ENABLE_SMUXEN, AS7343_ENABLE_SMUXEN);
    if (ret != ESP_OK) return ret;

    /* SMUXEN se limpia solo cuando el comando termino. */
    for (int i = 0; i < 50; i++) {
        uint8_t en = 0;
        vTaskDelay(pdMS_TO_TICKS(10));
        if (rd(dev, AS7343_REG_ENABLE, &en) == ESP_OK && !(en & AS7343_ENABLE_SMUXEN)) {
            return ESP_OK;
        }
    }
    ESP_LOGE(TAG, "Timeout en la inicializacion del SMUX");
    return ESP_ERR_TIMEOUT;
}

static esp_err_t as7343_init_impl(spectral_sensor_dev_t *dev)
{
    if (!dev_valid(dev)) return ESP_ERR_INVALID_ARG;

    /* Secuencia identica a la del driver operativo (as7343_test). */
    /* 1. Lectura de ID (informativa) */
    uint8_t id = 0;
    esp_err_t ret = rd(dev, AS7343_REG_ID, &id);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "AS7343 no responde en el canal %u del MUX (%s)",
                 (unsigned)dev->mux_channel, esp_err_to_name(ret));
        return ret;
    }
    ESP_LOGI(TAG, "AS7343 ID(0x5A)=0x%02X (canal MUX %u)", id, (unsigned)dev->mux_channel);

    /* 2. Reset por software y espera de INT_BUSY = 0 */
    ret = wr(dev, AS7343_REG_CONTROL, AS7343_CONTROL_SW_RESET);
    if (ret != ESP_OK) return ret;
    vTaskDelay(pdMS_TO_TICKS(10));
    for (int i = 0; i < 50; i++) {
        uint8_t st4 = 0;
        if (rd(dev, AS7343_REG_STATUS4, &st4) == ESP_OK && !(st4 & AS7343_STATUS4_INT_BUSY)) break;
        vTaskDelay(pdMS_TO_TICKS(1));
    }

    /* PON, banco 0, PON (con las mismas esperas que el operativo) */
    ret = wr(dev, AS7343_REG_ENABLE, AS7343_ENABLE_PON);
    if (ret != ESP_OK) return ret;
    vTaskDelay(pdMS_TO_TICKS(10));
    ret = update_bits(dev, AS7343_REG_CFG0, AS7343_CFG0_REG_BANK, 0);
    if (ret != ESP_OK) return ret;
    vTaskDelay(pdMS_TO_TICKS(10));
    ret = wr(dev, AS7343_REG_ENABLE, AS7343_ENABLE_PON);
    if (ret != ESP_OK) return ret;
    vTaskDelay(pdMS_TO_TICKS(10));

    /* Medicion espectral detenida antes del SMUX */
    ret = as7343_disable_spectral(dev);
    if (ret != ESP_OK) return ret;

    /* 3. SMUX con la configuracion de ROM (SP_EN debe estar en 0). */
    ret = as7343_init_smux(dev);
    if (ret != ESP_OK) return ret;

    ESP_LOGI(TAG, "AS7343 inicializado");
    return ESP_OK;
}

/* ------------------------------------------------------------------ */
/* Configuracion y control                                            */
/* ------------------------------------------------------------------ */

esp_err_t as7343_disable_spectral(spectral_sensor_dev_t *dev)
{
    if (!dev_valid(dev)) return ESP_ERR_INVALID_ARG;
    return update_bits(dev, AS7343_REG_ENABLE, AS7343_ENABLE_SP_EN, 0);
}

esp_err_t as7343_enable_spectral(spectral_sensor_dev_t *dev)
{
    if (!dev_valid(dev)) return ESP_ERR_INVALID_ARG;
    return update_bits(dev, AS7343_REG_ENABLE,
                       AS7343_ENABLE_PON | AS7343_ENABLE_SP_EN,
                       AS7343_ENABLE_PON | AS7343_ENABLE_SP_EN);
}

esp_err_t as7343_restart(spectral_sensor_dev_t *dev)
{
    esp_err_t ret = as7343_disable_spectral(dev);
    if (ret != ESP_OK) return ret;
    return as7343_enable_spectral(dev);
}

esp_err_t as7343_set_smux_mode(spectral_sensor_dev_t *dev, AS7343_SmuxMode_t mode)
{
    if (!dev_valid(dev)) return ESP_ERR_INVALID_ARG;
    if (mode != AS7343_SMUX_MODE_6CH && mode != AS7343_SMUX_MODE_12CH &&
        mode != AS7343_SMUX_MODE_18CH) {
        return ESP_ERR_INVALID_ARG;
    }

    esp_err_t ret = update_bits(dev, AS7343_REG_CFG20, AS7343_CFG20_AUTO_SMUX_MASK,
                                (uint8_t)(mode << AS7343_CFG20_AUTO_SMUX_SHIFT));
    if (ret == ESP_OK) priv(dev)->smux_mode = mode;
    return ret;
}

esp_err_t as7343_set_config(spectral_sensor_dev_t *dev, AS7343_Gain_t gain,
                            uint8_t atime, uint16_t astep)
{
    if (!dev_valid(dev) || gain > AS7343_GAIN_2048X) return ESP_ERR_INVALID_ARG;

    /* Los parametros se cambian con la medicion detenida. */
    esp_err_t ret = as7343_disable_spectral(dev);
    if (ret != ESP_OK) return ret;

    ret = wr(dev, AS7343_REG_CFG1, (uint8_t)gain);
    if (ret != ESP_OK) return ret;
    ret = wr(dev, AS7343_REG_ATIME, atime);
    if (ret != ESP_OK) return ret;
    ret = wr(dev, AS7343_REG_ASTEP_L, (uint8_t)(astep & 0xFF));
    if (ret != ESP_OK) return ret;
    ret = wr(dev, AS7343_REG_ASTEP_H, (uint8_t)(astep >> 8));
    if (ret != ESP_OK) return ret;

    uint8_t g = 0xFF;
    if (rd(dev, AS7343_REG_CFG1, &g) == ESP_OK && g != (uint8_t)gain) {
        ESP_LOGW(TAG, "CFG1 leido 0x%02X != escrito 0x%02X", g, (unsigned)gain);
    }

    priv(dev)->atime = atime;
    priv(dev)->astep = astep;

    ESP_LOGI(TAG, "Config: gain=%d ATIME=%u ASTEP=%u", (int)gain, (unsigned)atime, (unsigned)astep);
    return ESP_OK;
}

/* configure() del VTable: config + modo 18CH + arranque de la medicion continua. */
static esp_err_t as7343_config_impl(spectral_sensor_dev_t *dev, const spectral_config_t *cfg)
{
    if (!dev_valid(dev) || !cfg) return ESP_ERR_INVALID_ARG;

    esp_err_t ret = as7343_set_config(dev, (AS7343_Gain_t)cfg->gain, cfg->atime, cfg->astep);
    if (ret != ESP_OK) return ret;

    ret = as7343_set_smux_mode(dev, AS7343_SMUX_MODE_18CH);
    if (ret != ESP_OK) return ret;

    ret = as7343_enable_spectral(dev);
    if (ret != ESP_OK) return ret;

    as7343_dump(dev, "configurado");
    return ESP_OK;
}

/* ------------------------------------------------------------------ */
/* Lectura                                                            */
/* ------------------------------------------------------------------ */

uint8_t as7343_is_data_ready(spectral_sensor_dev_t *dev)
{
    uint8_t st2 = 0;
    if (!dev_valid(dev) || rd(dev, AS7343_REG_STATUS2, &st2) != ESP_OK) return 0;
    return (st2 & AS7343_STATUS2_AVALID) ? 1 : 0;
}

/* Timeout maximo para una medicion completa:
 * cycles * (ATIME+1) * (ASTEP+1) * 2.78 us, con margen x2 + 100 ms. */
static uint32_t as7343_timeout_ms(spectral_sensor_dev_t *dev)
{
    as7343_priv_t *p = priv(dev);
    uint64_t us = (uint64_t)smux_cycles(p->smux_mode) *
                  ((uint64_t)p->atime + 1) * ((uint64_t)p->astep + 1) * 278 / 100;
    return (uint32_t)(us / 1000) * 2 + 100;
}

esp_err_t as7343_read_raw(spectral_sensor_dev_t *dev, uint16_t *buf,
                          uint8_t max_len, uint8_t *out_count)
{
    if (!dev_valid(dev) || !buf) return ESP_ERR_INVALID_ARG;

    const uint8_t n = (uint8_t)(smux_cycles(priv(dev)->smux_mode) * 6);
    if (max_len < n) return ESP_ERR_INVALID_SIZE;

    /* 1. Esperar AVALID (la medicion corre en forma continua desde SP_EN=1). */
    const uint32_t timeout_ms = as7343_timeout_ms(dev);
    uint32_t waited = 0;
    while (!as7343_is_data_ready(dev)) {
        if (waited >= timeout_ms) {
            ESP_LOGW(TAG, "Timeout esperando AVALID (%u ms)", (unsigned)timeout_ms);
            as7343_dump(dev, "timeout");
            return ESP_ERR_TIMEOUT;
        }
        vTaskDelay(pdMS_TO_TICKS(10));
        waited += 10;
    }

    /* 2. ASTATUS debe leerse antes que los datos: traba el set y refresca AVALID. */
    uint8_t astatus = 0;
    esp_err_t ret = rd(dev, AS7343_REG_ASTATUS, &astatus);
    if (ret != ESP_OK) return ret;

    /* 3. Rafaga de n*2 bytes desde CH0_DATA_L. */
    uint8_t raw[AS7343_RAW_CHANNELS * 2];
    ret = hal_i2c_read_reg_stop(dev->i2c_dev_handle, AS7343_REG_DATA_START, raw, (size_t)n * 2);
    if (ret != ESP_OK) return ret;

    for (uint8_t i = 0; i < n; i++) {
        buf[i] = (uint16_t)(raw[2 * i] | (raw[2 * i + 1] << 8));
    }
    if (astatus & AS7343_ASTATUS_ASAT) {
        ESP_LOGW(TAG, "Sensor saturado (ASAT): reducir ganancia o integracion");
    }
    if (out_count) *out_count = n;
    return ESP_OK;
}

/* read_channels() del VTable. */
static esp_err_t as7343_read_impl(spectral_sensor_dev_t *dev, uint16_t *buf,
                                  uint8_t max_len, uint8_t *out_count)
{
    return as7343_read_raw(dev, buf, max_len, out_count);
}

esp_err_t as7343_read_all_channels(spectral_sensor_dev_t *dev, AS7343_Readings_t *r)
{
    if (!dev_valid(dev) || !r) return ESP_ERR_INVALID_ARG;
    if (priv(dev)->smux_mode != AS7343_SMUX_MODE_18CH) return ESP_ERR_INVALID_STATE;

    uint16_t b[AS7343_RAW_CHANNELS];
    uint8_t n = 0;
    esp_err_t ret = as7343_read_raw(dev, b, AS7343_RAW_CHANNELS, &n);
    if (ret != ESP_OK) return ret;

    r->ch_FZ = b[AS7343_RAW_FZ];   r->ch_FY = b[AS7343_RAW_FY];
    r->ch_FXL = b[AS7343_RAW_FXL]; r->ch_NIR = b[AS7343_RAW_NIR];
    r->vis_1 = b[AS7343_RAW_VIS_1]; r->fd_1 = b[AS7343_RAW_FD_1];
    r->ch_F2 = b[AS7343_RAW_F2];   r->ch_F3 = b[AS7343_RAW_F3];
    r->ch_F4 = b[AS7343_RAW_F4];   r->ch_F6 = b[AS7343_RAW_F6];
    r->vis_2 = b[AS7343_RAW_VIS_2]; r->fd_2 = b[AS7343_RAW_FD_2];
    r->ch_F1 = b[AS7343_RAW_F1];   r->ch_F7 = b[AS7343_RAW_F7];
    r->ch_F8 = b[AS7343_RAW_F8];   r->ch_F5 = b[AS7343_RAW_F5];
    r->vis_3 = b[AS7343_RAW_VIS_3]; r->fd_3 = b[AS7343_RAW_FD_3];
    return ESP_OK;
}

void as7343_sort_channels(const uint16_t raw[AS7343_RAW_CHANNELS],
                          uint16_t sorted[AS7343_SORTED_CHANNELS])
{
    sorted[AS7343_SORT_F1]    = raw[AS7343_RAW_F1];
    sorted[AS7343_SORT_F2]    = raw[AS7343_RAW_F2];
    sorted[AS7343_SORT_FZ]    = raw[AS7343_RAW_FZ];
    sorted[AS7343_SORT_F3]    = raw[AS7343_RAW_F3];
    sorted[AS7343_SORT_F4]    = raw[AS7343_RAW_F4];
    sorted[AS7343_SORT_F5]    = raw[AS7343_RAW_F5];
    sorted[AS7343_SORT_FY]    = raw[AS7343_RAW_FY];
    sorted[AS7343_SORT_FXL]   = raw[AS7343_RAW_FXL];
    sorted[AS7343_SORT_F6]    = raw[AS7343_RAW_F6];
    sorted[AS7343_SORT_F7]    = raw[AS7343_RAW_F7];
    sorted[AS7343_SORT_F8]    = raw[AS7343_RAW_F8];
    sorted[AS7343_SORT_NIR]   = raw[AS7343_RAW_NIR];
    sorted[AS7343_SORT_CLR_1] = raw[AS7343_RAW_VIS_1];
    sorted[AS7343_SORT_CLR_2] = raw[AS7343_RAW_VIS_2];
}

void as7343_print_report(const AS7343_Readings_t *r)
{
    if (!r) return;
    printf("F1:%u F2:%u F3:%u F4:%u F5:%u F6:%u F7:%u F8:%u ",
           r->ch_F1, r->ch_F2, r->ch_F3, r->ch_F4,
           r->ch_F5, r->ch_F6, r->ch_F7, r->ch_F8);
    printf("FZ:%u FY:%u FXL:%u NIR:%u CLEAR:%u FD:%u\r\n",
           r->ch_FZ, r->ch_FY, r->ch_FXL, r->ch_NIR, r->vis_1, r->fd_1);
}

/* ------------------------------------------------------------------ */
/* Alta / baja de la instancia                                        */
/* ------------------------------------------------------------------ */

static const spectral_sensor_ops_t as7343_ops = {
    .init          = as7343_init_impl,
    .configure     = as7343_config_impl,
    .read_channels = as7343_read_impl,
};

esp_err_t as7343_create(spectral_sensor_dev_t *dev, void *i2c_dev_handle, uint8_t mux_channel)
{
    if (!dev) return ESP_ERR_INVALID_ARG;

    as7343_priv_t *p = calloc(1, sizeof(*p));
    if (!p) return ESP_ERR_NO_MEM;
    p->smux_mode = AS7343_SMUX_MODE_18CH;
    p->atime = 29;
    p->astep = 599;

    dev->ops = &as7343_ops;
    dev->i2c_dev_handle = i2c_dev_handle;
    dev->mux_channel = mux_channel;
    dev->priv_data = p;
    return ESP_OK;
}

esp_err_t as7343_destroy(spectral_sensor_dev_t *dev)
{
    if (!dev) return ESP_ERR_INVALID_ARG;
    if (dev->i2c_dev_handle) (void)wr(dev, AS7343_REG_ENABLE, 0x00);
    free(dev->priv_data);
    dev->priv_data = NULL;
    return ESP_OK;
}
