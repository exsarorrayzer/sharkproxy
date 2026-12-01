#include "json.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define JSON_MAX_DEPTH 64

typedef struct {
    const char *p;
    int depth;
} json_parser;

static void skip_ws(json_parser *ps)
{
    while (*ps->p == ' ' || *ps->p == '\t' || *ps->p == '\r' || *ps->p == '\n')
        ps->p++;
}

static json_value *node_new(json_type t)
{
    json_value *v = (json_value *)calloc(1, sizeof(json_value));
    if (v)
        v->type = t;
    return v;
}

/* Parse a quoted string starting at ps->p. Caller frees result. */
static char *parse_string(json_parser *ps)
{
    size_t cap, n = 0;
    char *out;

    if (*ps->p != '"')
        return NULL;
    ps->p++;

    /* Unescaped output is never longer than the remaining input. */
    cap = strlen(ps->p) + 2;
    out = (char *)malloc(cap);
    if (!out)
        return NULL;

    while (*ps->p && *ps->p != '"') {
        if (*ps->p == '\\') {
            ps->p++;
            switch (*ps->p) {
            case '"':  out[n++] = '"';  break;
            case '\\': out[n++] = '\\'; break;
            case '/':  out[n++] = '/';  break;
            case 'b':  out[n++] = '\b'; break;
            case 'f':  out[n++] = '\f'; break;
            case 'n':  out[n++] = '\n'; break;
            case 'r':  out[n++] = '\r'; break;
            case 't':  out[n++] = '\t'; break;
            case 'u': {
                unsigned int cp = 0;
                if (sscanf(ps->p + 1, "%4x", &cp) != 4)
                    cp = '?';
                ps->p += 4;
                if (cp < 0x80) {
                    out[n++] = (char)cp;
                } else if (cp < 0x800) {
                    out[n++] = (char)(0xC0 | (cp >> 6));
                    out[n++] = (char)(0x80 | (cp & 0x3F));
                } else {
                    out[n++] = (char)(0xE0 | (cp >> 12));
                    out[n++] = (char)(0x80 | ((cp >> 6) & 0x3F));
                    out[n++] = (char)(0x80 | (cp & 0x3F));
                }
                break;
            }
            default:
                out[n++] = '?';
                break;
            }
            ps->p++;
        } else {
            out[n++] = *ps->p++;
        }
    }
    if (*ps->p != '"') {
        free(out);
        return NULL;
    }
    ps->p++;
    out[n] = '\0';
    return out;
}

static json_value *parse_value(json_parser *ps);

static json_value *parse_object(json_parser *ps)
{
    json_value *obj, *tail = NULL;

    ps->depth++;
    if (ps->depth > JSON_MAX_DEPTH)
        return NULL;

    obj = node_new(JSON_OBJECT);
    if (!obj)
        return NULL;

    ps->p++; /* '{' */
    skip_ws(ps);
    if (*ps->p == '}') {
        ps->p++;
        ps->depth--;
        return obj;
    }

    for (;;) {
        char *key;
        json_value *child;

        skip_ws(ps);
        key = parse_string(ps);
        if (!key)
            goto fail;
        skip_ws(ps);
        if (*ps->p != ':') {
            free(key);
            goto fail;
        }
        ps->p++;
        child = parse_value(ps);
        if (!child) {
            free(key);
            goto fail;
        }
        child->key = key;
        if (tail)
            tail->next = child;
        else
            obj->child = child;
        tail = child;

        skip_ws(ps);
        if (*ps->p == ',') {
            ps->p++;
            continue;
        }
        if (*ps->p == '}') {
            ps->p++;
            ps->depth--;
            return obj;
        }
        goto fail;
    }

fail:
    json_free(obj);
    return NULL;
}

static json_value *parse_array(json_parser *ps)
{
    json_value *arr, *tail = NULL;

    ps->depth++;
    if (ps->depth > JSON_MAX_DEPTH)
        return NULL;

    arr = node_new(JSON_ARRAY);
    if (!arr)
        return NULL;

    ps->p++; /* '[' */
    skip_ws(ps);
    if (*ps->p == ']') {
        ps->p++;
        ps->depth--;
        return arr;
    }

    for (;;) {
        json_value *child = parse_value(ps);
        if (!child)
            goto fail;
        if (tail)
            tail->next = child;
        else
            arr->child = child;
        tail = child;

        skip_ws(ps);
        if (*ps->p == ',') {
            ps->p++;
            continue;
        }
        if (*ps->p == ']') {
            ps->p++;
            ps->depth--;
            return arr;
        }
        goto fail;
    }

fail:
    json_free(arr);
    return NULL;
}

static json_value *parse_value(json_parser *ps)
{
    skip_ws(ps);

    switch (*ps->p) {
    case '{':
        return parse_object(ps);
    case '[':
        return parse_array(ps);
    case '"': {
        json_value *v = node_new(JSON_STRING);
        if (!v)
            return NULL;
        v->string = parse_string(ps);
        if (!v->string) {
            free(v);
            return NULL;
        }
        return v;
    }
    case 't':
        if (strncmp(ps->p, "true", 4) == 0) {
            json_value *v = node_new(JSON_BOOL);
            if (!v)
                return NULL;
            v->boolean = 1;
            ps->p += 4;
            return v;
        }
        return NULL;
    case 'f':
        if (strncmp(ps->p, "false", 5) == 0) {
            json_value *v = node_new(JSON_BOOL);
            if (!v)
                return NULL;
            v->boolean = 0;
            ps->p += 5;
            return v;
        }
        return NULL;
    case 'n':
        if (strncmp(ps->p, "null", 4) == 0) {
            json_value *v = node_new(JSON_NULL);
            if (!v)
                return NULL;
            ps->p += 4;
            return v;
        }
        return NULL;
    default: {
        char *end = NULL;
        double num = strtod(ps->p, &end);
        json_value *v;
        if (end == ps->p)
            return NULL;
        v = node_new(JSON_NUMBER);
        if (!v)
            return NULL;
        v->number = num;
        ps->p = end;
        return v;
    }
    }
}

json_value *json_parse(const char *text)
{
    json_parser ps;
    json_value *value;

    if (!text)
        return NULL;
    ps.p = text;
    ps.depth = 0;
    value = parse_value(&ps);
    if (!value)
        return NULL;
    skip_ws(&ps);
    if (*ps.p != '\0') {
        /* Trailing garbage: only tolerate whitespace. */
        json_free(value);
        return NULL;
    }
    return value;
}

void json_free(json_value *value)
{
    while (value) {
        json_value *next = value->next;
        if (value->child)
            json_free(value->child);
        free(value->key);
        free(value->string);
        free(value);
        value = next;
    }
}

json_value *json_object_get(const json_value *object, const char *key)
{
    json_value *child;

    if (!object || object->type != JSON_OBJECT || !key)
        return NULL;
    for (child = object->child; child; child = child->next) {
        if (child->key && strcmp(child->key, key) == 0)
            return child;
    }
    return NULL;
}

const char *json_string_get(const json_value *object, const char *key, const char *fallback)
{
    json_value *v = json_object_get(object, key);
    if (v && v->type == JSON_STRING && v->string)
        return v->string;
    return fallback;
}

double json_number_get(const json_value *object, const char *key, double fallback)
{
    json_value *v = json_object_get(object, key);
    if (v && v->type == JSON_NUMBER)
        return v->number;
    return fallback;
}

size_t sp_json_escape(const char *src, char *dst, size_t dst_size)
{
    size_t n = 0;

    if (!dst || dst_size == 0)
        return 0;
    if (!src)
        src = "";

    for (; *src; src++) {
        unsigned char c = (unsigned char)*src;
        char tmp[8];
        const char *add = NULL;
        size_t alen = 0;

        switch (c) {
        case '"':  add = "\\\""; alen = 2; break;
        case '\\': add = "\\\\"; alen = 2; break;
        case '\b': add = "\\b";  alen = 2; break;
        case '\f': add = "\\f";  alen = 2; break;
        case '\n': add = "\\n";  alen = 2; break;
        case '\r': add = "\\r";  alen = 2; break;
        case '\t': add = "\\t";  alen = 2; break;
        default:
            if (c < 0x20) {
                snprintf(tmp, sizeof tmp, "\\u%04x", c);
                add = tmp;
                alen = 6;
            } else {
                tmp[0] = (char)c;
                tmp[1] = '\0';
                add = tmp;
                alen = 1;
            }
            break;
        }

        if (n + alen + 1 > dst_size)
            break;
        memcpy(dst + n, add, alen);
        n += alen;
    }
    dst[n] = '\0';
    return n;
}
