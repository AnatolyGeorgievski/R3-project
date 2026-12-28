/* rag-arxiv — утилита. Забирает абстракты arXiv и кладёт их в свою плиту.
 *
 * Я не ищу. Искать — rag-store find.
 * Один проход: --once. Без флага сплю и беру следующую страницу.
 * Готово прохода: на stderr число записей и путь плиты.
 * Метаданные arXiv беру из OpenAlex. export.arxiv.org/api с этой машины
 * отвечает 403 до разбора запроса. Плита прежняя: arxiv.db.
 */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include "http_app.h"
#include "json.h"
#include "project_config.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#define DIM 1024
#define TAG(x) g_quark_from_string(#x)

#ifdef EPRINT
static const char *crawl_name = "eprint";
#else
static const char *crawl_name = "arxiv";
#endif
static char db_path[512] = "";
static char store_path[512] = "";
static char seen_path[512] = "";
static char state_path[512] = "";
static char var_dir[512] = "";
static const char *crawl_host = NULL;
static const char *embed_host = NULL;
static uint16_t    embed_port = 0;
static const char *store_bin = NULL;
static const char *model_name = NULL;
static char *query = NULL;

struct rec {
	char *path;
	char *text;
	float *v;
};

static struct rec *recs = NULL;
static int nrec = 0;
static int rec_cap = 0;
static int dim_db = 0;

static char *https_get_ua(const char *host, const char *url, const char *ua)
{
	int sp[2];
	pid_t pid;
	int st;
	char full[2048];
	char buf[8192];
	char *resp = NULL;
	size_t got = 0, cap = 0;
	ssize_t n;

	snprintf(full, sizeof full, "https://%s%s", host, url);
	if (pipe(sp) != 0)
		return NULL;
	pid = fork();
	if (pid < 0) {
		close(sp[0]);
		close(sp[1]);
		return NULL;
	}
	if (pid == 0) {
		dup2(sp[1], 1);
		close(sp[0]);
		close(sp[1]);
		if (ua)
			execlp("curl", "curl", "-fsS", "--max-time", "40", "-A", ua, full, (char *)NULL);
		else
			execlp("curl", "curl", "-fsS", "--max-time", "40", full, (char *)NULL);
		_exit(127);
	}
	close(sp[1]);
	while ((n = read(sp[0], buf, sizeof buf)) > 0) {
		if (got + (size_t)n + 1 > cap) {
			cap = cap ? cap * 2 : 16384;
			while (cap < got + (size_t)n + 1)
				cap *= 2;
			resp = realloc(resp, cap);
			if (!resp) {
				close(sp[0]);
				waitpid(pid, &st, 0);
				return NULL;
			}
		}
		memcpy(resp + got, buf, (size_t)n);
		got += (size_t)n;
	}
	close(sp[0]);
	if (waitpid(pid, &st, 0) < 0 || !WIFEXITED(st) || WEXITSTATUS(st) != 0 || !resp) {
		free(resp);
		return NULL;
	}
	resp[got] = 0;
	return resp;
}

static char *https_get(const char *host, const char *url)
{
	return https_get_ua(host, url, NULL);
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
	if (http_call(resp, &r3_tcp_driver, embed_host, embed_port, "POST", "/embedding",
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


static void seen_add(const char *id);

static int load_db(void)
{
	FILE *fp = fopen(db_path, "rb");
	char magic[4], model[64];
	uint32_t ver, d, c, i;

	if (!fp)
		return 0;
	if (fread(magic, 1, 4, fp) != 4 || memcmp(magic, "RAG1", 4) != 0 ||
	    fread(&ver, 4, 1, fp) != 1 || fread(&d, 4, 1, fp) != 1 ||
	    fread(&c, 4, 1, fp) != 1 || fread(model, 1, 64, fp) != 64 ||
	    ver != 1 || d != DIM) {
		fclose(fp);
		return 0;
	}
	for (i = 0; i < c; i++) {
		uint32_t lp, lt;
		char *path, *text;
		float *vec;
		int rc;

		if (fread(&lp, 4, 1, fp) != 1 || lp == 0 || lp > 4096)
			break;
		path = malloc(lp + 1);
		vec = malloc(DIM * sizeof(float));
		if (!path || !vec || fread(path, 1, lp, fp) != lp) {
			free(path);
			free(vec);
			fclose(fp);
			return -1;
		}
		path[lp] = 0;
		if (fread(&lt, 4, 1, fp) != 1 || lt > 200000) {
			free(path);
			free(vec);
			fclose(fp);
			return -1;
		}
		text = malloc(lt + 1);
		if (!text || fread(text, 1, lt, fp) != lt ||
		    fread(vec, sizeof(float), DIM, fp) != DIM) {
			free(path);
			free(text);
			free(vec);
			fclose(fp);
			return -1;
		}
		text[lt] = 0;
		rc = push_rec(path, text, vec);
		free(path);
		free(text);
		free(vec);
		if (rc != 0) {
			fclose(fp);
			return -1;
		}
	}
	fclose(fp);
	return 0;
}

static void mark_seen_from(int base)
{
	int i;

	for (i = base; i < nrec; i++)
		seen_add(recs[i].path);
}

int tmpfile_at(int dirfd);
int publish_at(int fd, int dirfd, const char *name);

static int put_all(FILE *fp, const void *p, size_t n)
{
	return fwrite(p, 1, n, fp) == n ? 0 : -1;
}

static int open_db(char *name, size_t nlen, int *dirfd, FILE **fp)
{
	const char *slash = strrchr(db_path, '/');
	const char *base = slash ? slash + 1 : db_path;
	size_t n = strlen(base);
	int fd;

	*fp = NULL;
	*dirfd = -1;
	if (!n || n + 1 > nlen)
		return -1;
	memcpy(name, base, n + 1);
	if (!slash)
		*dirfd = open(".", O_RDONLY | O_DIRECTORY);
	else {
		char dir[1100];
		size_t dlen = (size_t)(slash - db_path);

		if (dlen == 0 || dlen >= sizeof dir)
			return -1;
		memcpy(dir, db_path, dlen);
		dir[dlen] = 0;
		*dirfd = open(dir, O_RDONLY | O_DIRECTORY);
	}
	if (*dirfd < 0)
		return -1;
	fd = tmpfile_at(*dirfd);
	if (fd < 0) {
		close(*dirfd);
		*dirfd = -1;
		return -1;
	}
	*fp = fdopen(fd, "w+");
	if (!*fp) {
		close(fd);
		close(*dirfd);
		*dirfd = -1;
		return -1;
	}
	return 0;
}

static int write_db(void)
{
	char name[256];
	FILE *fp;
	uint32_t ver = 1, d = DIM, c = (uint32_t)nrec;
	char model[64];
	int i, dirfd, held, rc;

	if (open_db(name, sizeof name, &dirfd, &fp) != 0)
		return -1;
	memset(model, 0, sizeof model);
	snprintf(model, sizeof model, "%s", model_name);
	if (put_all(fp, "RAG1", 4) != 0 ||
	    put_all(fp, &ver, 4) != 0 ||
	    put_all(fp, &d, 4) != 0 ||
	    put_all(fp, &c, 4) != 0 ||
	    put_all(fp, model, 64) != 0) {
		fclose(fp);
		close(dirfd);
		return -1;
	}
	for (i = 0; i < nrec; i++) {
		uint32_t lp = (uint32_t)strlen(recs[i].path);
		uint32_t lt = (uint32_t)strlen(recs[i].text);

		if (put_all(fp, &lp, 4) != 0 ||
		    put_all(fp, recs[i].path, lp) != 0 ||
		    put_all(fp, &lt, 4) != 0 ||
		    put_all(fp, recs[i].text, lt) != 0 ||
		    put_all(fp, recs[i].v, sizeof(float) * DIM) != 0) {
			fclose(fp);
			close(dirfd);
			return -1;
		}
	}
	if (fflush(fp) != 0) {
		fclose(fp);
		close(dirfd);
		return -1;
	}
	held = dup(fileno(fp));
	fclose(fp);
	if (held < 0) {
		close(dirfd);
		return -1;
	}
	rc = publish_at(held, dirfd, name);
	close(dirfd);
	return rc;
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

static uint64_t id_hash(const char *s)
{
	uint64_t h = 14695981039346656037ull;
	while (*s) {
		h ^= (unsigned char)*s++;
		h *= 1099511628211ull;
	}
	return h;
}

static int seen_has(const char *id)
{
	FILE *fp = fopen(seen_path, "r");
	char line[80];
	char hex[32];

	if (!fp)
		return 0;
	snprintf(hex, sizeof hex, "%016llx", (unsigned long long)id_hash(id));
	while (fgets(line, sizeof line, fp)) {
		if (!strncmp(line, hex, 16)) {
			fclose(fp);
			return 1;
		}
	}
	fclose(fp);
	return 0;
}

static void seen_add(const char *id)
{
	FILE *fp = fopen(seen_path, "a");

	if (!fp)
		return;
	fprintf(fp, "%016llx\n", (unsigned long long)id_hash(id));
	fclose(fp);
}

static int word_ok(const unsigned char *s, int nbyte)
{
	int letters = 0, i = 0;

	while (i < nbyte) {
		uint32_t c;
		int len = 1;

		c = s[i];
		if (c >= 0xC0 && i + 1 < nbyte) {
			c = ((s[i] & 0x1F) << 6) | (s[i + 1] & 0x3F);
			len = 2;
		}
		if (c < 128) {
			int al = (c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z');
			if (!al)
				return 0;
		} else if (c < 0x0400 || c > 0x04FF)
			return 0;
		letters++;
		i += len;
	}
	return letters >= 3 && letters <= 32;
}

static void filter_words(char *s)
{
	char *r = s, *w = s;

	while (*r) {
		unsigned char *a = (unsigned char *)r;
		int n = 0;

		while (a[n]) {
			uint32_t c = a[n];
			int len = 1;
			int ok;

			if (c >= 0xC0 && a[n + 1]) {
				c = ((a[n] & 0x1F) << 6) | (a[n + 1] & 0x3F);
				len = 2;
			}
			if (c < 128)
				ok = (c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z');
			else
				ok = c >= 0x0400 && c <= 0x04FF;
			if (!ok)
				break;
			n += len;
		}
		if (n && word_ok(a, n)) {
			if (w != s && w[-1] != ' ')
				*w++ = ' ';
			memmove(w, a, (size_t)n);
			w += n;
		}
		r += n ? n : 1;
	}
	*w = 0;
}

static void url_encode(const char *s, char *d, size_t cap)
{
	static const char *hex = "0123456789ABCDEF";
	size_t j = 0;

	for (; *s && j + 4 < cap; s++) {
		unsigned char c = (unsigned char)*s;

		if ((c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z')
		    || c == '-' || c == '_' || c == '.' || c == '~')
			d[j++] = (char)c;
		else {
			d[j++] = '%';
			d[j++] = hex[c >> 4];
			d[j++] = hex[c & 15];
		}
	}
	d[j] = 0;
}


#ifdef EPRINT
static void strip_cdata(char *s)
{
	char *p = strstr(s, "<![CDATA[");

	if (p)
		memmove(s, p + 9, strlen(p + 9) + 1);
	p = strstr(s, "]]>");
	if (p)
		*p = 0;
}

static int fold_has(const char *hay, const char *needle)
{
	size_t n = strlen(needle), i;

	if (!n)
		return 1;
	for (; *hay; hay++) {
		for (i = 0; i < n; i++) {
			unsigned char a = (unsigned char)hay[i];
			unsigned char b = (unsigned char)needle[i];

			if (!a)
				return 0;
			if (a >= 'A' && a <= 'Z')
				a = (unsigned char)(a - 'A' + 'a');
			if (b >= 'A' && b <= 'Z')
				b = (unsigned char)(b - 'A' + 'a');
			if (a != b)
				break;
		}
		if (i == n)
			return 1;
	}
	return 0;
}

static int query_hit(const char *title, const char *summary)
{
	char buf[512];
	char *tok, *save;

	if (!query || !query[0])
		return 1;
	snprintf(buf, sizeof buf, "%s", query);
	for (tok = strtok_r(buf, " \t", &save); tok; tok = strtok_r(NULL, " \t", &save)) {
		if (!fold_has(title, tok) && !fold_has(summary, tok))
			return 0;
	}
	return 1;
}

static int one_page(int start, int max_results)
{
	char *resp, *p;
	int got = 0;

	(void)start;
	(void)max_results;
	fprintf(stderr, "eprint: /rss/rss.xml\n");
	fflush(stderr);
	resp = https_get(crawl_host, "/rss/rss.xml");
	if (!resp) {
		fprintf(stderr, "eprint: нет ответа\n");
		return -1;
	}
	nrec = 0;
	dim_db = DIM;
	if (load_db() != 0) {
		free(resp);
		return -1;
	}
	int base = nrec;
	p = resp;
	while ((p = strstr(p, "<item>"))) {
		char *end = strstr(p, "</item>");
		char id[256], title[512], summary[4096], text[4700];
		float v[DIM];

		if (!end)
			break;
		*end = 0;
		if (tag_text(p, "link", id, sizeof id) == 0 &&
		    tag_text(p, "title", title, sizeof title) == 0 &&
		    tag_text(p, "description", summary, sizeof summary) == 0) {
			strip_cdata(title);
			strip_cdata(summary);
			if (!query_hit(title, summary) || seen_has(id)) {
				*end = '<';
				p = end + 7;
				continue;
			}
			filter_words(title);
			filter_words(summary);
			snprintf(text, sizeof text, "%s\n%s", title, summary);
			if (embed(text, v) == 0 && push_rec(id, text, v) == 0) {
				fprintf(stderr, "%s\n", title);
				got++;
				if (got >= max_results)
					break;
			} else
				fprintf(stderr, "embed fail %s\n", id);
		}
		*end = '<';
		p = end + 7;
	}
	free(resp);
	if (got == 0) {
		fprintf(stderr, "записей 0\n");
		return 0;
	}
	if (write_db() != 0) {
		fprintf(stderr, "eprint: база не записана\n");
		return -1;
	}
	fprintf(stderr, "записей %d\n", nrec);
	if (rebuild_store() != 0) {
		fprintf(stderr, "eprint: плита не собрана\n");
		return -1;
	}
	fprintf(stderr, "плита %s\n", store_path);
	mark_seen_from(base);
	return got;
}
#else
/* p стоит на открывающей кавычке строки JSON. */
static const char *json_str(const char *p, char *dst, size_t cap)
{
	size_t j = 0;

	if (*p != '"')
		return NULL;
	p++;
	while (*p && *p != '"') {
		unsigned char c = (unsigned char)*p++;

		if (c == '\\') {
			unsigned v = 0;
			int k;

			if (!*p)
				break;
			if (*p == 'u') {
				for (k = 1; k <= 4 && p[k]; k++) {
					char h = p[k];

					v <<= 4;
					if (h >= '0' && h <= '9')
						v += (unsigned)(h - '0');
					else if (h >= 'a' && h <= 'f')
						v += (unsigned)(h - 'a' + 10);
					else if (h >= 'A' && h <= 'F')
						v += (unsigned)(h - 'A' + 10);
				}
				p += 5;
				if (v < 0x80) {
					if (j + 1 < cap)
						dst[j++] = (char)v;
				} else if (v < 0x800) {
					if (j + 2 < cap) {
						dst[j++] = (char)(0xC0 | (v >> 6));
						dst[j++] = (char)(0x80 | (v & 0x3F));
					}
				} else if (j + 3 < cap) {
					dst[j++] = (char)(0xE0 | (v >> 12));
					dst[j++] = (char)(0x80 | ((v >> 6) & 0x3F));
					dst[j++] = (char)(0x80 | (v & 0x3F));
				}
				continue;
			}
			if (*p == 'n')
				c = '\n';
			else if (*p == 't')
				c = ' ';
			else
				c = (unsigned char)*p;
			p++;
		}
		if (j + 1 < cap)
			dst[j++] = (char)c;
	}
	dst[j] = 0;
	if (*p == '"')
		p++;
	return p;
}

/* brace стоит на '{'. Слова расставляются по позициям и склеиваются пробелом. */
static void inv_join(const char *brace, char *dst, size_t cap)
{
	const char *p = brace + 1;
	char slot[512][40];
	int used[512];
	int i, npos;

	memset(used, 0, sizeof used);
	while (*p && *p != '}') {
		char word[40];
		const char *q;

		while (*p && *p != '"' && *p != '}')
			p++;
		if (*p != '"')
			break;
		q = json_str(p, word, sizeof word);
		if (!q)
			break;
		p = q;
		while (*p && *p != '[')
			p++;
		if (*p != '[')
			break;
		p++;
		while (*p && *p != ']') {
			char *end = NULL;
			long pos = strtol(p, &end, 10);

			if (end == p) {
				p++;
				continue;
			}
			if (pos >= 0 && pos < 512 && word[0]) {
				snprintf(slot[pos], sizeof slot[pos], "%s", word);
				used[pos] = 1;
			}
			p = end;
		}
		if (*p == ']')
			p++;
	}
	npos = 0;
	for (i = 511; i >= 0; i--) {
		if (used[i]) {
			npos = i + 1;
			break;
		}
	}
	dst[0] = 0;
	for (i = 0; i < npos; i++) {
		size_t have = strlen(dst);
		size_t add;

		if (!used[i])
			continue;
		add = strlen(slot[i]);
		if (have && have + 1 < cap)
			dst[have++] = ' ';
		if (have + add + 1 > cap)
			break;
		memcpy(dst + have, slot[i], add + 1);
	}
}

static int rec_has(const char *id)
{
	int i;

	for (i = 0; i < nrec; i++) {
		if (recs[i].path && !strcmp(recs[i].path, id))
			return 1;
	}
	return 0;
}

static int one_page(int start, int max_results)
{
	char url[1400];
	char enc[768];
	char *resp, *p;
	int got = 0, on_page = 0;
	int page_no = max_results > 0 ? start / max_results + 1 : 1;

	url_encode(query, enc, sizeof enc);
	snprintf(url, sizeof url,
		 "/works?search=%s&filter=has_abstract:true,primary_location.source.id:S4306400194&per-page=%d&page=%d&select=display_name,ids,abstract_inverted_index",
		 enc, max_results, page_no);
	fprintf(stderr, "openalex: %s\n", url);
	fflush(stderr);
	resp = https_get_ua(crawl_host, url, "rag-arxiv/1.0");
	if (!resp) {
		fprintf(stderr, "openalex: нет ответа\n");
		return -1;
	}
	nrec = 0;
	dim_db = DIM;
	if (load_db() != 0) {
		free(resp);
		return -1;
	}
	int base = nrec;
	p = resp;
	while ((p = strstr(p, "\"arxiv\""))) {
		char id[256], title[512], summary[4096], text[4700];
		float v[DIM];
		const char *id_end, *val, *name = NULL, *s, *abs;
		char *bound;

		val = p + 7;
		while (*val == ' ' || *val == '\t' || *val == '\n' || *val == '\r')
			val++;
		if (*val != ':') {
			p += 7;
			continue;
		}
		val++;
		while (*val == ' ' || *val == '\t' || *val == '\n' || *val == '\r')
			val++;
		if (*val != '"') {
			p += 7;
			continue;
		}
		on_page++;
		id_end = json_str(val, id, sizeof id);
		if (!id_end || !id[0]) {
			p += 7;
			continue;
		}
		bound = p - 4000;
		if (bound < resp)
			bound = resp;
		for (s = p; s > (const char *)bound; s--) {
			if (*s == '"' && !strncmp(s, "\"display_name\"", 14)) {
				name = s + 14;
				while (*name == ' ' || *name == '\t' || *name == '\n')
					name++;
				if (*name == ':')
					name++;
				while (*name == ' ' || *name == '\t' || *name == '\n')
					name++;
				break;
			}
		}
		if (!name || *name != '"' || !json_str(name, title, sizeof title) || !title[0]) {
			p = (char *)id_end;
			continue;
		}
		abs = strstr(id_end, "\"abstract_inverted_index\"");
		if (!abs) {
			p = (char *)id_end;
			continue;
		}
		abs += 25;
		while (*abs == ' ' || *abs == '\t' || *abs == '\n')
			abs++;
		if (*abs == ':')
			abs++;
		while (*abs == ' ' || *abs == '\t' || *abs == '\n')
			abs++;
		if (*abs != '{') {
			p = (char *)id_end;
			continue;
		}
		if (seen_has(id) || rec_has(id)) {
			p = (char *)id_end;
			continue;
		}
		inv_join(abs, summary, sizeof summary);
		filter_words(title);
		filter_words(summary);
		snprintf(text, sizeof text, "%s\n%s", title, summary);
		if (embed(text, v) == 0 && push_rec(id, text, v) == 0) {
			fprintf(stderr, "%s\n", title);
			got++;
		} else
			fprintf(stderr, "embed fail %s\n", id);
		p = (char *)id_end;
	}
	free(resp);
	if (got == 0) {
		fprintf(stderr, "записей 0, на странице %d\n", on_page);
		return on_page > 0 ? max_results : 0;
	}
	if (write_db() != 0) {
		fprintf(stderr, "arxiv: база не записана\n");
		return -1;
	}
	fprintf(stderr, "записей %d\n", nrec);
	if (rebuild_store() != 0) {
		fprintf(stderr, "arxiv: плита не собрана\n");
		return -1;
	}
	fprintf(stderr, "плита %s\n", store_path);
	mark_seen_from(base);
	return max_results;
}

#endif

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

static const char *crawl_host_of(GSList *crawl, const char *name)
{
	for (; crawl; crawl = crawl->next) {
		JsonNode *node = crawl->data;
		const char *nm;

		if (!node || node->type != JSON_OBJECT)
			continue;
		nm = json_get_string(node->value.list, TAG(name), NULL);
		if (nm && !strcmp(nm, name))
			return json_get_string(node->value.list, TAG(host), NULL);
	}
	return NULL;
}

static int load_config(const char *path)
{
	char found[512];
	char *content = NULL;
	size_t length = 0;
	JsonNode *root;
	GSList *cfg, *embed, *lucien, *crawl;
	const char *var;
	int dim;

	path = project_config_file(found, sizeof found, path);
	if (!path || !g_file_get_contents(path, &content, &length, NULL)) {
		fprintf(stderr, "нет config.json\n");
		return -1;
	}
	root = json_value_end(content, content + length, NULL, NULL);
	g_free(content);
	if (!root || (root->type != JSON_OBJECT && root->type != JSON_ARRAY)) {
		fprintf(stderr, "config.json не разобран\n");
		return -1;
	}
	cfg = root->value.list;
	embed  = json_get_array(cfg, TAG(embedder));
	lucien = json_get_array(cfg, TAG(lucien));
	crawl  = json_get_array(lucien, TAG(crawl));
	embed_host = json_get_string(embed, TAG(host), NULL);
	embed_port = json_get_uint(embed, TAG(port), 0);
	model_name = json_get_string(embed, TAG(model), NULL);
	dim = (int)json_get_uint(embed, TAG(dim), 0);
	var = json_get_string(lucien, TAG(var), NULL);
	store_bin = json_get_string(lucien, TAG(store), NULL);
	crawl_host = crawl_host_of(crawl, crawl_name);
	if (!embed_host || embed_port < 1 || !model_name || dim != DIM ||
	    !var || !store_bin || !crawl_host) {
		fprintf(stderr, "в config.json нет embedder, lucien или crawl %s\n", crawl_name);
		return -1;
	}
	snprintf(var_dir, sizeof var_dir, "%s", var);
	snprintf(db_path, sizeof db_path, "%s/%s.db", var, crawl_name);
	snprintf(store_path, sizeof store_path, "%s/%s.store", var, crawl_name);
	snprintf(seen_path, sizeof seen_path, "%s/%s.seen", var, crawl_name);
	snprintf(state_path, sizeof state_path, "%s/%s.start", var, crawl_name);
	if (mkdir(var_dir, 0755) != 0 && errno != EEXIST)
		return -1;
	return 0;
}

int main(int argc, char **argv)
{
	char *config_file = NULL;
	char *embed_cli = NULL;
	int port_cli = 0;
	int once = 0;
	int pause = 3600;
	int page = 8;
	int start, got;
	GOptionEntry entries[] = {
		{ "config", 'c', 0, G_OPTION_ARG_FILENAME, &config_file, "config.json", "FILE" },
		{ "query",  'q', 0, G_OPTION_ARG_STRING, &query, "query string", "TEXT" },
		{ "once",   'o', 0, G_OPTION_ARG_NONE, &once, "one pass", NULL },
		{ "sleep",  't', 0, G_OPTION_ARG_INT, &pause, "pause seconds", "SEC" },
		{ "max",    'm', 0, G_OPTION_ARG_INT, &page, "page size", "N" },
		{ "embed",  'e', 0, G_OPTION_ARG_STRING, &embed_cli, "embed host", "HOST" },
		{ "port",   'p', 0, G_OPTION_ARG_INT, &port_cli, "embed port", "PORT" },
		{ NULL }
	};
	GOptionContext *opt = g_option_context_new("- crawl abstracts into a RAG1 db");

	g_option_context_add_main_entries(opt, entries, NULL);
	if (!g_option_context_parse(opt, &argc, &argv, NULL)) {
		g_option_context_free(opt);
		return 2;
	}
	g_option_context_free(opt);
	if (load_config(config_file) != 0)
		return 1;
	if (embed_cli && embed_cli[0])
		embed_host = embed_cli;
	if (port_cli)
		embed_port = port_cli;
#ifndef EPRINT
	if (!query || !query[0]) {
		fprintf(stderr, "rag-arxiv --query СТРОКА [-c config.json] [--once] [--sleep СЕКУНДЫ] [--max N] [-e HOST] [-p PORT]\n");
		return 2;
	}
#endif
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
