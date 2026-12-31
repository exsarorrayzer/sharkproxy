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
    char *key;       
    char *string;    
    double number;   
    int boolean;     
    json_value *child; 
    json_value *next;  
};

json_value *json_parse(const char *text);
void json_free(json_value *value);

json_value *json_object_get(const json_value *object, const char *key);
const char *json_string_get(const json_value *object, const char *key, const char *fallback);
double json_number_get(const json_value *object, const char *key, double fallback);

size_t sp_json_escape(const char *src, char *dst, size_t dst_size);

#endif 
