#include "http.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <winhttp.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static HINTERNET g_session = NULL;
static wchar_t g_host[256];
static char g_base_path[512] = "";
static INTERNET_PORT g_port = 0;
static DWORD g_flags = 0;
static char g_key[1024];

static void to_wide(const char *s, wchar_t *out, size_t out_count)
{
    MultiByteToWideChar(CP_UTF8, 0, s, -1, out, (int)out_count);
}

static void from_wide(const wchar_t *s, char *out, size_t out_count)
{
    WideCharToMultiByte(CP_UTF8, 0, s, -1, out, (int)out_count, NULL, NULL);
}

/* Low-level exchange against an already-parsed endpoint. */
static int exchange(const wchar_t *host, INTERNET_PORT port, DWORD flags,
                    const wchar_t *method, const wchar_t *path,
                    const wchar_t *extra_headers,
                    const char *body, sp_response *response)
{
    HINTERNET conn = NULL, req = NULL;
    DWORD body_len = body ? (DWORD)strlen(body) : 0;
    DWORD status = 0, sz = sizeof(status);
    BOOL ok;
    size_t cap = 0, len = 0;
    char *buf = NULL;

    memset(response, 0, sizeof(*response));

    conn = WinHttpConnect(g_session, host, port, 0);
    if (!conn)
        return -1;

    req = WinHttpOpenRequest(conn, method, path, NULL,
                             WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, flags);
    if (!req) {
        WinHttpCloseHandle(conn);
        return -1;
    }

    ok = WinHttpSendRequest(req,
                            extra_headers, (DWORD)-1,
                            body ? (LPVOID)body : WINHTTP_NO_REQUEST_DATA,
                            body_len, body_len, 0);
    if (ok)
        ok = WinHttpReceiveResponse(req, NULL);
    if (!ok) {
        WinHttpCloseHandle(req);
        WinHttpCloseHandle(conn);
        return -1;
    }

    WinHttpQueryHeaders(req,
                        WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                        WINHTTP_HEADER_NAME_BY_INDEX,
                        &status, &sz, WINHTTP_NO_HEADER_INDEX);
    response->status = (int)status;

    for (;;) {
        DWORD avail = 0, did = 0;
        if (!WinHttpQueryDataAvailable(req, &avail) || avail == 0)
            break;
        if (len + (size_t)avail + 1 > cap) {
            size_t ncap = cap ? cap * 2 : 8192;
            char *nb;
            while (ncap < len + (size_t)avail + 1)
                ncap *= 2;
            nb = (char *)realloc(buf, ncap);
            if (!nb) {
                free(buf);
                buf = NULL;
                len = 0;
                break;
            }
            buf = nb;
            cap = ncap;
        }
        if (!WinHttpReadData(req, buf + len, avail, &did))
            break;
        len += did;
    }

    if (buf) {
        buf[len] = '\0';
        response->body = buf;
    } else {
        response->body = (char *)calloc(1, 1);
    }

    WinHttpCloseHandle(req);
    WinHttpCloseHandle(conn);
    return 0;
}

int sp_http_init(const char *supabase_url, const char *api_key)
{
    char normalized[1024];
    wchar_t wurl[1024];
    URL_COMPONENTS uc;
    size_t len;
    wchar_t wpath[512];

    if (!supabase_url || !api_key)
        return -1;

    snprintf(normalized, sizeof(normalized), "%s", supabase_url);
    len = strlen(normalized);
    while (len > 0 && normalized[len - 1] == '/')
        normalized[--len] = '\0';

    to_wide(normalized, wurl, 1024);

    memset(&uc, 0, sizeof(uc));
    uc.dwStructSize = sizeof(uc);
    uc.lpszHostName = g_host;
    uc.dwHostNameLength = 255;
    uc.lpszUrlPath = wpath;
    uc.dwUrlPathLength = 511;
    if (!WinHttpCrackUrl(wurl, 0, 0, &uc))
        return -1;

    g_port = uc.nPort;
    g_flags = (uc.nScheme == INTERNET_SCHEME_HTTPS) ? WINHTTP_FLAG_SECURE : 0;

    g_base_path[0] = '\0';
    if (wpath[0]) {
        from_wide(wpath, g_base_path, sizeof(g_base_path));
        while (g_base_path[0] && g_base_path[strlen(g_base_path) - 1] == '/')
            g_base_path[strlen(g_base_path) - 1] = '\0';
    }

    snprintf(g_key, sizeof(g_key), "%s", api_key);

    g_session = WinHttpOpen(L"SharkProxy/1.0",
                            WINHTTP_ACCESS_TYPE_DEFAULT_PROXY,
                            WINHTTP_NO_PROXY_NAME,
                            WINHTTP_NO_PROXY_BYPASS, 0);
    if (!g_session)
        return -1;

    WinHttpSetTimeouts(g_session, 10000, 10000, 10000, 10000);
    return 0;
}

void sp_http_shutdown(void)
{
    if (g_session) {
        WinHttpCloseHandle(g_session);
        g_session = NULL;
    }
}

int sp_http_request(const char *method, const char *path_query,
                    const char *body, sp_response *response)
{
    wchar_t wmethod[16];
    wchar_t wfull[2048];
    wchar_t wkey[1024];
    wchar_t headers[2048];
    char full[2048];
    int rc;

    if (!g_session || !response)
        return -1;

    snprintf(full, sizeof(full), "%s%s", g_base_path, path_query ? path_query : "/");
    to_wide(full, wfull, 2048);
    to_wide(method, wmethod, 16);
    to_wide(g_key, wkey, 1024);

    _snwprintf(headers, 2048,
               L"Content-Type: application/json\r\n"
               L"apikey: %s\r\n"
               L"Authorization: Bearer %s\r\n"
               L"Prefer: return=representation,resolution=merge-duplicates\r\n",
               wkey, wkey);
    headers[2047] = L'\0';

    rc = exchange(g_host, g_port, g_flags, wmethod, wfull, headers, body, response);
    /* Transport failure (typically a stale keep-alive connection): WinHTTP only
       auto-retries idempotent methods, so retry GET/PATCH/PUT/DELETE once.
       POST is left to the caller to avoid duplicating side effects. */
    if (rc != 0 && _stricmp(method, "POST") != 0) {
        rc = exchange(g_host, g_port, g_flags, wmethod, wfull, headers, body, response);
    }
    return rc;
}

int sp_http_get_url(const char *url, char *out, size_t out_size)
{
    wchar_t wurl[1024];
    URL_COMPONENTS uc;
    wchar_t host[256], path[1024];
    DWORD flags;
    sp_response resp;
    int rc = -1;

    if (!g_session || !url || !out || out_size == 0)
        return -1;

    to_wide(url, wurl, 1024);
    memset(&uc, 0, sizeof(uc));
    uc.dwStructSize = sizeof(uc);
    uc.lpszHostName = host;
    uc.dwHostNameLength = 255;
    uc.lpszUrlPath = path;
    uc.dwUrlPathLength = 1023;
    if (!WinHttpCrackUrl(wurl, 0, 0, &uc))
        return -1;
    if (path[0] == L'\0') {
        path[0] = L'/';
        path[1] = L'\0';
    }

    flags = (uc.nScheme == INTERNET_SCHEME_HTTPS) ? WINHTTP_FLAG_SECURE : 0;
    if (exchange(host, uc.nPort, flags, L"GET", path, NULL, NULL, &resp) == 0) {
        if (resp.status >= 200 && resp.status < 300 && resp.body) {
            snprintf(out, out_size, "%s", resp.body);
            rc = 0;
        }
        sp_response_free(&resp);
    }
    return rc;
}

void sp_response_free(sp_response *response)
{
    if (!response)
        return;
    free(response->body);
    response->body = NULL;
    response->status = 0;
}
