#include "rag_work.h"
#include "rag_store.h"
#include "rag_mwc.h"
#include "rag_slab.h"
#include "http_app.h"
#include "json.h"
#include "project_config.h"

#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

#define RAG_TOP 8
#define RAG_POOL 32

int tmpfile_at(int dirfd);
int publish_at(int fd, int dirfd, const char *name);

struct ragb_hdr {
	char magic[4];
	uint32_t ver;
	uint32_t dim;
	uint32_t count;
	uint32_t names_off;
	uint8_t pad[44];
};

#define RAG_TEXT 1500
#define TAG(x) g_quark_from_string(#x)

static const char *embed_host = NULL;
static int embed_port = 0;
static const char *rerank_host = NULL;
static int rerank_port = 0;
static const char *instruct = NULL;
static JsonNode *cfg_root = NULL;

static int models_ready(void)
{
	char found[512];
	char *content = NULL;
	size_t length = 0;
	const char *path;
	GSList *cfg, *embed, *rerank;

	if (embed_host)
		return 0;
	path = project_config_file(found, sizeof found, NULL);
	if (!path || !g_file_get_contents(path, &content, &length, NULL)) {
		fprintf(stderr, "нет config.json\n");
		return -1;
	}
	cfg_root = json_value_end(content, content + length, NULL, NULL);
	g_free(content);
	if (!cfg_root || (cfg_root->type != JSON_OBJECT && cfg_root->type != JSON_ARRAY))
		return -1;
	cfg = cfg_root->value.list;
	embed = json_get_array(cfg, TAG(embedder));
	rerank = json_get_array(cfg, TAG(reranker));
	embed_host = json_get_string(embed, TAG(host), NULL);
	embed_port = (int)json_get_uint(embed, TAG(port), 0);
	instruct = json_get_string(embed, TAG(instruct), NULL);
	rerank_host = json_get_string(rerank, TAG(host), NULL);
	rerank_port = (int)json_get_uint(rerank, TAG(port), 0);
	if (!embed_host || embed_port < 1 || !instruct || !rerank_host || rerank_port < 1) {
		fprintf(stderr, "в config.json нет embedder или reranker\n");
		embed_host = NULL;
		return -1;
	}
	return 0;
}

/* Реранкер восьми кусков занял около 7 с. Общий приём шины — 3 с, на этом сокете 30. */
static int model_post(GString *resp, const char *host, int port, const char *uri, const char *body, size_t len)
{
	struct http_conn c;
	char pbuf[16];
	int sec = 30;
	int rc;

	if (models_ready() != 0)
		return -1;
	snprintf(pbuf, sizeof pbuf, "%d", port);
	if (http_init(&c, &r3_tcp_driver, host, pbuf) != 0)
		return -1;
	if (c.drv->ioctl)
		c.drv->ioctl(c.hdl, 0, &sec);
	c.keepalive = 0;
	rc = http_post(&c, uri, "application/json", body, len);
	if (rc == 0 && resp) {
		g_string_truncate(resp, 0);
		g_string_append_len(resp, c.resp->str, c.resp->len);
	}
	http_close(&c);
	return rc;
}

static uint16_t f32_to_bf16(float x)
{
	uint32_t u, lsb, round;

	__builtin_memcpy(&u, &x, 4);
	lsb = (u >> 16) & 1u;
	round = 0x7fffu + lsb;
	return (uint16_t)((u + round) >> 16);
}

void rag_build_begin(struct rag_build *b, uint32_t dim)
{
	b->vecs = g_string_sized_new(4096);
	b->names = g_string_sized_new(4096);
	b->offs = g_string_sized_new(256);
	b->count = 0;
	b->dim = dim;
}

void rag_build_add(struct rag_build *b, const char *name, const char *text, const float *v)
{
	uint16_t bf[RAG_SIM_DIM];
	uint32_t at, i, nlen, tlen;

	for (i = 0; i < RAG_SIM_DIM; i++)
		bf[i] = f32_to_bf16(v[i]);
	g_string_overwrite_len(b->vecs, b->vecs->len, (const char *)bf, sizeof bf);
	at = (uint32_t)b->names->len;
	g_string_overwrite_len(b->offs, b->offs->len, (const char *)&at, 4);
	nlen = (uint32_t)strlen(name);
	g_string_overwrite_len(b->names, b->names->len, name, (ssize_t)nlen);
	g_string_overwrite_len(b->names, b->names->len, "\n", 1);
	tlen = (uint32_t)strlen(text);
	if (tlen > RAG_TEXT)
		tlen = RAG_TEXT;
	g_string_overwrite_len(b->names, b->names->len, text, (ssize_t)tlen);
	b->count++;
}

int rag_build_load(struct rag_build *b, const char *path)
{
	FILE *fp;
	struct ragb_hdr hdr;
	uint32_t sentinel, i;
	size_t vec_bytes, left;
	char tmp[65536];

	fp = fopen(path, "rb");
	if (!fp)
		return -1;
	if (fread(&hdr, sizeof hdr, 1, fp) != 1 || memcmp(hdr.magic, "RAGB", 4) != 0
	    || hdr.dim != RAG_SIM_DIM) {
		fclose(fp);
		return -1;
	}
	rag_build_begin(b, hdr.dim);
	vec_bytes = (size_t)hdr.count * RAG_SIM_DIM * sizeof(uint16_t);
	left = vec_bytes;
	while (left) {
		size_t n = left > sizeof tmp ? sizeof tmp : left;

		if (fread(tmp, 1, n, fp) != n)
			goto bad;
		g_string_overwrite_len(b->vecs, b->vecs->len, tmp, (ssize_t)n);
		left -= n;
	}
	for (i = 0; i < hdr.count; i++) {
		uint32_t at;

		if (fread(&at, 4, 1, fp) != 1)
			goto bad;
		g_string_overwrite_len(b->offs, b->offs->len, (const char *)&at, 4);
	}
	if (fread(&sentinel, 4, 1, fp) != 1)
		goto bad;
	left = sentinel;
	while (left) {
		size_t n = left > sizeof tmp ? sizeof tmp : left;

		if (fread(tmp, 1, n, fp) != n)
			goto bad;
		g_string_overwrite_len(b->names, b->names->len, tmp, (ssize_t)n);
		left -= n;
	}
	fclose(fp);
	b->count = hdr.count;
	return 0;
bad:
	fclose(fp);
	rag_build_end(b);
	return -1;
}

static void omit_if(struct rag_build *b, const char *key, int dir)
{
	GString *vecs, *names, *offs;
	const uint32_t *old;
	uint32_t i, n, klen;

	if (!b->count)
		return;
	klen = (uint32_t)strlen(key);
	old = (const uint32_t *)b->offs->str;
	vecs = g_string_sized_new(b->vecs->len ? b->vecs->len : 64);
	names = g_string_sized_new(b->names->len ? b->names->len : 64);
	offs = g_string_sized_new(b->offs->len ? b->offs->len : 64);
	n = 0;
	for (i = 0; i < b->count; i++) {
		uint32_t a = old[i];
		uint32_t z = (i + 1 < b->count) ? old[i + 1] : (uint32_t)b->names->len;
		const char *rec = b->names->str + a;
		uint32_t at;
		int drop;

		if (dir)
			drop = z > a + klen && memcmp(rec, key, klen) == 0 && rec[klen] == '/';
		else
			drop = z >= a + klen && memcmp(rec, key, klen) == 0
				&& (z == a + klen || rec[klen] == '\n');
		if (drop)
			continue;
		at = (uint32_t)names->len;
		g_string_overwrite_len(offs, offs->len, (const char *)&at, 4);
		g_string_overwrite_len(names, names->len, rec, (ssize_t)(z - a));
		g_string_overwrite_len(vecs, vecs->len,
			b->vecs->str + (size_t)i * RAG_SIM_DIM * sizeof(uint16_t),
			(ssize_t)(RAG_SIM_DIM * sizeof(uint16_t)));
		n++;
	}
	g_string_free(b->vecs, TRUE);
	g_string_free(b->names, TRUE);
	g_string_free(b->offs, TRUE);
	b->vecs = vecs;
	b->names = names;
	b->offs = offs;
	b->count = n;
}

void rag_build_omit_path(struct rag_build *b, const char *path)
{
	omit_if(b, path, 0);
}

void rag_build_omit_dir(struct rag_build *b, const char *dir)
{
	omit_if(b, dir, 1);
}

void rag_build_keep_dir(struct rag_build *b, const char *dir)
{
	GString *vecs, *names, *offs;
	const uint32_t *old;
	uint32_t i, n, klen;

	if (!b->count || !dir || !dir[0])
		return;
	klen = (uint32_t)strlen(dir);
	old = (const uint32_t *)b->offs->str;
	vecs = g_string_sized_new(b->vecs->len ? b->vecs->len : 64);
	names = g_string_sized_new(b->names->len ? b->names->len : 64);
	offs = g_string_sized_new(b->offs->len ? b->offs->len : 64);
	n = 0;
	for (i = 0; i < b->count; i++) {
		uint32_t a = old[i];
		uint32_t z = (i + 1 < b->count) ? old[i + 1] : (uint32_t)b->names->len;
		const char *rec = b->names->str + a;
		int keep = z > a + klen && memcmp(rec, dir, klen) == 0
			&& (rec[klen] == '/' || rec[klen] == '\n');
		uint32_t at;

		if (!keep)
			continue;
		at = (uint32_t)names->len;
		g_string_overwrite_len(offs, offs->len, (const char *)&at, 4);
		g_string_overwrite_len(names, names->len, rec, (ssize_t)(z - a));
		g_string_overwrite_len(vecs, vecs->len,
			b->vecs->str + (size_t)i * RAG_SIM_DIM * sizeof(uint16_t),
			(ssize_t)(RAG_SIM_DIM * sizeof(uint16_t)));
		n++;
	}
	g_string_free(b->vecs, TRUE);
	g_string_free(b->names, TRUE);
	g_string_free(b->offs, TRUE);
	b->vecs = vecs;
	b->names = names;
	b->offs = offs;
	b->count = n;
}

void rag_build_end(struct rag_build *b)
{
	g_string_free(b->vecs, TRUE);
	g_string_free(b->names, TRUE);
	g_string_free(b->offs, TRUE);
	b->vecs = NULL;
	b->names = NULL;
	b->offs = NULL;
}

static int write_all(int fd, const void *buf, size_t len)
{
	const char *p = buf;

	while (len) {
		ssize_t n = write(fd, p, len);

		if (n <= 0)
			return -1;
		p += n;
		len -= (size_t)n;
	}
	return 0;
}

static int open_parent_at(const char *path, char *name, size_t nlen, int *dirfd)
{
	const char *slash = strrchr(path, '/');
	const char *base = slash ? slash + 1 : path;
	size_t n = strlen(base);

	if (!n || n + 1 > nlen)
		return -1;
	memcpy(name, base, n + 1);
	if (!slash)
		*dirfd = open(".", O_RDONLY | O_DIRECTORY);
	else if (slash == path)
		*dirfd = open("/", O_RDONLY | O_DIRECTORY);
	else {
		char dir[1100];
		size_t dlen = (size_t)(slash - path);

		if (dlen >= sizeof dir)
			return -1;
		memcpy(dir, path, dlen);
		dir[dlen] = 0;
		*dirfd = open(dir, O_RDONLY | O_DIRECTORY);
	}
	return *dirfd < 0 ? -1 : 0;
}

int rag_build_write(struct rag_build *b, const char *path)
{
	struct ragb_hdr hdr;
	uint32_t end;
	char name[256];
	int dirfd, fd, rc;

	end = (uint32_t)b->names->len;
	g_string_overwrite_len(b->offs, b->offs->len, (const char *)&end, 4);
	memset(&hdr, 0, sizeof hdr);
	__builtin_memcpy(hdr.magic, "RAGB", 4);
	hdr.ver = 1;
	hdr.dim = b->dim;
	hdr.count = b->count;
	hdr.names_off = (uint32_t)(sizeof hdr + b->vecs->len);
	if (open_parent_at(path, name, sizeof name, &dirfd) != 0)
		return -1;
	fd = tmpfile_at(dirfd);
	if (fd < 0) {
		close(dirfd);
		return -1;
	}
	if (write_all(fd, &hdr, sizeof hdr) != 0
	    || write_all(fd, b->vecs->str, b->vecs->len) != 0
	    || write_all(fd, b->offs->str, b->offs->len) != 0
	    || write_all(fd, b->names->str, b->names->len) != 0) {
		close(fd);
		close(dirfd);
		return -1;
	}
	rc = publish_at(fd, dirfd, name);
	close(dirfd);
	return rc;
}

struct rag_open {
	void *map;
	size_t size;
	const struct ragb_hdr *hdr;
	const uint16_t *vecs;
	const uint32_t *offs;
	const char *names;
};

static int rag_open(const char *path, struct rag_open *o)
{
	int fd;
	off_t sz;

	fd = open(path, O_RDONLY);
	if (fd < 0)
		return -1;
	sz = lseek(fd, 0, SEEK_END);
	if (sz < (off_t)sizeof(struct ragb_hdr)) {
		close(fd);
		return -1;
	}
	o->map = mmap(NULL, (size_t)sz, PROT_READ, MAP_PRIVATE, fd, 0);
	close(fd);
	if (o->map == MAP_FAILED)
		return -1;
	o->size = (size_t)sz;
	o->hdr = o->map;
	if (memcmp(o->hdr->magic, "RAGB", 4) != 0 || o->hdr->dim != RAG_SIM_DIM) {
		munmap(o->map, o->size);
		return -1;
	}
	o->vecs = (const uint16_t *)((char *)o->map + sizeof(struct ragb_hdr));
	o->offs = (const uint32_t *)((char *)o->map + o->hdr->names_off);
	o->names = (const char *)(o->offs + o->hdr->count + 1);
	return 0;
}

static int parse_vec(const char *json, float *v)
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
	while (*b && *b != ']' && n < RAG_SIM_DIM) {
		char *end = NULL;

		while (*b == ',' || *b == ' ' || *b == '\n' || *b == '\r' || *b == '\t')
			b++;
		if (*b == ']')
			break;
		v[n++] = strtof(b, &end);
		if (end == b)
			return -1;
		b = end;
	}
	return n == RAG_SIM_DIM ? 0 : -1;
}

static int embed_query(const char *q, uint16_t *bf, float *qn)
{
	GString *body = http_session_body();
	GString *resp = http_session_resp();
	const char *payload;
	float v[RAG_SIM_DIM];
	int i;

	if (models_ready() != 0)
		return -1;
	g_string_append(body, "{\"content\": \"");
	json_escape_append(body, instruct, strlen(instruct));
	json_escape_append(body, q, strlen(q));
	g_string_append(body, "\"}");
	if (model_post(resp, embed_host, embed_port, "/embedding", body->str, body->len) != 0)
		return -1;
	payload = http_body(resp);
	if (!payload || parse_vec(payload, v) != 0)
		return -1;
	*qn = 0.f;
	for (i = 0; i < RAG_SIM_DIM; i++) {
		float f = v[i];
		bf[i] = f32_to_bf16(f);
		*qn += f * f;
	}
	return 0;
}

static void keep(int *id, float *sc, int cap, int slot, float s)
{
	int j;

	if (s <= sc[cap - 1])
		return;
	id[cap - 1] = slot;
	sc[cap - 1] = s;
	for (j = cap - 1; j > 0 && sc[j] > sc[j - 1]; j--) {
		int ti = id[j];
		float ts = sc[j];
		id[j] = id[j - 1];
		sc[j] = sc[j - 1];
		id[j - 1] = ti;
		sc[j - 1] = ts;
	}
}

static int rerank(const char *q, const char **doc, int n, float *score)
{
	GString *body = http_session_body();
	GString *resp;
	const char *p;
	int i;

	g_string_append(body, "{\"query\":\"");
	json_escape_append(body, q, strlen(q));
	g_string_append(body, "\",\"documents\":[");
	for (i = 0; i < n; i++) {
		size_t m = strlen(doc[i]);

		if (m > RAG_TEXT)
			m = RAG_TEXT;
		if (i)
			g_string_append_c(body, ',');
		g_string_append_c(body, '"');
		json_escape_append(body, doc[i], m);
		g_string_append_c(body, '"');
	}
	g_string_append(body, "]}");
	resp = http_session_resp();
	if (models_ready() != 0)
		return -1;
	if (model_post(resp, rerank_host, rerank_port, "/v1/rerank", body->str, body->len) != 0)
		return -1;
	p = http_body(resp);
	if (!p)
		return -1;
	for (i = 0; i < n; i++)
		score[i] = -1.f;
	p = strchr(p, '[');
	while (p && (p = strstr(p, "\"index\""))) {
		int idx;
		float sc = 0.f;
		const char *ip = strchr(p, ':');
		const char *sp;

		if (!ip)
			break;
		idx = atoi(ip + 1);
		sp = strstr(p, "\"relevance_score\"");
		if (sp) {
			const char *c = strchr(sp, ':');

			if (c)
				sc = strtof(c + 1, NULL);
		}
		if (idx >= 0 && idx < n)
			score[idx] = sc;
		p = ip + 1;
	}
	return 0;
}


int rag_path_in_dir(const char *path, size_t n, const char *dir)
{
	size_t k, i;

	if (!dir || !dir[0])
		return 1;
	k = strlen(dir);
	if (n >= k && memcmp(path, dir, k) == 0
	    && (n == k || path[k] == '/' || path[k] == '\n'))
		return 1;
	for (i = 0; i + 1 + k <= n; i++) {
		if (path[i] != '/')
			continue;
		if (memcmp(path + i + 1, dir, k) != 0)
			continue;
		if (i + 1 + k == n || path[i + 1 + k] == '/' || path[i + 1 + k] == '\n')
			return 1;
	}
	return 0;
}

int rag_work_query(const char *file, const char *q)
{
	return rag_work_query_dir(file, q, NULL);
}

static int path_has(const char *path, size_t n, const char *s)
{
	size_t k;

	if (!s || !s[0])
		return 1;
	k = strlen(s);
	return k <= n && memmem(path, n, s, k) != NULL;
}

static int rec_ok(const char *rec, size_t plen, const char *dir, const char *when)
{
	if (dir && dir[0] && !rag_path_in_dir(rec, plen, dir))
		return 0;
	if (when && when[0] && !path_has(rec, plen, when))
		return 0;
	return 1;
}

static int utf8_fit(const char *s, int n, int max);

/* Первая строка заголовка markdown. 0 — заголовка нет. */
static int file_title(const char *path, int plen, char *out, int outn)
{
	char name[1024];
	FILE *fp;
	char line[512];

	if (plen <= 0 || plen >= (int)sizeof name || outn < 8)
		return 0;
	memcpy(name, path, (size_t)plen);
	name[plen] = 0;
	fp = fopen(name, "r");
	if (!fp)
		return 0;
	while (fgets(line, sizeof line, fp)) {
		char *s = line;
		int n, i;

		while (*s == ' ' || *s == '\t')
			s++;
		if (*s != '#')
			continue;
		while (*s == '#')
			s++;
		while (*s == ' ' || *s == '\t')
			s++;
		n = (int)strlen(s);
		while (n > 0 && (s[n - 1] == '\n' || s[n - 1] == '\r'))
			n--;
		if (n <= 0)
			continue;
		if (n >= outn)
			n = outn - 1;
		n = utf8_fit(s, n, n >= outn ? outn - 1 : n);
		for (i = 0; i < n; i++)
			out[i] = s[i];
		out[n] = 0;
		fclose(fp);
		return n;
	}
	fclose(fp);
	return 0;
}

/* Срез на границе символа UTF-8, не внутри него. */
static int utf8_fit(const char *s, int n, int max)
{
	int i;
	unsigned char c;
	int need;

	if (n > max)
		n = max;
	if (n <= 0)
		return 0;
	i = n;
	while (i > 0 && ((unsigned char)s[i] & 0xc0) == 0x80)
		i--;
	if (i >= n)
		return n;
	c = (unsigned char)s[i];
	if ((c & 0xe0) == 0xc0)
		need = 2;
	else if ((c & 0xf0) == 0xe0)
		need = 3;
	else if ((c & 0xf8) == 0xf0)
		need = 4;
	else
		return i;
	if (i + need > n)
		return i;
	return n;
}

static float rag_plane[RAG_NPLANE][RAG_SIM_DIM] = {{0}};
static int rag_plane_ready = 0;

static void rag_make_planes(void)
{
	struct rag_mwc st;
	int i, j;
	if (rag_plane_ready)
		return;
	rag_mwc_seed(&st, 0xA5A5u);
	for (i = 0; i < RAG_NPLANE; i++) {
		double n2 = 0;
		for (j = 0; j < RAG_SIM_DIM; j++) {
			float g = ((int16_t)rag_mwc_next(&st)) * 0x1.0p-15f;
			rag_plane[i][j] = g;
			n2 += (double)g * g;
		}
		float inv_n2 = (n2 > 0.0f) ? (1.0f / sqrtf((float)n2)) : 0.0f;
		for (j = 0; j < RAG_SIM_DIM; j++)
			rag_plane[i][j] *= inv_n2;
	}
	rag_plane_ready = 1;
}

static uint64_t rag_sig_bf(const uint16_t *v, float *absb, int bbits)
{
	uint64_t sig = 0;
	int i;

	for (i = 0; i < RAG_NPLANE; i++) {
		double s = rag_dot_bf16_f32(v, rag_plane[i], RAG_SIM_DIM);

		if (s >= 0)
			sig |= 1ull << (63 - i);
		if (i < bbits && absb)
			absb[i] = fabsf((float)s);
	}
	return sig;
}

static int rag_load_sig(const char *file, uint32_t n, const uint16_t *vecs, uint64_t **out)
{
	char path[1100];
	struct stat st, ss;
	FILE *fp;
	uint32_t count = 0, dim = 0;
	char magic[4];
	uint64_t *sig;
	uint32_t i;

	snprintf(path, sizeof path, "%s.sig", file);
	rag_make_planes();
	if (stat(file, &st) == 0 && stat(path, &ss) == 0 && ss.st_mtime >= st.st_mtime) {
		fp = fopen(path, "rb");
		/* SIG2: плоскости MWC64X/32. SIG1 собран xorshift (13, 17, 5). */
		if (fp && fread(magic, 1, 4, fp) == 4 && !memcmp(magic, "SIG2", 4)
		    && fread(&count, 4, 1, fp) == 1 && fread(&dim, 4, 1, fp) == 1
		    && count == n && dim == RAG_SIM_DIM) {
			sig = malloc((size_t)n * sizeof *sig);
			if (sig && fread(sig, sizeof *sig, n, fp) == n) {
				fclose(fp);
				*out = sig;
				return 0;
			}
			free(sig);
		}
		if (fp)
			fclose(fp);
	}
	sig = malloc((size_t)n * sizeof *sig);
	if (!sig)
		return -1;
	for (i = 0; i < n; i++)
		sig[i] = rag_sig_bf(vecs + (size_t)i * RAG_SIM_DIM, NULL, 0);
	{
		char name[256];
		int dirfd, fd;
		uint32_t d = RAG_SIM_DIM;

		if (open_parent_at(path, name, sizeof name, &dirfd) == 0) {
			fd = tmpfile_at(dirfd);
			if (fd >= 0) {
				if (write_all(fd, "SIG2", 4) != 0
				    || write_all(fd, &n, 4) != 0
				    || write_all(fd, &d, 4) != 0
				    || write_all(fd, sig, (size_t)n * sizeof *sig) != 0) {
					close(fd);
					close(dirfd);
				} else {
					publish_at(fd, dirfd, name);
					close(dirfd);
				}
			} else
				close(dirfd);
		}
	}
	*out = sig;
	return 0;
}

static int rec_path_eq(const struct rag_open *o, int ia, int ib)
{
	uint32_t aa = o->offs[ia], ba = o->offs[ia + 1];
	uint32_t ab = o->offs[ib], bb = o->offs[ib + 1];
	const char *pa = o->names + aa;
	const char *pb = o->names + ab;
	const char *na = memchr(pa, '\n', ba - aa);
	const char *nb = memchr(pb, '\n', bb - ab);
	size_t la = na ? (size_t)(na - pa) : (size_t)(ba - aa);
	size_t lb = nb ? (size_t)(nb - pb) : (size_t)(bb - ab);

	return la == lb && memcmp(pa, pb, la) == 0;
}

static int rag_work_query_ex(const char *file, const char *q, const char *dir,
			     const char *when, int prefilter, int one_file)
{
	struct rag_open o;
	uint16_t bf[RAG_SIM_DIM];
	float qn, sc[RAG_POOL];
	int id[RAG_POOL];
	uint32_t i, n, opened = 0;
	int k, cap;

	if (rag_open(file, &o) != 0) {
		printf("нет плиты %s\n", file);
		return 1;
	}
	n = o.hdr->count;
	if ((dir && dir[0]) || (when && when[0])) {
		int any = 0;

		for (i = 0; i < n; i++) {
			uint32_t a = o.offs[i];
			uint32_t b = o.offs[i + 1];
			const char *rec = o.names + a;
			const char *nl = memchr(rec, '\n', b - a);
			size_t plen = nl ? (size_t)(nl - rec) : (size_t)(b - a);

			if (rec_ok(rec, plen, dir, when)) {
				any = 1;
				break;
			}
		}
		if (!any) {
			printf("в каталоге пусто\n");
			munmap(o.map, o.size);
			return 0;
		}
	}
	if (embed_query(q, bf, &qn) != 0) {
		printf("нет эмбеддера\n");
		munmap(o.map, o.size);
		return 1;
	}
	cap = one_file ? RAG_POOL : RAG_TOP;
	for (k = 0; k < RAG_POOL; k++) {
		id[k] = -1;
		sc[k] = -1.f;
	}
	{
		uint64_t *sig = NULL;
		uint8_t *seen = calloc(n ? n : 1, 1);
		int use_bucket = 0;
		int bbits = 1;
		uint64_t qsig, bucket;

		while (bbits < 12 && ((1u << bbits) * 64u) < n)
			bbits++;
		if (prefilter && !(dir && dir[0]) && !(when && when[0]) &&
		    rag_load_sig(file, n, o.vecs, &sig) == 0) {
			qsig = rag_sig_bf(bf, NULL, bbits);
			bucket = qsig >> (64 - bbits);
			for (i = 0; i < n; i++) {
				uint64_t top = sig[i] >> (64 - bbits);
				if (__builtin_popcountll(top ^ bucket) <= 1)
					seen[i] = 1;
			}
			use_bucket = 1;
		}
again:
		opened = 0;
		for (k = 0; k < cap; k++) {
			id[k] = -1;
			sc[k] = -1.f;
		}
		for (i = 0; i < n; i++) {
			if (use_bucket && !seen[i])
				continue;
			if ((dir && dir[0]) || (when && when[0])) {
				uint32_t a = o.offs[i];
				uint32_t b = o.offs[i + 1];
				const char *rec = o.names + a;
				const char *nl = memchr(rec, '\n', b - a);
				size_t plen = nl ? (size_t)(nl - rec) : (size_t)(b - a);

				if (!rec_ok(rec, plen, dir, when))
					continue;
			}
			opened++;
			keep(id, sc, cap, (int)i, rag_sim_cpu(bf, o.vecs + (size_t)i * RAG_SIM_DIM, qn));
		}
		if (opened == 0 && use_bucket) {
			use_bucket = 0;
			goto again;
		}
		free(sig);
		free(seen);
	}
	if (one_file) {
		int nid[RAG_TOP];
		float nsc[RAG_TOP];
		int u = 0;

		for (k = 0; k < cap && id[k] >= 0 && u < RAG_TOP; k++) {
			int j, dup = 0;

			for (j = 0; j < u; j++)
				if (rec_path_eq(&o, id[k], nid[j])) {
					dup = 1;
					break;
				}
			if (dup)
				continue;
			nid[u] = id[k];
			nsc[u] = sc[k];
			u++;
		}
		for (k = 0; k < RAG_POOL; k++) {
			id[k] = k < u ? nid[k] : -1;
			sc[k] = k < u ? nsc[k] : -1.f;
		}
	}
	{
		const char *doc[RAG_TOP];
		char store[RAG_TOP][RAG_TEXT + 1];
		int ntop = 0;

		for (k = 0; k < RAG_TOP && id[k] >= 0; k++) {
			uint32_t a = o.offs[id[k]];
			uint32_t b = o.offs[id[k] + 1];
			const char *rec = o.names + a;
			const char *nl = memchr(rec, '\n', b - a);
			size_t m;

			doc[ntop] = rec;
			if (nl && (size_t)(nl - rec) + 1 < b - a) {
				m = b - a - (size_t)(nl - rec) - 1;
				if (m > RAG_TEXT)
					m = RAG_TEXT;
				__builtin_memcpy(store[ntop], nl + 1, m);
				store[ntop][m] = 0;
				doc[ntop] = store[ntop];
			}
			ntop++;
		}
		if (ntop && rerank(q, doc, ntop, sc) != 0) {
			printf("нет реранкера\n");
			munmap(o.map, o.size);
			return 1;
		}
		for (k = 0; k < ntop; k++) {
			int best = k;
			int j;

			for (j = k + 1; j < ntop; j++)
				if (sc[j] > sc[best])
					best = j;
			if (best != k) {
				float ts = sc[k];
				int ti = id[k];
				sc[k] = sc[best];
				id[k] = id[best];
				sc[best] = ts;
				id[best] = ti;
			}
		}
	}
	for (k = 0; k < RAG_TOP && id[k] >= 0; k++) {
		if (one_file && sc[k] < 0.05f)
			continue;
		uint32_t a = o.offs[id[k]];
		uint32_t b = o.offs[id[k] + 1];
		const char *rec = o.names + a;
		const char *nl = memchr(rec, '\n', b - a);
		int plen = nl ? (int)(nl - rec) : (int)(b - a);
		const char *text = nl ? nl + 1 : rec;
		const char *nl2;
		int tlen;

		tlen = (int)(b - a) - (int)(text - rec);
		nl2 = memchr(text, '\n', tlen > 0 ? (size_t)tlen : 0);
		if (nl2)
			tlen = (int)(nl2 - text);
		tlen = utf8_fit(text, tlen, 180);
		if (one_file) {
			char title[240];
			int tn = file_title(rec, plen, title, (int)sizeof title);

			if (tn > 0) {
				printf("%.*s\t%.4f\t%s\n", plen, rec, sc[k], title);
				continue;
			}
		}
		printf("%.*s\t%.4f\t%.*s\n", plen, rec, sc[k], tlen > 0 ? tlen : 0, text);
	}
	printf("открыто %u из %u\n", opened, n);
	munmap(o.map, o.size);
	return 0;
}

int rag_work_query_dir(const char *file, const char *q, const char *dir)
{
	return rag_work_query_ex(file, q, dir, NULL, 1, 0);
}

int rag_work_query_log(const char *file, const char *q, const char *dir, const char *when)
{
	return rag_work_query_ex(file, q, dir, when, 0, 1);
}

#ifndef RAG_APPLET
static int import_rag1(const char *src, const char *dst)
{
	FILE *in;
	uint8_t hdr[80];
	uint32_t ver, dim, count, i;
	struct rag_build b;

	in = fopen(src, "rb");
	if (!in)
		return 1;
	if (fread(hdr, 1, 80, in) != 80 || memcmp(hdr, "RAG1", 4) != 0) {
		fclose(in);
		return 1;
	}
	__builtin_memcpy(&ver, hdr + 4, 4);
	__builtin_memcpy(&dim, hdr + 8, 4);
	__builtin_memcpy(&count, hdr + 12, 4);
	if (ver != 1 || dim != RAG_SIM_DIM || count == 0) {
		fclose(in);
		return 1;
	}
	rag_build_begin(&b, dim);
	for (i = 0; i < count; i++) {
		uint32_t lp, lt, keep;
		char name[1024];
		char text[RAG_TEXT + 1];
		float v[RAG_SIM_DIM];

		if (fread(&lp, 4, 1, in) != 1 || lp >= sizeof name)
			break;
		if (fread(name, 1, lp, in) != lp)
			break;
		name[lp] = 0;
		if (fread(&lt, 4, 1, in) != 1)
			break;
		keep = lt > RAG_TEXT ? RAG_TEXT : lt;
		if (fread(text, 1, keep, in) != keep)
			break;
		text[keep] = 0;
		if (lt > keep && fseek(in, (long)(lt - keep), SEEK_CUR) != 0)
			break;
		if (fread(v, sizeof(float), RAG_SIM_DIM, in) != RAG_SIM_DIM)
			break;
		rag_build_add(&b, name, text, v);
	}
	fclose(in);
	if (b.count != count || rag_build_write(&b, dst) != 0) {
		rag_build_end(&b);
		return 1;
	}
	rag_build_end(&b);
	fprintf(stderr, "плита %s записей %u\n", dst, count);
	return 0;
}

int main(int argc, char **argv)
{
	if (argc == 4 && !strcmp(argv[1], "import"))
		return import_rag1(argv[2], argv[3]);
	if (argc == 3 && !strcmp(argv[1], "stat")) {
		struct rag_build b;

		if (rag_build_load(&b, argv[2]) != 0)
			return 1;
		fprintf(stderr, "%u\n", b.count);
		rag_build_end(&b);
		return 0;
	}
	fprintf(stderr, "rag-work import RAG1 ПЛИТА | rag-work stat ПЛИТА\n");
	return 2;
}
#endif
