#ifndef SP_JSON_H
#define SP_JSON_H

#include <stddef.h>

typedef enum {
    JSON_NULL = 0,
    JSON_BOOL,
    JSON_NUMBER,
    JSON_STRING,
    JSON_ARRAY,
    JSON_OBJECT
} json_type;

typedef struct json_value json_value;

struct json_value {
    json_type type;
    char *key;       /* member name when parent is an object */
    char *string;    /* JSON_STRING payload (UTF-8, NUL terminated) */
    double number;   /* JSON_NUMBER */
    int boolean;     /* JSON_BOOL */
    json_value *child; /* first child of array/object */
    json_value *next;  /* next sibling */
};

/* Parse a JSON document. Returns NULL on malformed input. Free with json_free(). */
json_value *json_parse(const char *text);
void json_free(json_value *value);

/* Object member lookup (NULL if absent or not an object). */
json_value *json_object_get(const json_value *object, const char *key);
const char *json_string_get(const json_value *object, const char *key, const char *fallback);
double json_number_get(const json_value *object, const char *key, double fallback);

/* Escape a string for embedding into a JSON document.
   Writes a NUL-terminated result, returns bytes written (excluding NUL). */
size_t sp_json_escape(const char *src, char *dst, size_t dst_size);

#endif /* SP_JSON_H */
