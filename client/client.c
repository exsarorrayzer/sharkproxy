#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <objbase.h>

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "config.h"
#include "http.h"
#include "json.h"
#include "proxy.h"

#ifndef SHARK_BUILD_ID
#define SHARK_BUILD_ID "dev"
#endif

#define HEARTBEAT_MS (60 * 1000)   /* health post every 60 s (panel: >2 min = offline) */
#define POLL_MS      (10 * 1000)       /* command poll every 10 seconds */

static char g_id[128] = "";
static char g_hostname[256] = "";
static char g_username[128] = "";
static char g_os[160] = "";
static char g_ip[64] = "0.0.0.0";
static volatile LONG g_quit = 0;
static int g_beat_count = 0;

/* ------------------------------------------------------------------ logging */

static void sp_log(const char *fmt, ...)
{
    SYSTEMTIME st;
    va_list ap;
    char line[1024];
    int n;

    GetLocalTime(&st);
    n = snprintf(line, sizeof(line), "[%02u:%02u:%02u] ",
                 st.wHour, st.wMinute, st.wSecond);
    if (n < 0 || (size_t)n >= sizeof(line))
        n = 0;

    va_start(ap, fmt);
    vsnprintf(line + n, sizeof(line) - (size_t)n, fmt, ap);
    va_end(ap);

    puts(line);
    fflush(stdout);

    /* Windowed build has no console: keep a file log for field debugging. */
    {
        char tmp[MAX_PATH];
        char path[MAX_PATH + 64];
        if (GetTempPathA(MAX_PATH, tmp) != 0) {
            FILE *f;
            snprintf(path, sizeof(path), "%sSharkProxyClient.log", tmp);
            f = fopen(path, "a");
            if (f) {
                fprintf(f, "%s\n", line);
                fclose(f);
            }
        }
    }
}

static void iso_now(char *out, size_t cap)
{
    SYSTEMTIME st;
    GetSystemTime(&st);
    snprintf(out, cap, "%04u-%02u-%02uT%02u:%02u:%02u.%03uZ",
             (unsigned)st.wYear, (unsigned)st.wMonth, (unsigned)st.wDay,
             (unsigned)st.wHour, (unsigned)st.wMinute, (unsigned)st.wSecond,
             (unsigned)st.wMilliseconds);
}

/* ---------------------------------------------------------------- identity */

static void make_id(void)
{
    HKEY key = NULL;
    char buf[128];
    DWORD sz = sizeof(buf);
    DWORD type = 0;

    if (RegOpenKeyExA(HKEY_LOCAL_MACHINE,
                      "SOFTWARE\\Microsoft\\Cryptography",
                      0, KEY_READ | KEY_WOW64_64KEY, &key) == ERROR_SUCCESS) {
        if (RegQueryValueExA(key, "MachineGuid", NULL, &type,
                             (LPBYTE)buf, &sz) == ERROR_SUCCESS &&
            type == REG_SZ && sz > 1 && buf[0]) {
            snprintf(g_id, sizeof(g_id), "%s", buf);
            RegCloseKey(key);
            return;
        }
        RegCloseKey(key);
    }

    /* Fallback: random GUID. */
    {
        GUID guid;
        if (SUCCEEDED(CoCreateGuid(&guid))) {
            snprintf(g_id, sizeof(g_id),
                     "%08lX-%04X-%04X-%02X%02X-%02X%02X%02X%02X%02X%02X",
                     (unsigned long)guid.Data1,
                     (unsigned)guid.Data2, (unsigned)guid.Data3,
                     guid.Data4[0], guid.Data4[1],
                     guid.Data4[2], guid.Data4[3], guid.Data4[4],
                     guid.Data4[5], guid.Data4[6], guid.Data4[7]);
        } else {
            snprintf(g_id, sizeof(g_id), "UNKNOWN-%08lX",
                     (unsigned long)GetTickCount());
        }
    }
}

typedef struct {
    DWORD dwOSVersionInfoSize;
    DWORD dwMajorVersion;
    DWORD dwMinorVersion;
    DWORD dwBuildNumber;
    DWORD dwPlatformId;
    WCHAR szCSDVersion[128];
} sp_osvi;

typedef LONG (WINAPI *sp_rtl_get_version_fn)(sp_osvi *);

static void make_os(void)
{
    HMODULE ntdll = GetModuleHandleW(L"ntdll.dll");
    sp_rtl_get_version_fn fn = NULL;
    sp_osvi vi;

    if (ntdll)
        fn = (sp_rtl_get_version_fn)GetProcAddress(ntdll, "RtlGetVersion");

    memset(&vi, 0, sizeof(vi));
    vi.dwOSVersionInfoSize = sizeof(vi);
    if (!fn || fn(&vi) != 0) {
        snprintf(g_os, sizeof(g_os), "Windows");
        return;
    }

    if (vi.dwMajorVersion == 10) {
        if (vi.dwBuildNumber >= 22000)
            snprintf(g_os, sizeof(g_os), "Windows 11 (build %lu)",
                     (unsigned long)vi.dwBuildNumber);
        else
            snprintf(g_os, sizeof(g_os), "Windows 10 (build %lu)",
                     (unsigned long)vi.dwBuildNumber);
    } else {
        snprintf(g_os, sizeof(g_os), "Windows %lu.%lu",
                 (unsigned long)vi.dwMajorVersion,
                 (unsigned long)vi.dwMinorVersion);
    }
}

static void make_local_ip(void)
{
    char hostname[256];
    struct addrinfo hints, *res = NULL, *ai;

    g_ip[0] = '\0';
    if (gethostname(hostname, sizeof(hostname)) == 0) {
        memset(&hints, 0, sizeof(hints));
        hints.ai_family = AF_INET;
        hints.ai_socktype = SOCK_STREAM;
        if (getaddrinfo(hostname, NULL, &hints, &res) == 0) {
            for (ai = res; ai; ai = ai->ai_next) {
                struct sockaddr_in *sin = (struct sockaddr_in *)ai->ai_addr;
                if (sin->sin_addr.s_addr == htonl(INADDR_LOOPBACK))
                    continue;
                if (inet_ntop(AF_INET, &sin->sin_addr, g_ip, sizeof(g_ip))) {
                    if (strcmp(g_ip, "0.0.0.0") != 0)
                        break;
                }
            }
            freeaddrinfo(res);
        }
    }
    if (!g_ip[0])
        snprintf(g_ip, sizeof(g_ip), "0.0.0.0");
}

static void fetch_public_ip(void)
{
    char ip[64] = "";
    if (sp_http_get_url("https://api.ipify.org", ip, sizeof(ip)) == 0) {
        /* ipify returns the bare address; validate loosely. */
        if (strchr(ip, '.') && strlen(ip) < 46 && !strchr(ip, '<')) {
            snprintf(g_ip, sizeof(g_ip), "%s", ip);
            return;
        }
    }
    make_local_ip();
}

/* -------------------------------------------------------- supabase helpers */

static int patch_clients(const char *fields_json)
{
    char path[512];
    sp_response resp;
    int rc;
    int ok = -1;

    snprintf(path, sizeof(path), "/rest/v1/clients?id=eq.%s", g_id);
    rc = sp_http_request("PATCH", path, fields_json, &resp);
    if (rc == 0 && resp.status >= 200 && resp.status < 300)
        ok = 0;
    else if (rc == 0)
        sp_log("clients patch failed: HTTP %d %s", resp.status,
             resp.body ? resp.body : "");
    else
        sp_log("clients patch transport error");
    sp_response_free(&resp);
    return ok;
}

static int register_client(void)
{
    char body[4096];
    char iso[64];
    char esc_host[512], esc_user[256], esc_os[320], esc_ip[128];
    sp_response resp;
    int ok = -1;

    iso_now(iso, sizeof(iso));
    sp_json_escape(g_hostname, esc_host, sizeof(esc_host));
    sp_json_escape(g_username, esc_user, sizeof(esc_user));
    sp_json_escape(g_os, esc_os, sizeof(esc_os));
    sp_json_escape(g_ip, esc_ip, sizeof(esc_ip));

    snprintf(body, sizeof(body),
             "{\"id\":\"%s\",\"hostname\":\"%s\",\"username\":\"%s\","
             "\"os\":\"%s\",\"ip\":\"%s\",\"last_seen\":\"%s\","
             "\"proxy_running\":false}",
             g_id, esc_host, esc_user, esc_os, esc_ip, iso);

    if (sp_http_request("POST", "/rest/v1/clients?on_conflict=id",
                        body, &resp) == 0 &&
        resp.status >= 200 && resp.status < 300)
        ok = 0;
    else if (resp.status != 0)
        sp_log("register failed: HTTP %d %s", resp.status,
             resp.body ? resp.body : "");
    sp_response_free(&resp);
    return ok;
}

static void heartbeat(void)
{
    char fields[1024];
    char iso[64];
    char esc_ip[128];

    if (g_beat_count % 4 == 0)
        fetch_public_ip();
    g_beat_count++;

    iso_now(iso, sizeof(iso));
    sp_json_escape(g_ip, esc_ip, sizeof(esc_ip));
    snprintf(fields, sizeof(fields),
             "{\"last_seen\":\"%s\",\"ip\":\"%s\"}", iso, esc_ip);
    if (patch_clients(fields) == 0)
        sp_log("health -> supabase (last_seen=%s ip=%s)", iso, g_ip);
}

static void set_proxy_state(int running, int port)
{
    char fields[256];
    if (running && port > 0)
        snprintf(fields, sizeof(fields),
                 "{\"proxy_running\":true,\"proxy_port\":%d}", port);
    else
        snprintf(fields, sizeof(fields),
                 "{\"proxy_running\":false,\"proxy_port\":null}");
    patch_clients(fields);
}

/* ---------------------------------------------------------------- commands */

static void ack_command(double id, const char *status)
{
    char path[256], body[768], iso[64], esc[512];
    sp_response resp;

    iso_now(iso, sizeof(iso));
    if (status) {
        sp_json_escape(status, esc, sizeof(esc));
        snprintf(body, sizeof(body),
                 "{\"executed_at\":\"%s\",\"status\":\"%s\"}", iso, esc);
    } else {
        snprintf(body, sizeof(body), "{\"executed_at\":\"%s\"}", iso);
    }
    snprintf(path, sizeof(path), "/rest/v1/commands?id=eq.%.0f", id);
    if (sp_http_request("PATCH", path, body, &resp) != 0)
        sp_log("command ack failed for id=%.0f", id);
    sp_response_free(&resp);
}

static void cmd_start_proxy(double cmd_id, const json_value *payload)
{
    int port = 8888;
    const char *user = "shark";
    const char *pass = "shark";

    if (payload && payload->type == JSON_OBJECT) {
        double p = json_number_get(payload, "port", 8888);
        const char *u = json_string_get(payload, "user", NULL);
        const char *pw = json_string_get(payload, "pass", NULL);
        if (p >= 1 && p <= 65535)
            port = (int)p;
        if (u && *u)
            user = u;
        if (pw && *pw)
            pass = pw;
    }

    if (sp_proxy_start(port, user, pass) == 0) {
        sp_log("proxy STARTED on 0.0.0.0:%d (user=%s)", port, user);
        set_proxy_state(1, port);
        ack_command(cmd_id, NULL);
    } else {
        char err[128];
        sp_log("proxy start FAILED on port %d (in use or blocked?)", port);
        snprintf(err, sizeof(err), "bind/listen failed on port %d", port);
        ack_command(cmd_id, err);
    }
}

static void cmd_stop_proxy(double cmd_id)
{
    sp_proxy_stop();
    sp_log("proxy STOPPED");
    set_proxy_state(0, 0);
    ack_command(cmd_id, NULL);
}

static void poll_commands(void)
{
    char path[512];
    sp_response resp;
    json_value *arr, *item;

    snprintf(path, sizeof(path),
             "/rest/v1/commands?client_id=eq.%s&executed_at=is.null"
             "&order=id.asc&limit=10",
             g_id);

    if (sp_http_request("GET", path, NULL, &resp) != 0)
        return;
    if (resp.status < 200 || resp.status >= 300 || !resp.body) {
        if (resp.status != 0)
            sp_log("command poll failed: HTTP %d", resp.status);
        sp_response_free(&resp);
        return;
    }

    arr = json_parse(resp.body);
    sp_response_free(&resp);
    if (!arr)
        return;

    for (item = arr->child; item; item = item->next) {
        double id;
        const char *cmd;
        json_value *payload;

        if (item->type != JSON_OBJECT)
            continue;
        id = json_number_get(item, "id", -1);
        cmd = json_string_get(item, "command", NULL);
        payload = json_object_get(item, "payload");
        if (id < 0 || !cmd)
            continue;

        sp_log("command received: %s (id=%.0f)", cmd, id);
        if (strcmp(cmd, "start_proxy") == 0)
            cmd_start_proxy(id, payload);
        else if (strcmp(cmd, "stop_proxy") == 0)
            cmd_stop_proxy(id);
        else
            ack_command(id, "unknown command");
    }
    json_free(arr);
}

/* ------------------------------------------------------------------- main */

static BOOL WINAPI on_ctrl(DWORD type)
{
    (void)type;
    g_quit = 1;
    return TRUE;
}

int main(void)
{
    WSADATA wsa;
    DWORD last_beat = 0, last_poll = 0;
    char user[128] = "";

    SetConsoleTitleA("SharkProxy Client");
    printf("\n");
    printf("  ============================================\n");
    printf("   SHARKPROXY CLIENT\n");
    printf("  ============================================\n\n");

    if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) {
        sp_log("WSAStartup failed");
        return 1;
    }

    if (sp_http_init(SHARK_SUPABASE_URL, SHARK_SUPABASE_KEY) != 0) {
        sp_log("could not open HTTP session for %s", SHARK_SUPABASE_URL);
        WSACleanup();
        return 1;
    }

    make_id();
    GetComputerNameA(g_hostname, &(DWORD){sizeof(g_hostname)});
    {
        DWORD ul = sizeof(user);
        GetUserNameA(user, &ul);
        snprintf(g_username, sizeof(g_username), "%s", user);
    }
    make_os();
    fetch_public_ip();

    sp_log("id       : %s", g_id);
    sp_log("hostname : %s", g_hostname);
    sp_log("user     : %s", g_username);
    sp_log("os       : %s", g_os);
    sp_log("ip       : %s", g_ip);
    sp_log("supabase : %s", SHARK_SUPABASE_URL);
    sp_log("build    : %s", SHARK_BUILD_ID);

    while (!g_quit && register_client() != 0) {
        sp_log("registering... retry in 10s");
        Sleep(10000);
    }
    if (g_quit)
        goto shutdown;
    sp_log("registered - appearing on the Clients page");

    SetConsoleCtrlHandler(on_ctrl, TRUE);

    while (!g_quit) {
        DWORD now = GetTickCount();
        if (now - last_beat >= HEARTBEAT_MS) {
            heartbeat();
            last_beat = now;
        }
        if (now - last_poll >= POLL_MS) {
            poll_commands();
            last_poll = now;
        }
        Sleep(500);
    }

    sp_log("shutting down...");
    if (sp_proxy_running()) {
        sp_proxy_stop();
        set_proxy_state(0, 0);
    }

shutdown:
    sp_http_shutdown();
    WSACleanup();
    return 0;
}
