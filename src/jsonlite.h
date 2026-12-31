#pragma once
#include <glib.h>

typedef enum {
    JSON_NULL,
    JSON_BOOL,
    JSON_NUMBER,
    JSON_STRING,
    JSON_ARRAY,
    JSON_OBJECT,
} JsonType;

typedef struct JsonValue JsonValue;

/* Minimal JSON parser used for OpenCode CLI output and Pi session files. */
JsonValue  *json_parse(const char *text, gssize len);
void        json_free(JsonValue *v);
JsonType    json_type(const JsonValue *v);
gboolean    json_bool(const JsonValue *v);
double      json_number(const JsonValue *v);
const char *json_string(const JsonValue *v);
guint       json_array_len(const JsonValue *v);
JsonValue  *json_array_get(const JsonValue *v, guint i);
JsonValue  *json_object_get(const JsonValue *v, const char *key);
