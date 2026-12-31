#include "jsonlite.h"
#include <stdlib.h>
#include <string.h>

struct JsonValue {
    JsonType type;
    union {
        gboolean    b;
        double      num;
        char       *str;
        GPtrArray  *arr;
        GHashTable *obj;
    } u;
};

typedef struct {
    const char *p;
    const char *end;
    int         depth;
    gboolean    err;
} Parser;

static void
skip_ws(Parser *ps)
{
    while (ps->p < ps->end) {
        char c = *ps->p;
        if (c == ' ' || c == '\t' || c == '\n' || c == '\r')
            ps->p++;
        else
            break;
    }
}

static JsonValue *parse_value(Parser *ps);

static void
free_value(gpointer data)
{
    json_free((JsonValue *)data);
}

void
json_free(JsonValue *v)
{
    if (!v)
        return;
    switch (v->type) {
    case JSON_STRING:
        g_free(v->u.str);
        break;
    case JSON_ARRAY:
        g_ptr_array_unref(v->u.arr);
        break;
    case JSON_OBJECT:
        g_hash_table_unref(v->u.obj);
        break;
    default:
        break;
    }
    g_free(v);
}

static int
hexval(char c)
{
    if (c >= '0' && c <= '9')
        return c - '0';
    if (c >= 'a' && c <= 'f')
        return c - 'a' + 10;
    if (c >= 'A' && c <= 'F')
        return c - 'A' + 10;
    return -1;
}

static gboolean
parse_hex4(Parser *ps, guint *out)
{
    if (ps->end - ps->p < 4)
        return FALSE;
    guint v = 0;
    for (int i = 0; i < 4; i++) {
        int h = hexval(ps->p[i]);
        if (h < 0)
            return FALSE;
        v = (v << 4) | (guint)h;
    }
    ps->p += 4;
    *out = v;
    return TRUE;
}

static char *
parse_string_raw(Parser *ps)
{
    if (ps->p >= ps->end || *ps->p != '"') {
        ps->err = TRUE;
        return NULL;
    }
    ps->p++;
    GString *s = g_string_new(NULL);
    while (ps->p < ps->end) {
        unsigned char c = (unsigned char)*ps->p++;
        if (c == '"')
            return g_string_free(s, FALSE);
        if (c < 0x20) {
            ps->err = TRUE;
            break;
        }
        if (c != '\\') {
            g_string_append_c(s, (char)c);
            continue;
        }
        if (ps->p >= ps->end) {
            ps->err = TRUE;
            break;
        }
        char e = *ps->p++;
        switch (e) {
        case '"':
            g_string_append_c(s, '"');
            break;
        case '\\':
            g_string_append_c(s, '\\');
            break;
        case '/':
            g_string_append_c(s, '/');
            break;
        case 'b':
            g_string_append_c(s, '\b');
            break;
        case 'f':
            g_string_append_c(s, '\f');
            break;
        case 'n':
            g_string_append_c(s, '\n');
            break;
        case 'r':
            g_string_append_c(s, '\r');
            break;
        case 't':
            g_string_append_c(s, '\t');
            break;
        case 'u': {
            guint code = 0;
            if (!parse_hex4(ps, &code)) {
                ps->err = TRUE;
                break;
            }
            if (code >= 0xD800 && code <= 0xDBFF && ps->end - ps->p >= 2 && ps->p[0] == '\\'
                && ps->p[1] == 'u') {
                ps->p += 2;
                guint low = 0;
                if (!parse_hex4(ps, &low)) {
                    ps->err = TRUE;
                    break;
                }
                if (low >= 0xDC00 && low <= 0xDFFF)
                    code = 0x10000 + ((code - 0xD800) << 10) + (low - 0xDC00);
                else
                    code = 0xFFFD;
            } else if (code >= 0xD800 && code <= 0xDFFF) {
                code = 0xFFFD;
            }
            char utf8[8] = { 0 };
            int  n       = g_unichar_to_utf8((gunichar)code, utf8);
            g_string_append_len(s, utf8, n);
            break;
        }
        default:
            ps->err = TRUE;
            break;
        }
        if (ps->err)
            break;
    }
    if (ps->err) {
        g_string_free(s, TRUE);
        return NULL;
    }
    g_string_free(s, TRUE);
    return NULL;
}

static JsonValue *
parse_string(Parser *ps)
{
    char *s = parse_string_raw(ps);
    if (!s)
        return NULL;
    JsonValue *v = g_new0(JsonValue, 1);
    v->type      = JSON_STRING;
    v->u.str     = s;
    return v;
}

static JsonValue *
parse_number(Parser *ps)
{
    const char *start = ps->p;
    while (ps->p < ps->end) {
        char c = *ps->p;
        if ((c >= '0' && c <= '9') || c == '-' || c == '+' || c == '.' || c == 'e' || c == 'E')
            ps->p++;
        else
            break;
    }
    gsize len = (gsize)(ps->p - start);
    if (len == 0 || len >= 64) {
        ps->err = TRUE;
        return NULL;
    }
    char buf[64];
    memcpy(buf, start, len);
    buf[len]    = '\0';
    char  *endp = NULL;
    double d    = g_ascii_strtod(buf, &endp);
    if (!endp || *endp) {
        ps->err = TRUE;
        return NULL;
    }
    JsonValue *v = g_new0(JsonValue, 1);
    v->type      = JSON_NUMBER;
    v->u.num     = d;
    return v;
}

static JsonValue *
parse_array(Parser *ps)
{
    ps->p++; /* [ */
    GPtrArray *arr = g_ptr_array_new_with_free_func(free_value);
    skip_ws(ps);
    if (ps->p < ps->end && *ps->p == ']') {
        ps->p++;
        JsonValue *v = g_new0(JsonValue, 1);
        v->type      = JSON_ARRAY;
        v->u.arr     = arr;
        return v;
    }
    while (ps->p < ps->end && !ps->err) {
        JsonValue *item = parse_value(ps);
        if (!item) {
            ps->err = TRUE;
            break;
        }
        g_ptr_array_add(arr, item);
        skip_ws(ps);
        if (ps->p < ps->end && *ps->p == ',') {
            ps->p++;
            skip_ws(ps);
            continue;
        }
        if (ps->p < ps->end && *ps->p == ']') {
            ps->p++;
            JsonValue *v = g_new0(JsonValue, 1);
            v->type      = JSON_ARRAY;
            v->u.arr     = arr;
            return v;
        }
        ps->err = TRUE;
    }
    g_ptr_array_unref(arr);
    return NULL;
}

static JsonValue *
parse_object(Parser *ps)
{
    ps->p++; /* { */
    GHashTable *obj = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, free_value);
    skip_ws(ps);
    if (ps->p < ps->end && *ps->p == '}') {
        ps->p++;
        JsonValue *v = g_new0(JsonValue, 1);
        v->type      = JSON_OBJECT;
        v->u.obj     = obj;
        return v;
    }
    while (ps->p < ps->end && !ps->err) {
        skip_ws(ps);
        char *key = parse_string_raw(ps);
        if (!key) {
            ps->err = TRUE;
            break;
        }
        skip_ws(ps);
        if (ps->p >= ps->end || *ps->p != ':') {
            g_free(key);
            ps->err = TRUE;
            break;
        }
        ps->p++;
        JsonValue *val = parse_value(ps);
        if (!val) {
            g_free(key);
            ps->err = TRUE;
            break;
        }
        g_hash_table_insert(obj, key, val);
        skip_ws(ps);
        if (ps->p < ps->end && *ps->p == ',') {
            ps->p++;
            continue;
        }
        if (ps->p < ps->end && *ps->p == '}') {
            ps->p++;
            JsonValue *v = g_new0(JsonValue, 1);
            v->type      = JSON_OBJECT;
            v->u.obj     = obj;
            return v;
        }
        ps->err = TRUE;
    }
    g_hash_table_unref(obj);
    return NULL;
}

static JsonValue *
parse_value(Parser *ps)
{
    skip_ws(ps);
    if (ps->p >= ps->end) {
        ps->err = TRUE;
        return NULL;
    }
    if (ps->depth++ > 100) {
        ps->err = TRUE;
        return NULL;
    }
    JsonValue *v = NULL;
    char       c = *ps->p;
    if (c == '"') {
        v = parse_string(ps);
    } else if (c == '[') {
        v = parse_array(ps);
    } else if (c == '{') {
        v = parse_object(ps);
    } else if (c == 't' && ps->end - ps->p >= 4 && !strncmp(ps->p, "true", 4)) {
        ps->p += 4;
        v       = g_new0(JsonValue, 1);
        v->type = JSON_BOOL;
        v->u.b  = TRUE;
    } else if (c == 'f' && ps->end - ps->p >= 5 && !strncmp(ps->p, "false", 5)) {
        ps->p += 5;
        v       = g_new0(JsonValue, 1);
        v->type = JSON_BOOL;
        v->u.b  = FALSE;
    } else if (c == 'n' && ps->end - ps->p >= 4 && !strncmp(ps->p, "null", 4)) {
        ps->p += 4;
        v       = g_new0(JsonValue, 1);
        v->type = JSON_NULL;
    } else if (c == '-' || (c >= '0' && c <= '9')) {
        v = parse_number(ps);
    } else {
        ps->err = TRUE;
    }
    ps->depth--;
    return v;
}

JsonValue *
json_parse(const char *text, gssize len)
{
    if (!text)
        return NULL;
    if (len < 0)
        len = (gssize)strlen(text);
    Parser     ps = { .p = text, .end = text + len, .depth = 0, .err = FALSE };
    JsonValue *v  = parse_value(&ps);
    if (!v || ps.err) {
        json_free(v);
        return NULL;
    }
    skip_ws(&ps);
    if (ps.p != ps.end) {
        json_free(v);
        return NULL;
    }
    return v;
}

JsonType
json_type(const JsonValue *v)
{
    return v ? v->type : JSON_NULL;
}

gboolean
json_bool(const JsonValue *v)
{
    return (v && v->type == JSON_BOOL) ? v->u.b : FALSE;
}

double
json_number(const JsonValue *v)
{
    return (v && v->type == JSON_NUMBER) ? v->u.num : 0.0;
}

const char *
json_string(const JsonValue *v)
{
    return (v && v->type == JSON_STRING) ? v->u.str : NULL;
}

guint
json_array_len(const JsonValue *v)
{
    return (v && v->type == JSON_ARRAY) ? v->u.arr->len : 0;
}

JsonValue *
json_array_get(const JsonValue *v, guint i)
{
    if (!v || v->type != JSON_ARRAY || i >= v->u.arr->len)
        return NULL;
    return g_ptr_array_index(v->u.arr, i);
}

JsonValue *
json_object_get(const JsonValue *v, const char *key)
{
    if (!v || v->type != JSON_OBJECT || !key)
        return NULL;
    return g_hash_table_lookup(v->u.obj, key);
}
