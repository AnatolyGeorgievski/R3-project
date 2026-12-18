#include "proc.h"
#include "http_app.h"
#include "json.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <glib.h>

extern volatile int proc_runing;

volatile int chat_flag;
volatile int chat_seq;
struct chat_note *chat_notes;
struct chat_res *chat_resources;
char chat_pick[512];
char chat_status[160];
volatile int chat_status_seq;
static char chat_draft[8192];

int chat_queue(const char *text)
{
    if (!text || !text[0] || (chat_flag & CHAT_SEND))
        return -1;
    snprintf(chat_draft, sizeof chat_draft, "%s", text);
    chat_flag |= CHAT_SEND;
    return 0;
}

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

static int http_status(const struct http_conn *c)
{
    const char *s;
    const char *sp;

    if (!c || !c->resp)
        return 0;
    s = c->resp->str;
    if (strncmp(s, "HTTP/", 5) != 0)
        return 0;
    sp = strchr(s, ' ');
    return sp ? atoi(sp + 1) : 0;
}

static void bearer_load(char *dst, size_t n)
{
    const char *env = getenv("MCP_BEARER");
    FILE *fp;
    char raw[256];

    dst[0] = 0;
    if (env && env[0]) {
        if (strncmp(env, "Bearer ", 7) == 0)
            snprintf(dst, n, "%s", env);
        else
            snprintf(dst, n, "Bearer %s", env);
        return;
    }
    fp = fopen("/etc/lucien/mcp.key", "r");
    if (!fp)
        return;
    if (fgets(raw, sizeof raw, fp)) {
        size_t len = strlen(raw);
        while (len && (raw[len - 1] == '\n' || raw[len - 1] == '\r'))
            raw[--len] = 0;
        if (len)
            snprintf(dst, n, "Bearer %s", raw);
    }
    fclose(fp);
}

static int mcp_post(const char *host, const char *port, const char *path,
                    const char *auth, const char *body, GString *resp)
{
    struct http_conn conn;

    if (http_init(&conn, &r3_tcp_driver, host, port) != 0)
        return -1;
    http_header(&conn, "Accept", "application/json, text/event-stream");
    http_header(&conn, "MCP-Protocol-Version", "2025-11-25");
    if (auth && auth[0])
        http_header(&conn, "Authorization", auth);
    if (http_post(&conn, path, "application/json", body, strlen(body)) != 0
        || http_status(&conn) != 200) {
        http_close(&conn);
        return -1;
    }
    if (resp) {
        const char *answer = http_conn_body(&conn);
        g_string_truncate(resp, 0);
        if (answer)
            g_string_append(resp, answer);
    }
    http_close(&conn);
    return 0;
}

static int bubble_text(GString *buf, JsonNode *msg)
{
    GSList *parts = json_object_get_array(msg, g_quark_from_static_string("content"));
    int flags = 0;

    for (; parts; parts = parts->next) {
        JsonNode *part = parts->data;
        const char *type = json_object_get_string(part, g_quark_from_static_string("type"), "");
        const char *bit = NULL;

        if (strcmp(type, "text") == 0) {
            bit = json_object_get_string(part, g_quark_from_static_string("text"), "");
            if (bit && strchr(bit, '\\'))
                json_unescape_inline((char *)bit, (size_t)-1);
        }
        else if (strcmp(type, "resource_link") == 0) {
            flags |= CHAT_FILE;
            bit = json_object_get_string(part, g_quark_from_static_string("name"), "");
        } else if (strcmp(type, "image") == 0) {
            flags |= CHAT_IMAGE;
            bit = json_object_get_string(part, g_quark_from_static_string("mimeType"), "");
        }
        if (!bit || !bit[0])
            continue;
        if (buf->len)
            g_string_append_c(buf, '\n');
        g_string_append(buf, bit);
    }
    return flags;
}

static struct chat_note *note_tail;
static char chat_open[256];

static void notes_clear(void)
{
    while (chat_notes) {
        struct chat_note *n = chat_notes;

        chat_notes = n->next;
        g_free(n->from);
        g_free(n->when);
        g_free(n->text);
        g_free(n);
    }
    note_tail = NULL;
}

static void chat_show(const char *me, JsonNode *msg)
{
    const char *from = json_object_get_string(msg, g_quark_from_static_string("name"), "");
    uint32_t ts = json_object_get_uint(msg, g_quark_from_static_string("ts"), 0);
    char when[16];
    GString *body;
    struct chat_note *note;
    int flags;

    if (!from[0])
        from = json_object_get_string(msg, g_quark_from_static_string("role"), "");
    when[0] = 0;
    if (ts) {
        time_t t = ts;
        struct tm local = *localtime(&t);
        strftime(when, sizeof when, "%d.%m %H:%M", &local);
    }
    body = g_string_sized_new(128);
    flags = bubble_text(body, msg);
    if (!body->len) {
        g_string_free(body, TRUE);
        return;
    }
    if (me && me[0] && strcmp(from, me) == 0)
        flags |= CHAT_MINE;
    note = g_new0(struct chat_note, 1);
    note->from = g_strdup(from);
    note->when = g_strdup(when);
    note->text = g_string_free(body, FALSE);
    note->flags = flags;
    if (note_tail)
        note_tail->next = note;
    else
        chat_notes = note;
    note_tail = note;
}

static void journal_show(const char *me, char *text)
{
    char *line = text;

    while (line && *line) {
        char *end = strchr(line, '\n');
        JsonNode *msg;

        if (end)
            *end = 0;
        if (*line) {
            msg = json_value(line, NULL, NULL);
            if (msg && msg->type == JSON_OBJECT)
                chat_show(me, msg);
            json_free(msg);
        }
        if (!end)
            break;
        *end = '\n';
        line = end + 1;
    }
}

static void resources_take(JsonNode *root)
{
    JsonNode *result = json_object_get(root, g_quark_from_static_string("result"));
    GSList *list;
    struct chat_res *tail = NULL;

    if (!result)
        return;
    list = json_object_get_array(result, g_quark_from_static_string("resources"));
    for (; list; list = list->next) {
        JsonNode *item = list->data;
        struct chat_res *row = g_new0(struct chat_res, 1);

        row->name = g_strdup(json_object_get_string(item, g_quark_from_static_string("name"), ""));
        row->uri = g_strdup(json_object_get_string(item, g_quark_from_static_string("uri"), ""));
        row->mime = g_strdup(json_object_get_string(item, g_quark_from_static_string("mimeType"), ""));
        if (tail)
            tail->next = row;
        else
            chat_resources = row;
        tail = row;
    }
}

static void choose_journal(const char *chat, char *dst, size_t n)
{
    char want[160];
    struct chat_res *r;
    struct chat_res *first = NULL;

    snprintf(want, sizeof want, "coord://%s/journal", chat && chat[0] ? chat : "default");
    for (r = chat_resources; r; r = r->next) {
        if (!r->uri || !strstr(r->uri, "/journal"))
            continue;
        if (!first)
            first = r;
        if (strcmp(r->uri, want) == 0) {
            snprintf(dst, n, "%s", r->uri);
            return;
        }
    }
    snprintf(dst, n, "%s", first && first->uri ? first->uri : want);
}

static const char *journal_text(JsonNode *root);

static void status_set(const char *text)
{
    snprintf(chat_status, sizeof chat_status, "%s", text ? text : "");
    chat_status_seq++;
}

static int coord_post_send(const char *host, const char *port, const char *path,
                           const char *auth, const char *project, const char *name,
                           const char *text, GString *resp)
{
    GString *body = g_string_sized_new(256);
    int rc;

    g_string_append(body,
        "{\"jsonrpc\":\"2.0\",\"id\":4,\"method\":\"tools/call\","
        "\"params\":{\"name\":\"coord\",\"arguments\":{\"$1\":\"post\",\"p\":\"");
    json_escape_append(body, project && project[0] ? project : "default",
        strlen(project && project[0] ? project : "default"));
    g_string_append(body, "\",\"r\":\"user\",\"n\":\"");
    json_escape_append(body, name ? name : "", strlen(name ? name : ""));
    g_string_append(body, "\",\"c\":\"");
    json_escape_append(body, text ? text : "", strlen(text ? text : ""));
    g_string_append(body, "\"}}}");
    rc = mcp_post(host, port, path, auth, body->str, resp);
    if (rc == 0 && (!resp->str || !strstr(resp->str, "status: ok")))
        rc = -1;
    g_string_free(body, TRUE);
    return rc;
}

static char *journal_seen;

/* 0 — текст новый, заметки пересобраны. 1 — тот же журнал. -1 — нет ответа. */
static int journal_load(const char *host, const char *port, const char *path,
                        const char *auth, const char *uri, const char *me, GString *resp)
{
    char body[512];
    JsonNode *root;
    char *text = NULL;
    const char *got;
    int same_uri;

    if (!uri || !uri[0])
        return -1;
    same_uri = chat_open[0] && strcmp(chat_open, uri) == 0;
    snprintf(body, sizeof body,
             "{\"jsonrpc\":\"2.0\",\"id\":3,\"method\":\"resources/read\",\"params\":{\"uri\":\"%s\"}}",
             uri);
    if (mcp_post(host, port, path, auth, body, resp) != 0)
        return -1;
    root = json_value(resp->str, NULL, NULL);
    got = root ? journal_text(root) : NULL;
    if (got) {
        text = g_strdup(got);
        json_unescape_inline(text, (size_t)-1);
    }
    json_free(root);
    if (!text)
        text = g_strdup("");
    if (same_uri && journal_seen && strcmp(text, journal_seen) == 0) {
        g_free(text);
        return 1;
    }
    g_free(journal_seen);
    journal_seen = text;
    snprintf(chat_open, sizeof chat_open, "%s", uri);
    notes_clear();
    if (journal_seen[0])
        journal_show(me, journal_seen);
    return 0;
}

static const char *journal_text(JsonNode *root)
{
    JsonNode *result = json_object_get(root, g_quark_from_static_string("result"));
    GSList *contents;
    JsonNode *item;

    if (!result)
        return NULL;
    contents = json_object_get_array(result, g_quark_from_static_string("contents"));
    if (!contents || !contents->data)
        return NULL;
    item = contents->data;
    return json_object_get_string(item, g_quark_from_static_string("text"), NULL);
}

void *project_thread(void *start)
{
    ProcStart *ps = start;
    char host[128];
    char port[8];
    char auth[320];
    char open_uri[256];
    const char *path = "/";
    GString *resp = NULL;
    gint64 next_poll = 0;
    const char *init =
        "{\"jsonrpc\":\"2.0\",\"id\":1,\"method\":\"initialize\","
        "\"params\":{\"protocolVersion\":\"2025-11-25\","
        "\"capabilities\":{},"
        "\"clientInfo\":{\"name\":\"project-ui\",\"version\":\"1.0\"}}}";
    const char *list =
        "{\"jsonrpc\":\"2.0\",\"id\":2,\"method\":\"resources/list\",\"params\":{}}";

    chat_flag = 0;
    if (ps->url == NULL || mcp_split(ps->url, host, sizeof host, port, sizeof port, &path) != 0) {
        chat_flag = CHAT_FAIL;
    } else {
        if (ps->auth && ps->auth[0])
            snprintf(auth, sizeof auth, "%s", ps->auth);
        else
            bearer_load(auth, sizeof auth);
        resp = g_string_sized_new(4096);
        if (mcp_post(host, port, path, auth, init, resp) != 0
            || mcp_post(host, port, path, auth, list, resp) != 0) {
            chat_flag = CHAT_FAIL;
        } else {
            JsonNode *root = json_value(resp->str, NULL, NULL);

            if (root)
                resources_take(root);
            json_free(root);
            choose_journal(ps->chat, open_uri, sizeof open_uri);
            if (journal_load(host, port, path, auth, open_uri, ps->name, resp) < 0)
                chat_flag = CHAT_FAIL;
            else
                chat_flag = chat_notes ? CHAT_READY : CHAT_EMPTY;
            chat_seq++;
            next_poll = g_get_monotonic_time() + 2 * G_TIME_SPAN_SECOND;
        }
    }

    while (proc_runing && resp) {
        int busy = 0;

        if (chat_flag & CHAT_SEND) {
            char text[sizeof chat_draft];
            const char *uri = chat_open[0] ? chat_open : open_uri;
            int rc;

            snprintf(text, sizeof text, "%s", chat_draft);
            chat_flag &= ~CHAT_SEND;
            busy = 1;
            rc = coord_post_send(host, port, path, auth, ps->chat, ps->name, text, resp) == 0
                ? journal_load(host, port, path, auth, uri, ps->name, resp) : -1;
            if (rc >= 0) {
                chat_flag = (chat_flag & (CHAT_PICK | CHAT_SEND))
                    | (chat_notes ? CHAT_READY : CHAT_EMPTY);
                if (rc == 0)
                    chat_seq++;
                next_poll = g_get_monotonic_time() + 2 * G_TIME_SPAN_SECOND;
            } else {
                status_set("отправка не прошла");
            }
        }
        if (chat_flag & CHAT_PICK) {
            char uri[512];
            int rc;

            snprintf(uri, sizeof uri, "%s", chat_pick);
            chat_flag &= ~CHAT_PICK;
            busy = 1;
            if (strstr(uri, "/journal")) {
                rc = journal_load(host, port, path, auth, uri, ps->name, resp);
                if (rc >= 0) {
                    chat_flag = (chat_flag & (CHAT_PICK | CHAT_SEND))
                        | (chat_notes ? CHAT_READY : CHAT_EMPTY);
                    if (rc == 0)
                        chat_seq++;
                    next_poll = g_get_monotonic_time() + 2 * G_TIME_SPAN_SECOND;
                }
            }
        }
        if (!busy && g_get_monotonic_time() >= next_poll) {
            const char *uri = chat_open[0] ? chat_open : open_uri;
            int rc = journal_load(host, port, path, auth, uri, ps->name, resp);

            next_poll = g_get_monotonic_time() + 2 * G_TIME_SPAN_SECOND;
            if (rc == 0) {
                chat_flag = (chat_flag & (CHAT_PICK | CHAT_SEND))
                    | (chat_notes ? CHAT_READY : CHAT_EMPTY);
                chat_seq++;
            } else if (rc < 0) {
                status_set("чат: журнал не прочитан");
            }
        }
        g_usleep(200 * 1000);
    }
    if (resp)
        g_string_free(resp, TRUE);
    return NULL;
}

void chat_dump(void)
{
    struct chat_res *r;
    struct chat_note *n;

    for (r = chat_resources; r; r = r->next)
        printf("tree %s %s %s\n", r->name ? r->name : "", r->uri ? r->uri : "", r->mime ? r->mime : "");
    if (chat_open[0])
        printf("open %s\n", chat_open);
    if (chat_flag & CHAT_FAIL) {
        printf("fail\n");
        return;
    }
    if (chat_flag & CHAT_EMPTY) {
        printf("empty\n");
        return;
    }
    for (n = chat_notes; n; n = n->next) {
        printf("%s%s%s%s %s\n",
               (n->flags & CHAT_MINE) ? "mine " : "",
               (n->flags & CHAT_FILE) ? "file " : "",
               (n->flags & CHAT_IMAGE) ? "image " : "",
               n->when, n->from);
        printf("%s\n", n->text);
    }
}
