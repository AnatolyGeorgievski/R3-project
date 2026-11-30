/* rag-arxiv — утилита. Забирает абстракты arXiv и кладёт их в свою плиту.
 *
 * Я не ищу. Искать — rag-store find.
 * Один проход: --once. Без флага сплю и беру следующую страницу.
 * Готово прохода: на stderr число записей и путь плиты.
 */
#define _GNU_SOURCE
#include <ctype.h>
#include <errno.h>
#include "http_client.h"
#include <netdb.h>
#include <openssl/ssl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <unistd.h>

#define DIM 1024
#define MODEL_NAME "Qwen3-Embedding-0.6B-Q8_0"

static const char *arxiv_host = "export.arxiv.org";
static const char *embed_host = "127.0.0.1";
static int embed_port = 8081;
static const char *db_path = "/home/george/R3-net/rag.arxiv.db";
static const char *store_path = "/home/george/R3-net/rag.arxiv.store";
static const char *store_bin = "/home/george/R3-net/rag-store";
static const char *state_path = "/home/george/R3-net/rag.arxiv.start";

struct rec {
	char *path;
	char *text;
	float *v;
};

static struct rec *recs;
static int nrec, rec_cap, dim_db;

static char *https_get(const char *host, const char *url)
{
	char hdr[1024];
	char buf[8192];
	char *resp = NULL;
	size_t got = 0, cap = 0;
	struct addrinfo hints, *res = NULL;
	SSL_CTX *ctx = NULL;
	SSL *ssl = NULL;
	int fd = -1, n;

	memset(&hints, 0, sizeof hints);
	hints.ai_socktype = SOCK_STREAM;
	hints.ai_family = AF_INET;
	if (getaddrinfo(host, "443", &hints, &res) != 0)
		return NULL;
	fd = socket(res->ai_family, res->ai_socktype, res->ai_protocol);
	if (fd < 0 || connect(fd, res->ai_addr, res->ai_addrlen) != 0) {
		if (fd >= 0)
			close(fd);
		freeaddrinfo(res);
		return NULL;
	}
	freeaddrinfo(res);
	ctx = SSL_CTX_new(TLS_client_method());
	if (!ctx) {
		close(fd);
		return NULL;
	}
	SSL_CTX_set_default_verify_paths(ctx);
	SSL_CTX_set_verify(ctx, SSL_VERIFY_PEER, NULL);
	ssl = SSL_new(ctx);
	SSL_set_fd(ssl, fd);
	SSL_set_tlsext_host_name(ssl, host);
	if (SSL_connect(ssl) != 1) {
		SSL_free(ssl);
		SSL_CTX_free(ctx);
		close(fd);
		return NULL;
	}
	n = snprintf(hdr, sizeof hdr,
		     "GET %s HTTP/1.0\r\nHost: %s\r\nUser-Agent: rag-arxiv/0.1\r\nConnection: close\r\n\r\n",
		     url, host);
	if (SSL_write(ssl, hdr, n) != n) {
		SSL_free(ssl);
		SSL_CTX_free(ctx);
		close(fd);
		return NULL;
	}
	while ((n = SSL_read(ssl, buf, sizeof buf)) > 0) {
		if (got + (size_t)n + 1 > cap) {
			cap = cap ? cap * 2 : 16384;
			while (cap < got + (size_t)n + 1)
				cap *= 2;
			resp = realloc(resp, cap);
			if (!resp) {
				SSL_free(ssl);
				SSL_CTX_free(ctx);
				close(fd);
				return NULL;
			}
		}
		memcpy(resp + got, buf, (size_t)n);
		got += (size_t)n;
	}
	SSL_shutdown(ssl);
	SSL_free(ssl);
	SSL_CTX_free(ctx);
	close(fd);
	if (!resp)
		return NULL;
	resp[got] = 0;
	return resp;
}

static int parse_vec(const char *json, float *v, int *dim)
{
	const char *p = strstr(json, "\"embedding\"");
	const char *b;
	int n = 0;

	if (!p)
		return -1;
	b = strchr(p, '[');
	if (!b)
		return -1;
	if (b[1] == '[')
		b++;
	b++;
	while (*b && *b != ']') {
		char *end = NULL;
		float x;

		while (*b == ',' || *b == ' ' || *b == '\n' || *b == '\r' || *b == '\t')
			b++;
		if (*b == ']')
			break;
		x = strtof(b, &end);
		if (end == b || n >= DIM)
			return -1;
		v[n++] = x;
		b = end;
	}
	*dim = n;
	return n == DIM ? 0 : -1;
}

/* text и v не NULL. */
static int embed(const char *text, float *v)
{
	GString *body = http_session_body();
	GString *resp = http_session_resp();
	const char *payload;
	int dim = 0;

	g_string_append(body, "{\"content\": \"");
	json_escape_append(body, text, strlen(text));
	g_string_append(body, "\"}");
	if (http_post(resp, embed_host, embed_port, "/embedding",
		      "application/json", body->str, body->len) != 0)
		return -1;
	payload = http_body(resp);
	return payload ? parse_vec(payload, v, &dim) : -1;
}

static int push_rec(const char *path, const char *text, const float *v)
{
	struct rec *r;

	if (nrec == rec_cap) {
		rec_cap = rec_cap ? rec_cap * 2 : 32;
		recs = realloc(recs, (size_t)rec_cap * sizeof *recs);
		if (!recs)
			return -1;
	}
	r = &recs[nrec];
	r->path = strdup(path);
	r->text = strdup(text);
	r->v = malloc(DIM * sizeof(float));
	if (!r->path || !r->text || !r->v)
		return -1;
	memcpy(r->v, v, DIM * sizeof(float));
	nrec++;
	return 0;
}

static int write_db(void)
{
	FILE *fp = fopen(db_path, "wb");
	uint32_t ver = 1, d = DIM, c = (uint32_t)nrec;
	char model[64];
	int i;

	if (!fp)
		return -1;
	memset(model, 0, sizeof model);
	snprintf(model, sizeof model, "%s", MODEL_NAME);
	fwrite("RAG1", 1, 4, fp);
	fwrite(&ver, 4, 1, fp);
	fwrite(&d, 4, 1, fp);
	fwrite(&c, 4, 1, fp);
	fwrite(model, 1, 64, fp);
	for (i = 0; i < nrec; i++) {
		uint32_t lp = (uint32_t)strlen(recs[i].path);
		uint32_t lt = (uint32_t)strlen(recs[i].text);

		fwrite(&lp, 4, 1, fp);
		fwrite(recs[i].path, 1, lp, fp);
		fwrite(&lt, 4, 1, fp);
		fwrite(recs[i].text, 1, lt, fp);
		fwrite(recs[i].v, sizeof(float), DIM, fp);
	}
	fclose(fp);
	return 0;
}

static void decode_copy(const char *s, size_t n, char *dst, size_t cap)
{
	size_t i = 0, j = 0;

	while (i < n && j + 1 < cap) {
		if (s[i] == '&') {
			if (!strncmp(s + i, "&amp;", 5)) {
				dst[j++] = '&';
				i += 5;
				continue;
			}
			if (!strncmp(s + i, "&lt;", 4)) {
				dst[j++] = '<';
				i += 4;
				continue;
			}
			if (!strncmp(s + i, "&gt;", 4)) {
				dst[j++] = '>';
				i += 4;
				continue;
			}
			if (!strncmp(s + i, "&quot;", 6)) {
				dst[j++] = '"';
				i += 6;
				continue;
			}
			if (!strncmp(s + i, "&apos;", 6)) {
				dst[j++] = '\'';
				i += 6;
				continue;
			}
		}
		if (s[i] == '\n' || s[i] == '\r' || s[i] == '\t')
			dst[j++] = ' ';
		else
			dst[j++] = s[i];
		i++;
	}
	dst[j] = 0;
	while (j > 0 && dst[j - 1] == ' ')
		dst[--j] = 0;
}

static int tag_text(const char *entry, const char *tag, char *dst, size_t cap)
{
	char open[32];
	const char *p, *gt, *end;
	size_t n;

	snprintf(open, sizeof open, "<%s", tag);
	p = strstr(entry, open);
	if (!p)
		return -1;
	gt = strchr(p, '>');
	if (!gt)
		return -1;
	gt++;
	end = strstr(gt, "</");
	if (!end || end < gt)
		return -1;
	n = (size_t)(end - gt);
	decode_copy(gt, n, dst, cap);
	return dst[0] ? 0 : -1;
}

static int rebuild_store(void)
{
	pid_t pid = fork();
	int st;

	if (pid < 0)
		return -1;
	if (pid == 0) {
		execl(store_bin, "rag-store", "build", db_path, store_path, (char *)NULL);
		_exit(127);
	}
	if (waitpid(pid, &st, 0) < 0)
		return -1;
	return st == 0 ? 0 : -1;
}

static int one_page(int start, int max_results)
{
	char url[256];
	char *resp, *body, *p;
	int got = 0;

	snprintf(url, sizeof url,
		 "/api/query?search_query=ti:hyperplane&start=%d&max_results=%d",
		 start, max_results);
	resp = https_get(arxiv_host, url);
	if (!resp)
		return -1;
	body = strstr(resp, "\r\n\r\n");
	if (body)
		body += 4;
	if (!body) {
		free(resp);
		return -1;
	}
	nrec = 0;
	dim_db = DIM;
	p = body;
	while ((p = strstr(p, "<entry>"))) {
		char *end = strstr(p, "</entry>");
		char id[256], title[512], summary[4096], text[4700];
		float v[DIM];

		if (!end)
			break;
		*end = 0;
		if (tag_text(p, "id", id, sizeof id) == 0 &&
		    tag_text(p, "title", title, sizeof title) == 0 &&
		    tag_text(p, "summary", summary, sizeof summary) == 0) {
			snprintf(text, sizeof text, "%s\n%s", title, summary);
			if (embed(text, v) == 0 && push_rec(id, text, v) == 0) {
				fprintf(stderr, "%s\n", title);
				got++;
			} else {
				fprintf(stderr, "embed fail %s\n", id);
			}
		}
		*end = '<';
		p = end + 8;
	}
	free(resp);
	if (got == 0 || write_db() != 0)
		return -1;
	fprintf(stderr, "записей %d\n", nrec);
	if (rebuild_store() != 0)
		return -1;
	fprintf(stderr, "плита %s\n", store_path);
	return got;
}

static int load_start(void)
{
	FILE *fp = fopen(state_path, "r");
	int start = 0;

	if (!fp)
		return 0;
	if (fscanf(fp, "%d", &start) != 1)
		start = 0;
	fclose(fp);
	return start < 0 ? 0 : start;
}

static void save_start(int start)
{
	FILE *fp = fopen(state_path, "w");

	if (!fp)
		return;
	fprintf(fp, "%d\n", start);
	fclose(fp);
}

int main(int argc, char **argv)
{
	int once = 0;
	int pause = 3600;
	int page = 8;
	int i, start, got;

	for (i = 1; i < argc; i++) {
		if (!strcmp(argv[i], "--once"))
			once = 1;
		else if (!strcmp(argv[i], "--sleep") && i + 1 < argc)
			pause = atoi(argv[++i]);
		else if (!strcmp(argv[i], "--max") && i + 1 < argc)
			page = atoi(argv[++i]);
		else {
			fprintf(stderr, "rag-arxiv [--once] [--sleep СЕКУНДЫ] [--max N]\n");
			return 2;
		}
	}
	if (page < 1)
		page = 1;
	if (page > 50)
		page = 50;
	for (;;) {
		start = load_start();
		got = one_page(start, page);
		if (got < 0)
			return 1;
		save_start(start + got);
		if (once)
			return 0;
		sleep((unsigned)pause);
	}
}
