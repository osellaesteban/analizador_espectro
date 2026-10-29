#ifndef JSON_LITE_H
#define JSON_LITE_H

/*
 * json_lite: parser de objetos JSON *planos* (clave -> numero | texto | bool)
 * y escritor con escape. Sin dependencias; pensado para la API del analizador.
 * Las claves pueden contener puntos ("led.freq_hz"): son literales.
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define JSON_LITE_MAX_KEY  40
#define JSON_LITE_MAX_STR  64   /* incluye el terminador */

typedef enum { JL_NUM = 0, JL_STR, JL_BOOL, JL_NULL } jl_type_t;

typedef struct {
    char      key[JSON_LITE_MAX_KEY];
    jl_type_t type;
    double    num;                       /* JL_NUM, y 0/1 para JL_BOOL */
    char      str[JSON_LITE_MAX_STR];    /* JL_STR (truncado) */
} jl_item_t;

typedef struct {
    jl_item_t *items;
    size_t     count;
    size_t     cap;
} jl_obj_t;

/* Parsea un objeto plano. Devuelve true si es valido (anidados -> false). */
bool jl_parse(const char *s, size_t len, jl_obj_t *out);
void jl_free(jl_obj_t *o);

const jl_item_t *jl_find(const jl_obj_t *o, const char *key);
bool jl_get_num(const jl_obj_t *o, const char *key, double *out);   /* num o bool */
bool jl_get_str(const jl_obj_t *o, const char *key, const char **out);
bool jl_get_bool(const jl_obj_t *o, const char *key, bool *out);    /* bool, o num != 0 */

/* ------------------------------------------------------------------ */
/* Escritor                                                           */
/* ------------------------------------------------------------------ */
typedef struct {
    char  *buf;
    size_t cap;
    size_t len;
    bool   overflow;
    uint8_t depth;
    uint8_t need_comma;   /* bit por nivel (hasta 8) */
} jw_t;

void jw_init(jw_t *w, char *buf, size_t cap);
void jw_obj_begin(jw_t *w);
void jw_obj_end(jw_t *w);
void jw_arr_begin(jw_t *w);
void jw_arr_end(jw_t *w);
void jw_key(jw_t *w, const char *key);              /* dentro de un objeto */
void jw_num(jw_t *w, double v);                      /* entero si no tiene decimales */
void jw_i64(jw_t *w, int64_t v);
void jw_u16_arr(jw_t *w, const uint16_t *v, size_t n);
void jw_bool(jw_t *w, bool v);
void jw_str(jw_t *w, const char *s);
void jw_raw(jw_t *w, const char *s);                 /* fragmento ya valido */

/* Atajos clave+valor */
void jw_kv_num(jw_t *w, const char *k, double v);
void jw_kv_i64(jw_t *w, const char *k, int64_t v);
void jw_kv_bool(jw_t *w, const char *k, bool v);
void jw_kv_str(jw_t *w, const char *k, const char *v);

/* true si no hubo desborde del buffer (la salida queda terminada en NUL). */
bool jw_ok(const jw_t *w);

#endif /* JSON_LITE_H */
