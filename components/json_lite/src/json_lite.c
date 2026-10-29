#include "json_lite.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>

/* ================================================================== */
/* Parser                                                             */
/* ================================================================== */

typedef struct { const char *p, *end; } cur_t;

static void ws(cur_t *c)
{
    while (c->p < c->end && (*c->p == ' ' || *c->p == '\t' || *c->p == '\r' || *c->p == '\n')) c->p++;
}

/* Lee un string JSON a dst (truncando a cap-1). false si esta mal formado. */
static bool read_string(cur_t *c, char *dst, size_t cap)
{
    if (c->p >= c->end || *c->p != '"') return false;
    c->p++;
    size_t n = 0;
    while (c->p < c->end && *c->p != '"') {
        char ch = *c->p++;
        if (ch == '\\') {
            if (c->p >= c->end) return false;
            char e = *c->p++;
            switch (e) {
            case 'n': ch = '\n'; break;
            case 't': ch = '\t'; break;
            case 'r': ch = '\r'; break;
            case 'b': ch = '\b'; break;
            case 'f': ch = '\f'; break;
            case '"': case '\\': case '/': ch = e; break;
            case 'u': {
                if (c->end - c->p < 4) return false;
                unsigned v = 0;
                for (int i = 0; i < 4; i++) {
                    char h = *c->p++;
                    v <<= 4;
                    if (h >= '0' && h <= '9') v |= (unsigned)(h - '0');
                    else if (h >= 'a' && h <= 'f') v |= (unsigned)(h - 'a' + 10);
                    else if (h >= 'A' && h <= 'F') v |= (unsigned)(h - 'A' + 10);
                    else return false;
                }
                /* UTF-8 (solo BMP; los sustitutos se reemplazan por '?') */
                char tmp[3]; size_t tl;
                if (v < 0x80) { tmp[0] = (char)v; tl = 1; }
                else if (v < 0x800) { tmp[0] = (char)(0xC0 | (v >> 6)); tmp[1] = (char)(0x80 | (v & 0x3F)); tl = 2; }
                else if (v >= 0xD800 && v <= 0xDFFF) { tmp[0] = '?'; tl = 1; }
                else { tmp[0] = (char)(0xE0 | (v >> 12)); tmp[1] = (char)(0x80 | ((v >> 6) & 0x3F)); tmp[2] = (char)(0x80 | (v & 0x3F)); tl = 3; }
                for (size_t i = 0; i < tl; i++) if (n + 1 < cap) dst[n++] = tmp[i];
                continue;
            }
            default: return false;
            }
        }
        if (n + 1 < cap) dst[n++] = ch;   /* exceso: se descarta (truncado) */
    }
    if (c->p >= c->end) return false;     /* falta la comilla de cierre */
    c->p++;
    dst[n] = '\0';
    return true;
}

static bool match_word(cur_t *c, const char *w)
{
    size_t l = strlen(w);
    if ((size_t)(c->end - c->p) < l || strncmp(c->p, w, l) != 0) return false;
    c->p += l;
    return true;
}

bool jl_parse(const char *s, size_t len, jl_obj_t *out)
{
    if (!s || !out) return false;
    memset(out, 0, sizeof(*out));

    cur_t c = { s, s + len };
    ws(&c);
    if (c.p >= c.end || *c.p != '{') return false;
    c.p++;

    out->cap = 16;
    out->items = calloc(out->cap, sizeof(jl_item_t));
    if (!out->items) return false;

    ws(&c);
    if (c.p < c.end && *c.p == '}') { c.p++; goto done; }

    for (;;) {
        ws(&c);
        char key[JSON_LITE_MAX_KEY];
        if (!read_string(&c, key, sizeof(key))) goto fail;
        ws(&c);
        if (c.p >= c.end || *c.p != ':') goto fail;
        c.p++;
        ws(&c);
        if (c.p >= c.end) goto fail;

        if (out->count == out->cap) {
            size_t ncap = out->cap * 2;
            jl_item_t *n = realloc(out->items, ncap * sizeof(jl_item_t));
            if (!n) goto fail;
            memset(n + out->cap, 0, (ncap - out->cap) * sizeof(jl_item_t));
            out->items = n;
            out->cap = ncap;
        }
        jl_item_t *it = &out->items[out->count];
        memset(it, 0, sizeof(*it));
        strncpy(it->key, key, sizeof(it->key) - 1);

        char ch = *c.p;
        if (ch == '"') {
            it->type = JL_STR;
            if (!read_string(&c, it->str, sizeof(it->str))) goto fail;
        } else if (ch == 't') {
            if (!match_word(&c, "true")) goto fail;
            it->type = JL_BOOL; it->num = 1;
        } else if (ch == 'f') {
            if (!match_word(&c, "false")) goto fail;
            it->type = JL_BOOL; it->num = 0;
        } else if (ch == 'n') {
            if (!match_word(&c, "null")) goto fail;
            it->type = JL_NULL;
        } else if (ch == '-' || (ch >= '0' && ch <= '9')) {
            char tmp[32];
            size_t n = 0;
            while (c.p < c.end && n < sizeof(tmp) - 1 &&
                   (*c.p == '-' || *c.p == '+' || *c.p == '.' || *c.p == 'e' || *c.p == 'E' ||
                    (*c.p >= '0' && *c.p <= '9'))) {
                tmp[n++] = *c.p++;
            }
            tmp[n] = '\0';
            char *endp = NULL;
            double v = strtod(tmp, &endp);
            if (endp == tmp || *endp != '\0' || isnan(v) || isinf(v)) goto fail;
            it->type = JL_NUM; it->num = v;
        } else {
            goto fail;   /* objetos / arreglos anidados no soportados */
        }
        out->count++;

        ws(&c);
        if (c.p >= c.end) goto fail;
        if (*c.p == ',') { c.p++; continue; }
        if (*c.p == '}') { c.p++; break; }
        goto fail;
    }

done:
    ws(&c);
    if (c.p != c.end) goto fail;   /* basura despues del objeto */
    return true;

fail:
    jl_free(out);
    return false;
}

void jl_free(jl_obj_t *o)
{
    if (!o) return;
    free(o->items);
    memset(o, 0, sizeof(*o));
}

const jl_item_t *jl_find(const jl_obj_t *o, const char *key)
{
    if (!o || !key) return NULL;
    for (size_t i = 0; i < o->count; i++) {
        if (strcmp(o->items[i].key, key) == 0) return &o->items[i];
    }
    return NULL;
}

bool jl_get_num(const jl_obj_t *o, const char *key, double *out)
{
    const jl_item_t *it = jl_find(o, key);
    if (!it || (it->type != JL_NUM && it->type != JL_BOOL)) return false;
    if (out) *out = it->num;
    return true;
}

bool jl_get_str(const jl_obj_t *o, const char *key, const char **out)
{
    const jl_item_t *it = jl_find(o, key);
    if (!it || it->type != JL_STR) return false;
    if (out) *out = it->str;
    return true;
}

bool jl_get_bool(const jl_obj_t *o, const char *key, bool *out)
{
    const jl_item_t *it = jl_find(o, key);
    if (!it || (it->type != JL_BOOL && it->type != JL_NUM)) return false;
    if (out) *out = it->num != 0;
    return true;
}

/* ================================================================== */
/* Escritor                                                           */
/* ================================================================== */

static void put(jw_t *w, const char *s, size_t n)
{
    if (w->overflow) return;
    if (w->len + n + 1 > w->cap) { w->overflow = true; if (w->cap) w->buf[w->len] = '\0'; return; }
    memcpy(w->buf + w->len, s, n);
    w->len += n;
    w->buf[w->len] = '\0';
}

static void putc_(jw_t *w, char c) { put(w, &c, 1); }

/* Coma antes de un valor/clave si ya hubo uno en este nivel. */
static void sep(jw_t *w)
{
    if (w->depth == 0) return;
    uint8_t bit = (uint8_t)(1u << ((w->depth - 1) & 7));
    if (w->need_comma & bit) putc_(w, ',');
    w->need_comma |= bit;
}

void jw_init(jw_t *w, char *buf, size_t cap)
{
    memset(w, 0, sizeof(*w));
    w->buf = buf;
    w->cap = cap;
    if (cap) buf[0] = '\0';
}

static void open_(jw_t *w, char c)
{
    sep(w);
    putc_(w, c);
    if (w->depth < 8) {
        w->depth++;
        w->need_comma &= (uint8_t)~(1u << ((w->depth - 1) & 7));
    }
}

static void close_(jw_t *w, char c)
{
    if (w->depth > 0) w->depth--;
    putc_(w, c);
}

void jw_obj_begin(jw_t *w) { open_(w, '{'); }
void jw_obj_end(jw_t *w)   { close_(w, '}'); }
void jw_arr_begin(jw_t *w) { open_(w, '['); }
void jw_arr_end(jw_t *w)   { close_(w, ']'); }

static void put_escaped(jw_t *w, const char *s)
{
    putc_(w, '"');
    for (; s && *s; s++) {
        unsigned char c = (unsigned char)*s;
        switch (c) {
        case '"':  put(w, "\\\"", 2); break;
        case '\\': put(w, "\\\\", 2); break;
        case '\n': put(w, "\\n", 2); break;
        case '\r': put(w, "\\r", 2); break;
        case '\t': put(w, "\\t", 2); break;
        default:
            if (c < 0x20) { char t[8]; int n = snprintf(t, sizeof(t), "\\u%04x", c); put(w, t, (size_t)n); }
            else putc_(w, (char)c);
        }
    }
    putc_(w, '"');
}

/* Una clave deja el nivel "sin coma pendiente" para que el valor no la repita. */
void jw_key(jw_t *w, const char *key)
{
    sep(w);
    put_escaped(w, key);
    putc_(w, ':');
    if (w->depth > 0) w->need_comma &= (uint8_t)~(1u << ((w->depth - 1) & 7));
}

/* Despues de un valor de objeto hay que marcar coma pendiente. */
static void mark(jw_t *w)
{
    if (w->depth > 0) w->need_comma |= (uint8_t)(1u << ((w->depth - 1) & 7));
}

/* Para valores dentro de un arreglo se pone la coma antes; dentro de un objeto
 * (justo tras jw_key) no hay que ponerla. Se distingue por need_comma. */
void jw_num(jw_t *w, double v)
{
    char t[40];
    int n;
    if (v == floor(v) && fabs(v) < 1e15) n = snprintf(t, sizeof(t), "%.0f", v);
    else n = snprintf(t, sizeof(t), "%.6g", v);
    if (w->need_comma & (uint8_t)(1u << ((w->depth ? w->depth - 1 : 0) & 7))) putc_(w, ',');
    put(w, t, (size_t)n);
    mark(w);
}

void jw_i64(jw_t *w, int64_t v)
{
    char t[24];
    int n = snprintf(t, sizeof(t), "%lld", (long long)v);
    if (w->need_comma & (uint8_t)(1u << ((w->depth ? w->depth - 1 : 0) & 7))) putc_(w, ',');
    put(w, t, (size_t)n);
    mark(w);
}

void jw_bool(jw_t *w, bool v)
{
    if (w->need_comma & (uint8_t)(1u << ((w->depth ? w->depth - 1 : 0) & 7))) putc_(w, ',');
    put(w, v ? "true" : "false", v ? 4 : 5);
    mark(w);
}

void jw_str(jw_t *w, const char *s)
{
    if (w->need_comma & (uint8_t)(1u << ((w->depth ? w->depth - 1 : 0) & 7))) putc_(w, ',');
    put_escaped(w, s ? s : "");
    mark(w);
}

void jw_raw(jw_t *w, const char *s)
{
    if (w->need_comma & (uint8_t)(1u << ((w->depth ? w->depth - 1 : 0) & 7))) putc_(w, ',');
    put(w, s, strlen(s));
    mark(w);
}

void jw_u16_arr(jw_t *w, const uint16_t *v, size_t n)
{
    jw_arr_begin(w);
    for (size_t i = 0; i < n; i++) jw_num(w, v[i]);
    jw_arr_end(w);
}

void jw_kv_num(jw_t *w, const char *k, double v)   { jw_key(w, k); jw_num(w, v); }
void jw_kv_i64(jw_t *w, const char *k, int64_t v)  { jw_key(w, k); jw_i64(w, v); }
void jw_kv_bool(jw_t *w, const char *k, bool v)    { jw_key(w, k); jw_bool(w, v); }
void jw_kv_str(jw_t *w, const char *k, const char *v) { jw_key(w, k); jw_str(w, v); }

bool jw_ok(const jw_t *w) { return !w->overflow; }
