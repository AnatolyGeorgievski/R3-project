#ifndef HTTP_APP_H
#define HTTP_APP_H

#include "glib.h"
#include "r3_driver.h"
#include <stddef.h>

/* Соединение держит выбранный драйвер: TCP, TLS или прокси.
 * init открывает. get и post соединение не закрывают.
 * Пока keepalive не ноль, в шапке Connection: keep-alive.
 * close закрывает. Одноразовый вызов — http_call: init, метод, close.
 * Запись If-Match и другие поля — http_header до метода.
 */

struct http_hdr {
	const char *name;
	const char *value;
};

struct http_conn {
	R3BusDriver *drv;
	void *hdl;
	char host[256];
	char port[16];
	int keepalive;
	struct http_hdr hdr[8];
	int nhdr;
	GString *resp;
};

int http_init(struct http_conn *c, R3BusDriver *drv, const char *host, const char *port);
int http_get(struct http_conn *c, const char *uri);
int http_post(struct http_conn *c, const char *uri, const char *content_type,
	      const char *body, size_t body_len);
void http_close(struct http_conn *c);
const char *http_conn_body(const struct http_conn *c);
const char *http_body(const GString *resp);
int http_header(struct http_conn *c, const char *name, const char *value);

/* init, метод, close. keepalive на этом пути ноль. */
int http_call(GString *resp, R3BusDriver *drv, const char *host, int port,
	      const char *method, const char *uri, const char *content_type,
	      const char *body, size_t body_len);

GString *http_session_body(void);
GString *http_session_resp(void);
void json_escape_append(GString *dst, const char *s, size_t n);

#endif
