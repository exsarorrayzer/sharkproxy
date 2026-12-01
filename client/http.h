#ifndef SP_HTTP_H
#define SP_HTTP_H

#include <stddef.h>

typedef struct {
    int status;     /* HTTP status code, 0 on transport failure */
    char *body;     /* NUL-terminated response body (UTF-8), never NULL on success */
} sp_response;

/* Initialise the shared WinHTTP session against a Supabase project URL
   (e.g. "https://xyz.supabase.co") and API key. Returns 0 on success. */
int sp_http_init(const char *supabase_url, const char *api_key);
void sp_http_shutdown(void);

/* Perform an HTTP request against the Supabase base URL.
   path_query: "/rest/v1/clients?on_conflict=id"
   body: JSON payload or NULL.
   Returns 0 when a response was received (response->status filled), -1 otherwise. */
int sp_http_request(const char *method, const char *path_query,
                    const char *body, sp_response *response);

/* Fetch an arbitrary absolute URL (GET, no auth headers) into out. 0 on success. */
int sp_http_get_url(const char *url, char *out, size_t out_size);

void sp_response_free(sp_response *response);

#endif /* SP_HTTP_H */
