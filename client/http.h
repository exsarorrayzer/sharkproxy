#ifndef SP_HTTP_H
#define SP_HTTP_H

#include <stddef.h>

typedef struct {
    int status;     
    char *body;     
} sp_response;

int sp_http_init(const char *supabase_url, const char *api_key);
void sp_http_shutdown(void);

int sp_http_request(const char *method, const char *path_query,
                    const char *body, sp_response *response);

int sp_http_get_url(const char *url, char *out, size_t out_size);

void sp_response_free(sp_response *response);

#endif
