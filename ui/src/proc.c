#include "proc.h"
#include "http_app.h"

#include <stdio.h>
#include <string.h>
#include <glib.h>

extern volatile int proc_runing;

void project_thread_stop(void)
{
    proc_runing = 0;
}

static int mcp_split(const char *url, char *host, size_t host_n, char *port, size_t port_n, const char **path)
{
    const char *s = url;
    const char *colon;
    const char *slash;
    size_t n;

    memcpy(port, "80", 3);
    *path = "/";
    if (strncmp(s, "http://", 7) != 0)
        return -1;
    s += 7;
    slash = strchr(s, '/');
    colon = strchr(s, ':');
    if (colon && (slash == NULL || colon < slash)) {
        n = (size_t)(colon - s);
        if (n >= host_n)
            return -1;
        memcpy(host, s, n);
        host[n] = 0;
        colon++;
        n = 0;
        while (colon[n] && colon[n] != '/' && n + 1 < port_n) {
            port[n] = colon[n];
            n++;
        }
        port[n] = 0;
    } else {
        n = slash ? (size_t)(slash - s) : strlen(s);
        if (n >= host_n)
            return -1;
        memcpy(host, s, n);
        host[n] = 0;
    }
    if (slash)
        *path = slash;
    return 0;
}

void *project_thread(void *start)
{
    ProcStart *ps = start;
    struct http_conn conn;
    char host[128];
    char port[8];
    const char *path = "/";
    const char *body =
        "{\"jsonrpc\":\"2.0\",\"id\":1,\"method\":\"initialize\","
        "\"params\":{\"protocolVersion\":\"2025-11-25\","
        "\"capabilities\":{},"
        "\"clientInfo\":{\"name\":\"project-ui\",\"version\":\"1.0\"}}}";
    const char *answer;
    int opened = 0;

    if (ps->url == NULL || mcp_split(ps->url, host, sizeof host, port, sizeof port, &path) != 0) {
        hall_post(ps->hall, "mcp: в манифесте нет url");
    } else if (http_init(&conn, &r3_tcp_driver, host, port) != 0) {
        hall_post(ps->hall, "mcp: нет соединения");
    } else {
        opened = 1;
        http_header(&conn, "Accept", "application/json, text/event-stream");
        http_header(&conn, "MCP-Protocol-Version", "2025-11-25");
        if (http_post(&conn, path, "application/json", body, strlen(body)) != 0)
            hall_post(ps->hall, "mcp: post не прошёл");
        else {
            answer = http_conn_body(&conn);
            hall_post(ps->hall, answer ? answer : "mcp: пустой ответ");
        }
    }

    while (proc_runing)
        g_usleep(200 * 1000);

    if (opened)
        http_close(&conn);
    hall_post(ps->hall, "нить project остановлена");
    return NULL;
}
