#include "http_app.h"

#include <errno.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>

static __thread GString *tl_body = NULL;
static __thread GString *tl_resp = NULL;

GString *http_session_body(void)
{
	if (!tl_body)
		tl_body = g_string_sized_new(4096);
	else
		g_string_truncate(tl_body, 0);
	return tl_body;
}

GString *http_session_resp(void)
{
	if (!tl_resp)
		tl_resp = g_string_sized_new(8192);
	else
		g_string_truncate(tl_resp, 0);
	return tl_resp;
}

void json_escape_append(GString *dst, const char *s, size_t n)
{
	size_t i;

	for (i = 0; i < n; i++) {
		unsigned char ch = (unsigned char)s[i];

		if (ch == '"' || ch == '\\') {
			g_string_append_c(dst, '\\');
			g_string_append_c(dst, (char)ch);
		} else if (ch == '\n') {
			g_string_append(dst, "\\n");
		} else if (ch == '\r') {
			g_string_append(dst, "\\r");
		} else if (ch == '\t') {
			g_string_append(dst, "\\t");
		} else if (ch < 0x20) {
			char u[8];
			int k = snprintf(u, sizeof u, "\\u%04x", ch);

			g_string_append_len(dst, u, k);
		} else {
			g_string_append_c(dst, (char)ch);
		}
	}
}

int http_header(struct http_conn *c, const char *name, const char *value)
{
	if (!c || c->nhdr >= 8 || !name || !value)
		return -1;
	c->hdr[c->nhdr].name = name;
	c->hdr[c->nhdr].value = value;
	c->nhdr++;
	return 0;
}

int http_init(struct http_conn *c, R3BusDriver *drv, const char *host, const char *port)
{
	void *hdl;

	if (!c || !drv || !drv->init || !host || !port)
		return -1;
	memset(c, 0, sizeof *c);
	c->drv = drv;
	snprintf(c->host, sizeof c->host, "%s", host);
	snprintf(c->port, sizeof c->port, "%s", port);
	c->keepalive = 1;
	c->resp = g_string_sized_new(8192);
	hdl = drv->init(c->host, c->port);
	if (!hdl) {
		g_string_free(c->resp, TRUE);
		c->resp = NULL;
		return -1;
	}
	c->hdl = hdl;
	return 0;
}

void http_close(struct http_conn *c)
{
	if (!c)
		return;
	if (c->drv && c->drv->close && c->hdl)
		c->drv->close(c->hdl);
	c->hdl = NULL;
	if (c->resp) {
		g_string_free(c->resp, TRUE);
		c->resp = NULL;
	}
}

static int send_full(struct http_conn *c, const void *p, size_t n)
{
	const char *s = p;

	while (n) {
		int k = c->drv->send(c->hdl, s, n);

		if (k < 0) {
			if (errno == EINTR)
				continue;
			return -1;
		}
		if (k == 0)
			return -1;
		s += k;
		n -= (size_t)k;
	}
	return 0;
}

static int header_value(const char *hdr, size_t n, const char *key, size_t *out)
{
	size_t klen = strlen(key);
	const char *p = hdr;
	const char *end = hdr + n;

	while (p < end) {
		const char *nl = memchr(p, '\n', (size_t)(end - p));
		size_t linelen = nl ? (size_t)(nl - p) : (size_t)(end - p);

		if (linelen >= klen && strncasecmp(p, key, klen) == 0) {
			const char *v = p + klen;

			while (v < p + linelen && (*v == ' ' || *v == '\t'))
				v++;
			*out = strtoul(v, NULL, 10);
			return 0;
		}
		if (!nl)
			break;
		p = nl + 1;
	}
	return -1;
}

static int recv_message(struct http_conn *c)
{
	char buf[4096];
	const char *sep;
	size_t head, body, need;
	int have_len = 0;

	g_string_truncate(c->resp, 0);
	for (;;) {
		int n = c->drv->recv(c->hdl, buf, sizeof buf);

		if (n < 0) {
			if (errno == EINTR)
				continue;
			return c->resp->len ? 0 : -1;
		}
		if (n == 0)
			break;
		g_string_append_len(c->resp, buf, n);
		sep = strstr(c->resp->str, "\r\n\r\n");
		if (!sep)
			continue;
		head = (size_t)(sep - c->resp->str) + 4;
		body = c->resp->len - head;
		if (header_value(c->resp->str, head, "Content-Length:", &need) == 0) {
			have_len = 1;
			if (body >= need)
				break;
		} else if (c->keepalive) {
			return -1;
		}
	}
	if (!c->resp->len)
		return -1;
	if (have_len)
		return 0;
	return strstr(c->resp->str, "\r\n\r\n") ? 0 : -1;
}

static int request(struct http_conn *c, const char *method, const char *uri,
		   const char *content_type, const char *body, size_t body_len)
{
	char hdr[2048];
	int n, i;
	const char *conn = c->keepalive ? "keep-alive" : "close";

	if (!c->hdl || !uri)
		return -1;
	if (body) {
		n = snprintf(hdr, sizeof hdr,
			     "%s %s HTTP/1.1\r\n"
			     "Host: %s\r\n"
			     "Connection: %s\r\n"
			     "Content-Type: %s\r\n"
			     "Content-Length: %zu\r\n",
			     method, uri, c->host, conn, content_type, body_len);
	} else {
		n = snprintf(hdr, sizeof hdr,
			     "%s %s HTTP/1.1\r\n"
			     "Host: %s\r\n"
			     "Connection: %s\r\n"
			     "Accept: */*\r\n",
			     method, uri, c->host, conn);
	}
	if (n < 0 || n >= (int)sizeof hdr)
		return -1;
	for (i = 0; i < c->nhdr; i++) {
		int k = snprintf(hdr + n, sizeof hdr - (size_t)n, "%s: %s\r\n",
				 c->hdr[i].name, c->hdr[i].value);

		if (k < 0 || n + k >= (int)sizeof hdr)
			return -1;
		n += k;
	}
	if (n + 2 >= (int)sizeof hdr)
		return -1;
	hdr[n++] = '\r';
	hdr[n++] = '\n';
	if (send_full(c, hdr, (size_t)n) != 0)
		return -1;
	if (body && body_len && send_full(c, body, body_len) != 0)
		return -1;
	return recv_message(c);
}

int http_get(struct http_conn *c, const char *uri)
{
	return request(c, "GET", uri, NULL, NULL, 0);
}

int http_post(struct http_conn *c, const char *uri, const char *content_type,
	      const char *body, size_t body_len)
{
	return request(c, "POST", uri, content_type, body, body_len);
}

const char *http_conn_body(const struct http_conn *c)
{
	if (!c || !c->resp)
		return NULL;
	return http_body(c->resp);
}

const char *http_body(const GString *resp)
{
	const char *p;

	if (!resp)
		return NULL;
	p = strstr(resp->str, "\r\n\r\n");
	return p ? p + 4 : NULL;
}

int http_call(GString *resp, R3BusDriver *drv, const char *host, int port,
	      const char *method, const char *uri, const char *content_type,
	      const char *body, size_t body_len)
{
	struct http_conn c;
	char pbuf[16];
	int rc;

	snprintf(pbuf, sizeof pbuf, "%d", port);
	if (http_init(&c, drv, host, pbuf) != 0)
		return -1;
	c.keepalive = 0;
	if (method && method[0] == 'P')
		rc = http_post(&c, uri, content_type, body, body_len);
	else
		rc = http_get(&c, uri);
	if (rc == 0 && resp) {
		g_string_truncate(resp, 0);
		g_string_append_len(resp, c.resp->str, c.resp->len);
	}
	http_close(&c);
	return rc;
}
