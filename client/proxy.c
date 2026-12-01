#include "proxy.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define SP_MAX_CONN 512
#define SP_HEADER_MAX 16384

static SOCKET g_listener = INVALID_SOCKET;
static HANDLE g_listener_thread = NULL;
static volatile LONG g_running = 0;
static char g_user[256];
static char g_pass[256];

static SOCKET g_conns[SP_MAX_CONN];
static CRITICAL_SECTION g_cs;
static volatile LONG g_cs_ready = 0;

/* Only ever called from sp_proxy_start(), before any connection thread exists. */
static void ensure_cs(void)
{
    if (g_cs_ready)
        return;
    InitializeCriticalSection(&g_cs);
    g_cs_ready = 1;
}

static void track(SOCKET s)
{
    int i;
    ensure_cs();
    EnterCriticalSection(&g_cs);
    for (i = 0; i < SP_MAX_CONN; i++) {
        if (g_conns[i] == INVALID_SOCKET) {
            g_conns[i] = s;
            break;
        }
    }
    LeaveCriticalSection(&g_cs);
}

static void untrack(SOCKET s)
{
    int i;
    if (!g_cs_ready)
        return;
    EnterCriticalSection(&g_cs);
    for (i = 0; i < SP_MAX_CONN; i++) {
        if (g_conns[i] == s) {
            g_conns[i] = INVALID_SOCKET;
            break;
        }
    }
    LeaveCriticalSection(&g_cs);
}

static int send_all(SOCKET s, const char *buf, int len)
{
    int sent = 0;
    while (sent < len) {
        int n = send(s, buf + sent, len - sent, 0);
        if (n <= 0)
            return -1;
        sent += n;
    }
    return 0;
}

static void send_raw(SOCKET s, const char *text)
{
    send_all(s, text, (int)strlen(text));
}

/* Case-insensitive header lookup. headers is the NUL-terminated header block. */
static int get_header(const char *headers, const char *name,
                      char *out, size_t out_size)
{
    const char *p = headers;
    size_t nlen = strlen(name);

    for (;;) {
        const char *eol = strstr(p, "\r\n");
        size_t vl;
        const char *v;

        if (!eol || eol == p)
            return 0;

        if ((size_t)(eol - p) > nlen && _strnicmp(p, name, nlen) == 0 && p[nlen] == ':') {
            v = p + nlen + 1;
            while (v < eol && (*v == ' ' || *v == '\t'))
                v++;
            vl = (size_t)(eol - v);
            if (vl >= out_size)
                vl = out_size - 1;
            memcpy(out, v, vl);
            out[vl] = '\0';
            while (vl > 0 && (out[vl - 1] == ' ' || out[vl - 1] == '\t'))
                out[--vl] = '\0';
            return 1;
        }
        p = eol + 2;
    }
}

static const char B64[] =
    "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

static int b64_decode(const char *in, char *out, size_t out_size)
{
    int val = 0, valb = -8;
    size_t n = 0;

    for (; *in; in++) {
        const char *pos;
        if (*in == '=' || *in == '\r' || *in == '\n')
            break;
        pos = strchr(B64, *in);
        if (!pos)
            return -1;
        val = (val << 6) + (int)(pos - B64);
        valb += 6;
        if (valb >= 0) {
            if (n + 1 >= out_size)
                return -1;
            out[n++] = (char)((val >> valb) & 0xFF);
            valb -= 8;
        }
    }
    out[n] = '\0';
    return (int)n;
}

static int auth_ok(const char *header_value)
{
    char decoded[600];
    char expected[600];
    const char *v = header_value;

    while (*v == ' ')
        v++;
    if (_strnicmp(v, "Basic", 5) != 0)
        return 0;
    v += 5;
    while (*v == ' ')
        v++;
    if (b64_decode(v, decoded, sizeof(decoded)) < 0)
        return 0;

    snprintf(expected, sizeof(expected), "%s:%s", g_user, g_pass);
    return strcmp(decoded, expected) == 0;
}

static SOCKET tcp_connect(const char *host, const char *port)
{
    struct addrinfo hints, *res = NULL, *ai;
    SOCKET s = INVALID_SOCKET;

    memset(&hints, 0, sizeof(hints));
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    hints.ai_protocol = IPPROTO_TCP;
    if (getaddrinfo(host, port, &hints, &res) != 0)
        return INVALID_SOCKET;

    for (ai = res; ai; ai = ai->ai_next) {
        s = socket(ai->ai_family, ai->ai_socktype, ai->ai_protocol);
        if (s == INVALID_SOCKET)
            continue;
        if (connect(s, ai->ai_addr, (int)ai->ai_addrlen) == 0)
            break;
        closesocket(s);
        s = INVALID_SOCKET;
    }
    freeaddrinfo(res);
    return s;
}

/* Bidirectional relay until either side closes or the proxy is stopped. */
static void relay(SOCKET a, SOCKET b)
{
    char buf[8192];

    for (;;) {
        fd_set rd;
        SOCKET src, dst;
        int n, r;

        if (!g_running)
            break;

        FD_ZERO(&rd);
        FD_SET(a, &rd);
        FD_SET(b, &rd);
        n = select(0, &rd, NULL, NULL, NULL);
        if (n <= 0)
            break;

        src = FD_ISSET(a, &rd) ? a : b;
        dst = (src == a) ? b : a;

        r = recv(src, buf, sizeof(buf), 0);
        if (r <= 0)
            break;
        if (send_all(dst, buf, r) != 0)
            break;
    }
    shutdown(a, SD_BOTH);
    shutdown(b, SD_BOTH);
}

/* Split "host:port" (supports [ipv6]:port). Returns 0 on success. */
static int split_host_port(const char *target, char *host, size_t host_size,
                           char *port, size_t port_size, const char *def_port)
{
    const char *colon = NULL;
    const char *q;

    if (!target || !*target)
        return -1;

    if (*target == '[') {
        const char *rb = strchr(target, ']');
        if (!rb)
            return -1;
        if ((size_t)(rb - target + 1) >= host_size)
            return -1;
        memcpy(host, target, (size_t)(rb - target + 1));
        host[rb - target + 1] = '\0';
        if (rb[1] == ':')
            colon = rb + 1;
        else
            colon = NULL;
    } else {
        for (q = target; *q; q++) {
            if (*q == ':')
                colon = q;
        }
        if (colon) {
            if ((size_t)(colon - target) >= host_size)
                return -1;
            memcpy(host, target, (size_t)(colon - target));
            host[colon - target] = '\0';
        } else {
            snprintf(host, host_size, "%s", target);
        }
    }

    if (colon && colon[1]) {
        snprintf(port, port_size, "%s", colon + 1);
    } else {
        snprintf(port, port_size, "%s", def_port);
    }
    return 0;
}

/* Split an absolute http:// URL into host, port and origin-form path. */
static int split_absolute_url(const char *target, char *host, size_t host_size,
                              char *port, size_t port_size,
                              char *path, size_t path_size, int *is_https)
{
    const char *scheme_end = strstr(target, "://");
    const char *p, *slash, *host_end;
    size_t scheme_len;

    if (!scheme_end)
        return -1;
    scheme_len = (size_t)(scheme_end - target);
    *is_https = 0;
    if (scheme_len == 5 && _strnicmp(target, "https", 5) == 0)
        *is_https = 1;
    else if (scheme_len != 4 || _strnicmp(target, "http", 4) != 0)
        return -1;

    p = scheme_end + 3;
    slash = strchr(p, '/');
    host_end = slash ? slash : p + strlen(p);

    {
        char hostport[2048];
        size_t hl = (size_t)(host_end - p);
        if (hl >= sizeof(hostport))
            return -1;
        memcpy(hostport, p, hl);
        hostport[hl] = '\0';
        if (split_host_port(hostport, host, host_size, port, port_size,
                            *is_https ? "443" : "80") != 0)
            return -1;
    }

    if (slash)
        snprintf(path, path_size, "%s", slash);
    else
        snprintf(path, path_size, "/");
    return 0;
}

/* Forward a plain (non-CONNECT) HTTP request to the origin. */
static void forward_plain(SOCKET client, const char *request, int total_len,
                          const char *header_end /* points at \r\n\r\n */)
{
    char host[512], port[16], path[8192], target[8192];
    char head[SP_HEADER_MAX + 256];
    char method[16], version[16];
    int is_https = 0;
    SOCKET origin;
    const char *line_end, *sp1, *sp2, *line;
    size_t hpos = 0;
    int header_len = (int)(header_end - request) + 4;
    int body_len = total_len - header_len;
    size_t n;

    line_end = strstr(request, "\r\n");
    if (!line_end)
        return;

    sp1 = (const char *)memchr(request, ' ', (size_t)(line_end - request));
    if (!sp1)
        goto bad_request;
    sp2 = (const char *)memchr(sp1 + 1, ' ', (size_t)(line_end - sp1 - 1));
    if (!sp2)
        goto bad_request;

    n = (size_t)(sp1 - request);
    if (n == 0 || n >= sizeof(method))
        goto bad_request;
    memcpy(method, request, n);
    method[n] = '\0';

    n = (size_t)(sp2 - sp1 - 1);
    if (n == 0 || n >= sizeof(target))
        goto uri_too_long;
    memcpy(target, sp1 + 1, n);
    target[n] = '\0';

    n = (size_t)(line_end - sp2 - 1);
    if (n == 0 || n >= sizeof(version))
        goto bad_request;
    memcpy(version, sp2 + 1, n);
    version[n] = '\0';

    if (split_absolute_url(target, host, sizeof(host), port, sizeof(port),
                           path, sizeof(path), &is_https) != 0)
        goto bad_request;
    if (is_https)
        goto bad_request; /* https goes through CONNECT */
    goto parsed;

bad_request:
    send_raw(client,
             "HTTP/1.1 400 Bad Request\r\nConnection: close\r\n"
             "Content-Length: 0\r\n\r\n");
    return;

uri_too_long:
    send_raw(client,
             "HTTP/1.1 414 Request-URI Too Long\r\nConnection: close\r\n"
             "Content-Length: 0\r\n\r\n");
    return;

parsed:

    origin = tcp_connect(host, port);
    if (origin == INVALID_SOCKET) {
        send_raw(client,
                 "HTTP/1.1 502 Bad Gateway\r\nConnection: close\r\n"
                 "Content-Length: 0\r\n\r\n");
        return;
    }

    {
        int written = snprintf(head + hpos, sizeof(head) - hpos,
                               "%s %s %s\r\n", method, path, version);
        if (written < 0 || (size_t)written >= sizeof(head) - hpos) {
            shutdown(origin, SD_BOTH);
            closesocket(origin);
            send_raw(client,
                     "HTTP/1.1 500 Internal Server Error\r\nConnection: close\r\n"
                     "Content-Length: 0\r\n\r\n");
            return;
        }
        hpos += (size_t)written;
    }

    /* Copy request headers, dropping hop-by-hop / proxy headers. */
    line = line_end + 2;
    while (line < header_end && hpos + 2 < sizeof(head)) {
        const char *eol = strstr(line, "\r\n");
        size_t ll;
        int skip = 0;

        if (!eol || eol > header_end)
            break;
        ll = (size_t)(eol - line);
        if (ll == 0)
            break;

        if (_strnicmp(line, "Proxy-Authorization:", 20) == 0 ||
            _strnicmp(line, "Proxy-Connection:", 17) == 0 ||
            _strnicmp(line, "Connection:", 11) == 0 ||
            _strnicmp(line, "Keep-Alive:", 11) == 0)
            skip = 1;

        if (!skip) {
            if (hpos + ll + 2 >= sizeof(head))
                break;
            memcpy(head + hpos, line, ll);
            hpos += ll;
            head[hpos++] = '\r';
            head[hpos++] = '\n';
        }
        line = eol + 2;
    }
    if (hpos + 24 < sizeof(head)) {
        static const char term[] = "Connection: close\r\n\r\n";
        size_t tl = sizeof(term) - 1; /* 21 bytes, incl. no NUL */
        memcpy(head + hpos, term, tl);
        hpos += tl;
    }
    head[hpos] = '\0';

    track(origin);
    if (send_all(origin, head, (int)hpos) != 0)
        goto done;
    if (body_len > 0 && send_all(origin, request + header_len, body_len) != 0)
        goto done;

    relay(client, origin);

done:
    untrack(origin);
    shutdown(origin, SD_BOTH);
    closesocket(origin);
}

static DWORD WINAPI conn_proc(LPVOID param)
{
    SOCKET client = (SOCKET)(intptr_t)param;
    char buf[SP_HEADER_MAX];
    char *header_end = NULL;
    int used = 0;
    char auth[1024];
    char method[16], target[2048], version[16];

    /* Read until end of headers, with a 30s stall timeout. */
    while (!header_end && used < (int)sizeof(buf) - 1) {
        fd_set rd;
        struct timeval tv;
        int n, r;

        FD_ZERO(&rd);
        FD_SET(client, &rd);
        tv.tv_sec = 30;
        tv.tv_usec = 0;
        n = select(0, &rd, NULL, NULL, &tv);
        if (n <= 0)
            goto done;

        r = recv(client, buf + used, (int)sizeof(buf) - 1 - used, 0);
        if (r <= 0)
            goto done;
        used += r;
        buf[used] = '\0';
        header_end = strstr(buf, "\r\n\r\n");
    }
    if (!header_end)
        goto done;

    {
        int header_len = (int)(header_end - buf) + 4;

        if (sscanf(buf, "%15s %2047s %15s", method, target, version) != 3) {
            send_raw(client,
                     "HTTP/1.1 400 Bad Request\r\nConnection: close\r\n"
                     "Content-Length: 0\r\n\r\n");
            goto done;
        }

        auth[0] = '\0';
        get_header(buf, "Proxy-Authorization", auth, sizeof(auth));
        if (!auth[0] || !auth_ok(auth)) {
            send_raw(client,
                     "HTTP/1.1 407 Proxy Authentication Required\r\n"
                     "Proxy-Authenticate: Basic realm=\"SharkProxy\"\r\n"
                     "Connection: close\r\n"
                     "Content-Length: 0\r\n\r\n");
            goto done;
        }

        if (_stricmp(method, "CONNECT") == 0) {
            char host[512], port[16];
            SOCKET origin;

            if (split_host_port(target, host, sizeof(host), port, sizeof(port),
                                "443") != 0) {
                send_raw(client,
                         "HTTP/1.1 400 Bad Request\r\nConnection: close\r\n"
                         "Content-Length: 0\r\n\r\n");
                goto done;
            }
            origin = tcp_connect(host, port);
            if (origin == INVALID_SOCKET) {
                send_raw(client,
                         "HTTP/1.1 502 Bad Gateway\r\nConnection: close\r\n"
                         "Content-Length: 0\r\n\r\n");
                goto done;
            }

            send_raw(client, "HTTP/1.1 200 Connection Established\r\n\r\n");
            track(origin);
            /* Forward any bytes the client already pipelined past the headers. */
            if (used > header_len)
                send_all(origin, buf + header_len, used - header_len);
            relay(client, origin);
            untrack(origin);
            shutdown(origin, SD_BOTH);
            closesocket(origin);
        } else {
            forward_plain(client, buf, used, header_end);
        }
    }

done:
    shutdown(client, SD_BOTH);
    closesocket(client);
    return 0;
}

static DWORD WINAPI listener_proc(LPVOID param)
{
    (void)param;
    while (g_running) {
        struct sockaddr_storage ss;
        int slen = (int)sizeof(ss);
        SOCKET c = accept(g_listener, (struct sockaddr *)&ss, &slen);
        HANDLE th;

        if (c == INVALID_SOCKET)
            break;
        if (!g_running) {
            closesocket(c);
            break;
        }
        track(c);
        th = CreateThread(NULL, 0, conn_proc, (LPVOID)(intptr_t)c, 0, NULL);
        if (th)
            CloseHandle(th);
        else {
            untrack(c);
            closesocket(c);
        }
    }
    return 0;
}

int sp_proxy_start(int port, const char *user, const char *pass)
{
    SOCKET s;
    struct sockaddr_in addr;
    int yes = 1;
    int i;

    if (g_running)
        sp_proxy_stop();
    if (port <= 0 || port > 65535 || !user || !pass)
        return -1;

    ensure_cs();

    snprintf(g_user, sizeof(g_user), "%s", user);
    snprintf(g_pass, sizeof(g_pass), "%s", pass);

    s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (s == INVALID_SOCKET)
        return -1;

    setsockopt(s, SOL_SOCKET, SO_REUSEADDR, (const char *)&yes, sizeof(yes));

    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_port = htons((unsigned short)port);
    addr.sin_addr.s_addr = INADDR_ANY;

    if (bind(s, (struct sockaddr *)&addr, sizeof(addr)) != 0) {
        closesocket(s);
        return -1;
    }
    if (listen(s, 64) != 0) {
        closesocket(s);
        return -1;
    }

    for (i = 0; i < SP_MAX_CONN; i++)
        g_conns[i] = INVALID_SOCKET;

    g_listener = s;
    g_running = 1;
    g_listener_thread = CreateThread(NULL, 0, listener_proc, NULL, 0, NULL);
    if (!g_listener_thread) {
        g_running = 0;
        g_listener = INVALID_SOCKET;
        closesocket(s);
        return -1;
    }
    return 0;
}

void sp_proxy_stop(void)
{
    int i;

    if (!g_running)
        return;
    g_running = 0;

    if (g_listener != INVALID_SOCKET) {
        closesocket(g_listener);
        g_listener = INVALID_SOCKET;
    }

    if (g_cs_ready) {
        EnterCriticalSection(&g_cs);
        for (i = 0; i < SP_MAX_CONN; i++) {
            if (g_conns[i] != INVALID_SOCKET)
                shutdown(g_conns[i], SD_BOTH);
        }
        LeaveCriticalSection(&g_cs);
    }

    if (g_listener_thread) {
        WaitForSingleObject(g_listener_thread, 3000);
        CloseHandle(g_listener_thread);
        g_listener_thread = NULL;
    }
}

int sp_proxy_running(void)
{
    return g_running != 0;
}
