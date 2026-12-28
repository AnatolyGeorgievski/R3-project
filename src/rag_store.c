/* Стадия 0. Контракт функций — в rag_store.h.
 * Сборка читает RAG1 и пишет RAG2. Запрос эмбеддит только строку.
 * log/expert и log/taburet не читает.
 */
#include "rag_store.h"
#include "rag_mwc.h"
#include "rag_slab.h"
#include "h128.h"
#include "glib.h"
#include "http_app.h"
#include "json.h"
#include "project_config.h"

#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <sys/mman.h>
#include <unistd.h>

#define RAG_HDR 24
#define RAG_NFLIP 4
#define RAG_TOP 8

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

struct rag_store {
	void *map;
	size_t size;
	uint32_t count;
	uint32_t bbits;
	uint32_t nrec;
	const struct rag_plane *planes;
	const struct rag_dir_record *dirs;
	const struct rag_vec_record *vecs;
	const char *texts;
};

int rag_bbits(uint32_t nrows)
{
	int b = 0;

	if (nrows == 0)
		return 0;
	while (b < 31 && ((uint64_t)1 << b) * RAG_SLOTS < nrows)
		b++;
	return b;
}

static uint32_t bucket_of(uint64_t sig, uint32_t bbits)
{
	if (bbits == 0 || bbits > 63)
		return 0;
	return (uint32_t)(sig >> (64 - bbits));
}

void rag_planes_draw(struct rag_plane *p, uint32_t seed)
{
	struct rag_mwc s;
	int i, k;

	rag_mwc_seed(&s, seed ? seed : 0xA5A5u);
	for (i = 0; i < RAG_NPLANE; i++) {
		double n2 = 0;

		for (k = 0; k < RAG_DIM; k++) {
			float g = ((int16_t)rag_mwc_next(&s)) * 0x1.0p-15f;

			p[i].n[k] = g;
			n2 += (double)g * g;
		}
		float inv_n2 = (n2 > 0.0f) ? (1.0f / sqrtf((float)n2)) : 0.0f;
		for (k = 0; k < RAG_DIM; k++)
			p[i].n[k] *= inv_n2;
	}
}

uint64_t rag_sign(const struct rag_plane *p, const float *v)
{
	uint64_t sig = 0;
	int i;

	for (i = 0; i < RAG_NPLANE; i++) {
		if (rag_dot_f32(p[i].n, v, RAG_DIM) >= 0)
			sig |= (uint64_t)1 << (63 - i);
	}
	return sig;
}

uint16_t rag_f32_to_bf16(float x)
{
	uint32_t u, lsb, round;

	memcpy(&u, &x, 4);
	lsb = (u >> 16) & 1u;
	round = 0x7fffu + lsb;
	return (uint16_t)((u + round) >> 16);
}

float rag_bf16_to_f32(uint16_t h)
{
	uint32_t u = (uint32_t)h << 16;
	float x;

	memcpy(&x, &u, 4);
	return x;
}

float rag_cosine_bf16(const uint16_t *a, const uint16_t *b)
{
	return rag_vec_cos_bf16(a, b, RAG_DIM);
}


int tmpfile_at(int dirfd);
int publish_at(int fd, int dirfd, const char *name);

static int open_out_at(const char *path, char *name, size_t nlen, int *dirfd, FILE **out)
{
	const char *slash = strrchr(path, '/');
	const char *base = slash ? slash + 1 : path;
	size_t n = strlen(base);
	int fd;

	*out = NULL;
	*dirfd = -1;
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
	if (*dirfd < 0)
		return -1;
	fd = tmpfile_at(*dirfd);
	if (fd < 0) {
		close(*dirfd);
		*dirfd = -1;
		return -1;
	}
	*out = fdopen(fd, "w+");
	if (!*out) {
		close(fd);
		close(*dirfd);
		*dirfd = -1;
		return -1;
	}
	return 0;
}

static int finish_publish(FILE *out, int dirfd, const char *name)
{
	int held;

	if (fflush(out) != 0) {
		fclose(out);
		return -1;
	}
	held = dup(fileno(out));
	fclose(out);
	if (held < 0)
		return -1;
	return publish_at(held, dirfd, name);
}

static int write_all(FILE *fp, const void *p, size_t n)
{
	return fwrite(p, 1, n, fp) == n ? 0 : -1;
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
	while (*b && *b != ']') {
		char *end = NULL;
		float x;

		while (*b == ',' || *b == ' ' || *b == '\n' || *b == '\r' || *b == '\t')
			b++;
		if (*b == ']')
			break;
		x = strtof(b, &end);
		if (end == b || n >= RAG_DIM)
			return -1;
		v[n++] = x;
		b = end;
	}
	return n == RAG_DIM ? 0 : -1;
}

static int blob_add(char **blob, size_t *n, size_t *cap, const void *s, size_t len, uint32_t *off)
{
	if (*n + len > *cap) {
		size_t c = *cap ? *cap : 4096;

		while (c < *n + len)
			c *= 2;
		*blob = realloc(*blob, c);
		if (!*blob)
			return -1;
		*cap = c;
	}
	if (off)
		*off = (uint32_t)*n;
	if (len)
		memcpy(*blob + *n, s, len);
	*n += len;
	return 0;
}

struct rec {
	char *path;
	char *text;
	uint16_t *bf;
	uint64_t sig;
};

struct grp {
	uint32_t *ix;
	uint32_t n;
};

int rag_store_build(const char *src, const char *dst)
{
	FILE *in = NULL, *out = NULL;
	uint8_t hdr[80];
	uint32_t version, dim, count, bbits, nrec, i, g;
	struct rag_plane *planes = NULL;
	struct rec *recs = NULL;
	struct grp *grp = NULL;
	struct rag_vec_record *vr = NULL;
	char *blob = NULL;
	size_t blob_n = 0, blob_cap = 0;
	int rc = -1;
	int dirfd = -1;
	char name[256];

	in = fopen(src, "rb");
	if (!in)
		return -1;
	if (fread(hdr, 1, 80, in) != 80 || memcmp(hdr, "RAG1", 4) != 0)
		goto done;
	memcpy(&version, hdr + 4, 4);
	memcpy(&dim, hdr + 8, 4);
	memcpy(&count, hdr + 12, 4);
	if (version != 1 || dim != RAG_DIM || count == 0)
		goto done;

	bbits = (uint32_t)rag_bbits(count);
	nrec = 1u << bbits;
	planes = calloc(RAG_NPLANE, sizeof *planes);
	recs = calloc(count, sizeof *recs);
	grp = calloc(nrec, sizeof *grp);
	vr = calloc(1, sizeof *vr);
	if (!planes || !recs || !grp || !vr)
		goto done;
	rag_planes_draw(planes, 0xA5A5u);

	for (i = 0; i < count; i++) {
		uint32_t lp, lt, bucket;
		float *v = malloc(RAG_DIM * sizeof *v);

		if (!v)
			goto done;
		if (fread(&lp, 4, 1, in) != 1)
			goto done;
		recs[i].path = malloc(lp + 1);
		if (!recs[i].path || fread(recs[i].path, 1, lp, in) != lp)
			goto done;
		recs[i].path[lp] = 0;
		if (fread(&lt, 4, 1, in) != 1)
			goto done;
		recs[i].text = malloc(lt + 1);
		if (!recs[i].text || fread(recs[i].text, 1, lt, in) != lt)
			goto done;
		recs[i].text[lt] = 0;
		if (fread(v, sizeof(float), RAG_DIM, in) != RAG_DIM)
			goto done;
		recs[i].sig = rag_sign(planes, v);
		recs[i].bf = malloc(RAG_DIM * sizeof(uint16_t));
		if (!recs[i].bf)
			goto done;
		for (g = 0; g < RAG_DIM; g++)
			recs[i].bf[g] = rag_f32_to_bf16(v[g]);
		free(v);
		v = NULL;
		bucket = bucket_of(recs[i].sig, bbits);
		grp[bucket].ix = realloc(grp[bucket].ix, (grp[bucket].n + 1) * sizeof(uint32_t));
		if (!grp[bucket].ix)
			goto done;
		grp[bucket].ix[grp[bucket].n++] = i;
	}

	if (open_out_at(dst, name, sizeof name, &dirfd, &out) != 0)
		goto done;
	{
		uint8_t oh[RAG_HDR];
		uint32_t ver = 1, d = RAG_DIM, np = RAG_NPLANE;

		memset(oh, 0, sizeof oh);
		memcpy(oh, "RAG2", 4);
		memcpy(oh + 4, &ver, 4);
		memcpy(oh + 8, &d, 4);
		memcpy(oh + 12, &np, 4);
		memcpy(oh + 16, &count, 4);
		memcpy(oh + 20, &bbits, 4);
		if (write_all(out, oh, sizeof oh) != 0 || write_all(out, planes, sizeof(*planes) * RAG_NPLANE) != 0)
			goto done;
	}

	{
		uint64_t base_dirs = RAG_HDR + sizeof(*planes) * RAG_NPLANE;
		uint64_t base_vecs = base_dirs + (uint64_t)nrec * sizeof(struct rag_dir_record);
		uint64_t base_text;
		uint64_t ov;
		struct rag_dir_record *dirs = calloc(nrec, sizeof *dirs);
		uint32_t *chunk_at = calloc(nrec, sizeof *chunk_at);

		if (!dirs || !chunk_at)
			goto done;
		for (g = 0; g < nrec; g++) {
			uint32_t n = grp[g].n > RAG_SLOTS ? RAG_SLOTS : grp[g].n;
			uint32_t s;

			dirs[g].len = n;
			for (s = 0; s < n; s++) {
				struct rec *r = &recs[grp[g].ix[s]];
				uint32_t off = 0;

				if (blob_add(&blob, &blob_n, &blob_cap, r->path, strlen(r->path), &off) != 0 ||
				    blob_add(&blob, &blob_n, &blob_cap, "\n", 1, NULL) != 0 ||
				    blob_add(&blob, &blob_n, &blob_cap, r->text, strlen(r->text), NULL) != 0)
					goto done;
				dirs[g].text_off[s] = off;
				dirs[g].text_len[s] = (uint32_t)(strlen(r->path) + 1 + strlen(r->text));
				dirs[g].sig[s] = r->sig;
			}
			chunk_at[g] = n;
		}
		{
			struct ov_item {
				uint32_t bucket;
				uint32_t at;
				struct rag_dir_record dr;
			} *ovs = NULL;
			uint32_t nov = 0;

			for (g = 0; g < nrec; g++) {
				uint32_t at = chunk_at[g];

				while (at < grp[g].n) {
					uint32_t n = grp[g].n - at;
					uint32_t s;
					struct ov_item *it;

					if (n > RAG_SLOTS)
						n = RAG_SLOTS;
					ovs = realloc(ovs, (nov + 1) * sizeof *ovs);
					if (!ovs)
						goto done;
					it = &ovs[nov];
					memset(it, 0, sizeof *it);
					it->bucket = g;
					it->at = at;
					it->dr.len = n;
					for (s = 0; s < n; s++) {
						struct rec *r = &recs[grp[g].ix[at + s]];
						uint32_t off = 0;

						if (blob_add(&blob, &blob_n, &blob_cap, r->path, strlen(r->path), &off) != 0 ||
						    blob_add(&blob, &blob_n, &blob_cap, "\n", 1, NULL) != 0 ||
						    blob_add(&blob, &blob_n, &blob_cap, r->text, strlen(r->text), NULL) != 0)
							goto done;
						it->dr.text_off[s] = off;
						it->dr.text_len[s] = (uint32_t)(strlen(r->path) + 1 + strlen(r->text));
						it->dr.sig[s] = r->sig;
					}
					at += n;
					nov++;
				}
			}
			base_text = base_vecs + (uint64_t)nrec * sizeof(struct rag_vec_record);
			ov = base_text + blob_n;
			for (g = 0; g < nrec; g++) {
				uint64_t *link = &dirs[g].overflow;
				uint32_t k;

				for (k = 0; k < nov; k++) {
					if (ovs[k].bucket != g)
						continue;
					*link = ov;
					link = &ovs[k].dr.overflow;
					ov += sizeof(struct rag_dir_record) + sizeof *vr;
				}
			}
			if (fseek(out, (long)base_dirs, SEEK_SET) != 0 || write_all(out, dirs, nrec * sizeof *dirs) != 0) {
				free(ovs);
				goto done;
			}
			for (g = 0; g < nrec; g++) {
				uint32_t n = dirs[g].len;
				uint32_t s;

				memset(vr, 0, sizeof *vr);
				for (s = 0; s < n; s++)
					memcpy(vr->v[s].bf, recs[grp[g].ix[s]].bf, RAG_DIM * sizeof(uint16_t));
				if (write_all(out, vr, sizeof *vr) != 0) {
					free(ovs);
					goto done;
				}
			}
			if (blob_n && write_all(out, blob, blob_n) != 0) {
				free(ovs);
				goto done;
			}
			for (g = 0; g < nov; g++) {
				uint32_t s;

				if (write_all(out, &ovs[g].dr, sizeof ovs[g].dr) != 0) {
					free(ovs);
					goto done;
				}
				memset(vr, 0, sizeof *vr);
				for (s = 0; s < ovs[g].dr.len; s++)
					memcpy(vr->v[s].bf, recs[grp[ovs[g].bucket].ix[ovs[g].at + s]].bf,
					       RAG_DIM * sizeof(uint16_t));
				if (write_all(out, vr, sizeof *vr) != 0) {
					free(ovs);
					goto done;
				}
			}
			free(ovs);
		}
		free(dirs);
		free(chunk_at);
	}

	fprintf(stderr, "%u\n", count);
	rc = 0;

done:
	if (in)
		fclose(in);
	if (out) {
		if (rc == 0 && finish_publish(out, dirfd, name) != 0)
			rc = -1;
		else if (rc != 0)
			fclose(out);
	}
	if (dirfd >= 0)
		close(dirfd);
	if (recs) {
		for (i = 0; i < count; i++) {
			free(recs[i].path);
			free(recs[i].text);
			free(recs[i].bf);
		}
	}
	free(recs);
	if (grp) {
		for (g = 0; g < nrec; g++)
			free(grp[g].ix);
	}
	free(grp);
	free(planes);
	free(vr);
	free(blob);
	return rc;
}

int rag_store_open(const char *path, rag_store **out)
{
	struct rag_store *s;
	int fd;
	uint32_t version, dim, nplane;
	off_t sz;

	*out = NULL;
	fd = open(path, O_RDONLY);
	if (fd < 0)
		return -1;
	sz = lseek(fd, 0, SEEK_END);
	if (sz < RAG_HDR) {
		close(fd);
		return -1;
	}
	s = g_slice_new0(struct rag_store);
	s->map = mmap(NULL, (size_t)sz, PROT_READ, MAP_PRIVATE, fd, 0);
	close(fd);
	if (s->map == MAP_FAILED) {
		g_slice_free(struct rag_store, s);
		return -1;
	}
	s->size = (size_t)sz;
	if (memcmp(s->map, "RAG2", 4) != 0)
		goto bad;
	memcpy(&version, (char *)s->map + 4, 4);
	memcpy(&dim, (char *)s->map + 8, 4);
	memcpy(&nplane, (char *)s->map + 12, 4);
	memcpy(&s->count, (char *)s->map + 16, 4);
	memcpy(&s->bbits, (char *)s->map + 20, 4);
	if (version != 1 || dim != RAG_DIM || nplane != RAG_NPLANE || s->bbits > 31)
		goto bad;
	s->nrec = 1u << s->bbits;
	s->planes = (const struct rag_plane *)((char *)s->map + RAG_HDR);
	s->dirs = (const struct rag_dir_record *)(s->planes + RAG_NPLANE);
	s->vecs = (const struct rag_vec_record *)(s->dirs + s->nrec);
	s->texts = (const char *)(s->vecs + s->nrec);
	if ((const char *)s->texts > (char *)s->map + s->size)
		goto bad;
	*out = s;
	return 0;
bad:
	munmap(s->map, s->size);
	g_slice_free(struct rag_store, s);
	return -1;
}

void rag_store_close(rag_store *s)
{
	munmap(s->map, s->size);
	g_slice_free(struct rag_store, s);
}

/* q и v не NULL. Тело и ответ — GString нити, первый вызов выделяет, дальше перезапись. */
static int embed_query(const char *q, float *v)
{
	GString *body = http_session_body();
	GString *resp = http_session_resp();
	const char *payload;

	if (models_ready() != 0)
		return -1;
	g_string_append(body, "{\"content\": \"");
	json_escape_append(body, instruct, strlen(instruct));
	json_escape_append(body, q, strlen(q));
	g_string_append(body, "\"}");
	if (model_post(resp, embed_host, embed_port, "/embedding", body->str, body->len) != 0)
		return -1;
	payload = http_body(resp);
	return payload ? parse_vec(payload, v) : -1;
}

struct hit {
	float cos;
	float score;
	const char *ent;
	uint32_t elen;
};

static int cmp_score(const void *a, const void *b)
{
	const struct hit *x = a, *y = b;

	if (x->score < y->score)
		return 1;
	if (x->score > y->score)
		return -1;
	return 0;
}

static int rerank(const char *q, struct hit *h, int n)
{
	GString *body = http_session_body();
	GString *resp;
	const char *p;
	int i;

	g_string_append(body, "{\"query\":\"");
	json_escape_append(body, q, strlen(q));
	g_string_append(body, "\",\"documents\":[");
	for (i = 0; i < n; i++) {
		size_t m = h[i].elen < 1500 ? h[i].elen : 1500;
		const char *text = memchr(h[i].ent, '\n', h[i].elen);
		size_t skip = 0;

		if (text && (size_t)(text - h[i].ent) + 1 < h[i].elen) {
			skip = (size_t)(text - h[i].ent) + 1;
			if (skip < m)
				m -= skip;
			else
				m = 0;
			text++;
		} else {
			text = h[i].ent;
		}
		if (i)
			g_string_append_c(body, ',');
		g_string_append_c(body, '"');
		json_escape_append(body, text, m);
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
		h[i].score = -1e30f;
	p = strchr(p, '[');
	while (p && (p = strstr(p, "\"index\""))) {
		int idx;
		float sc = 0;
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
			h[idx].score = sc;
		p = ip + 1;
	}
		qsort(h, (size_t)n, sizeof *h, cmp_score);
	return 0;
}

static void print_hit(const struct hit *h)
{
	const char *nl = memchr(h->ent, '\n', h->elen);
	size_t plen = nl ? (size_t)(nl - h->ent) : h->elen;
	const char *path = h->ent;
	size_t i;
	const char *text;
	size_t tlen, llen;
	const char *nl2;

	for (i = 0; i + 4 <= plen; i++) {
		if (memcmp(h->ent + i, "log/", 4) == 0) {
			path = h->ent + i;
			plen -= i;
			break;
		}
	}
	text = nl ? nl + 1 : h->ent;
	tlen = nl ? h->elen - (size_t)(text - h->ent) : 0;
	nl2 = memchr(text, '\n', tlen);
	llen = nl2 ? (size_t)(nl2 - text) : tlen;
	printf("%.*s\t%.4f\t%.*s\n", (int)plen, path, h->score, (int)llen, text);
}

static int seen_bucket(uint32_t *seen, uint32_t n, uint32_t b)
{
	uint32_t i;

	for (i = 0; i < n; i++)
		if (seen[i] == b)
			return 1;
	return 0;
}

static int take_chain(const rag_store *s, uint32_t bucket, struct hit **hits, uint32_t *nh, uint32_t *cap, int *touched)
{
	int primary = 1;
	uint64_t off = 0;
	int hop;

	for (hop = 0; hop < 8; hop++) {
		const struct rag_dir_record *d;
		const struct rag_vec_record *v;
		uint32_t sslot;

		if (primary) {
			if (bucket >= s->nrec)
				return -1;
			d = &s->dirs[bucket];
			v = &s->vecs[bucket];
		} else {
			if (off + sizeof *d + sizeof *v > s->size)
				return -1;
			d = (const struct rag_dir_record *)((char *)s->map + off);
			v = (const struct rag_vec_record *)((char *)d + sizeof *d);
		}
		for (sslot = 0; sslot < d->len && sslot < RAG_SLOTS; sslot++) {
			struct hit hit;
			const char *ent;
			uint32_t elen = d->text_len[sslot];

			if ((size_t)(s->texts - (char *)s->map) + d->text_off[sslot] + elen > s->size)
				return -1;
			ent = s->texts + d->text_off[sslot];
			hit.cos = rag_cosine_bf16(v->v[sslot].bf, v->v[sslot].bf);
			hit.score = hit.cos;
			hit.ent = ent;
			hit.elen = elen;
			(void)hit.cos;
			if (*nh >= *cap) {
				*cap = *cap ? *cap * 2 : 64;
				*hits = realloc(*hits, *cap * sizeof **hits);
				if (!*hits)
					return -1;
			}
			(*hits)[*nh] = hit;
			(*hits)[*nh].cos = 0;
			(*nh)++;
			(*touched)++;
		}
		if (!d->overflow)
			break;
		off = d->overflow;
		primary = 0;
	}
	return 0;
}

int rag_store_query(rag_store *s, const char *q)
{
	float v[RAG_DIM];
	uint16_t qbf[RAG_DIM];
	float dist[RAG_NPLANE];
	int order[RAG_NPLANE];
	uint64_t sig;
	uint32_t bucket, i, j, nb = 0;
	uint32_t seen[16];
	uint32_t nseen = 0;
	struct hit *hits = NULL;
	uint32_t nh = 0, cap = 0;
	int touched = 0;
	int top;

	if (embed_query(q, v) != 0)
		return -1;
	for (i = 0; i < RAG_DIM; i++)
		qbf[i] = rag_f32_to_bf16(v[i]);
	sig = rag_sign(s->planes, v);
	bucket = bucket_of(sig, s->bbits);
	for (i = 0; i < s->bbits && i < RAG_NPLANE; i++) {
		double acc = rag_dot_f32(s->planes[i].n, v, RAG_DIM);

		dist[i] = acc < 0 ? (float)-acc : (float)acc;
		order[i] = (int)i;
	}
	for (i = 0; i < s->bbits; i++) {
		for (j = i + 1; j < s->bbits; j++) {
			if (dist[order[j]] < dist[order[i]]) {
				int t = order[i];

				order[i] = order[j];
				order[j] = t;
			}
		}
	}
	seen[nseen++] = bucket;
	if (take_chain(s, bucket, &hits, &nh, &cap, &touched) != 0) {
		free(hits);
		return -1;
	}
	for (i = 0; i < s->bbits && nb < RAG_NFLIP; i++) {
		int plane = order[i];
		uint64_t flipped = sig ^ ((uint64_t)1 << (63 - plane));
		uint32_t b = bucket_of(flipped, s->bbits);

		if (seen_bucket(seen, nseen, b) || nseen >= 16)
			continue;
		seen[nseen++] = b;
		if (take_chain(s, b, &hits, &nh, &cap, &touched) != 0) {
			free(hits);
			return -1;
		}
		nb++;
	}
	if (nh < 64 && s->bbits >= 2) {
		int p0 = order[0], p1 = order[1];
		uint64_t flipped = sig ^ ((uint64_t)1 << (63 - p0)) ^ ((uint64_t)1 << (63 - p1));
		uint32_t b = bucket_of(flipped, s->bbits);

		if (!seen_bucket(seen, nseen, b) && nseen < 16) {
			seen[nseen++] = b;
			if (take_chain(s, b, &hits, &nh, &cap, &touched) != 0) {
				free(hits);
				return -1;
			}
		}
	}
	for (i = 0; i < nh; i++) {
		const struct rag_dir_record *d = NULL;
		const struct rag_vec_record *vr = NULL;
		(void)d;
		(void)vr;
		hits[i].cos = 0;
	}
	/* Косинус по уже собранным слотам: перечитаю цепочки и запишу его в hits по порядку. */
	{
		uint32_t at = 0, k;

		for (k = 0; k < nseen; k++) {
			int primary = 1;
			uint64_t off = 0;
			int hop;

			for (hop = 0; hop < 8; hop++) {
				const struct rag_dir_record *d;
				const struct rag_vec_record *vec;
				uint32_t sslot;

				if (primary) {
					d = &s->dirs[seen[k]];
					vec = &s->vecs[seen[k]];
				} else {
					d = (const struct rag_dir_record *)((char *)s->map + off);
					vec = (const struct rag_vec_record *)((char *)d + sizeof *d);
				}
				for (sslot = 0; sslot < d->len && sslot < RAG_SLOTS; sslot++) {
					if (at < nh)
						hits[at].cos = rag_cosine_bf16(vec->v[sslot].bf, qbf);
					at++;
				}
				if (!d->overflow)
					break;
				off = d->overflow;
				primary = 0;
			}
		}
	}
	top = (int)nh < RAG_TOP ? (int)nh : RAG_TOP;
	for (i = 0; i < (uint32_t)top; i++) {
		uint32_t best = i;

		for (j = i + 1; j < nh; j++)
			if (hits[j].cos > hits[best].cos)
				best = j;
		if (best != i) {
			struct hit t = hits[i];

			hits[i] = hits[best];
			hits[best] = t;
		}
	}
	fprintf(stderr, "тронуто %d\n", touched);
	if (top == 0) {
		free(hits);
		return 0;
	}
	if (rerank(q, hits, top) != 0) {
		free(hits);
		return -1;
	}
	for (i = 0; i < (uint32_t)top; i++)
		print_hit(&hits[i]);
	fflush(stdout);
	free(hits);
	return 0;
}

static int pwrite_full(int fd, const void *p, size_t n, off_t off)
{
	const char *c = p;

	while (n) {
		ssize_t k = pwrite(fd, c, n, off);

		if (k < 0) {
			if (errno == EINTR)
				continue;
			return -1;
		}
		c += k;
		n -= (size_t)k;
		off += k;
	}
	return 0;
}

static int pread_full(int fd, void *p, size_t n, off_t off)
{
	char *c = p;

	while (n) {
		ssize_t k = pread(fd, c, n, off);

		if (k < 0) {
			if (errno == EINTR)
				continue;
			return -1;
		}
		if (k == 0)
			return -1;
		c += k;
		n -= (size_t)k;
		off += k;
	}
	return 0;
}

static int rag_store_put_sig(const char *file, const char *doc, const char *text,
			     const uint16_t *bf, uint64_t sig)
{
	int fd = -1;
	uint8_t hdr[RAG_HDR];
	uint32_t bbits, nrec, count, bucket, slot;
	uint64_t dir_base, vec_base, text_base, dir_off, vec_off;
	struct rag_dir_record dr;
	off_t end;
	size_t dlen, tlen, blen;
	char *blob = NULL;
	int rc = -1;

	fd = open(file, O_RDWR);
	if (fd < 0)
		return -1;
	if (pread_full(fd, hdr, sizeof hdr, 0) != 0 || memcmp(hdr, "RAG2", 4) != 0)
		goto out;
	memcpy(&bbits, hdr + 20, 4);
	memcpy(&count, hdr + 16, 4);
	if (bbits > 31)
		goto out;
	nrec = 1u << bbits;
	dir_base = RAG_HDR + (uint64_t)RAG_NPLANE * sizeof(struct rag_plane);
	vec_base = dir_base + (uint64_t)nrec * sizeof(struct rag_dir_record);
	text_base = vec_base + (uint64_t)nrec * sizeof(struct rag_vec_record);
	bucket = bucket_of(sig, bbits);
	if (bucket >= nrec)
		goto out;
	dir_off = dir_base + (uint64_t)bucket * sizeof dr;
	vec_off = vec_base + (uint64_t)bucket * sizeof(struct rag_vec_record);
	if (pread_full(fd, &dr, sizeof dr, (off_t)dir_off) != 0)
		goto out;
	while (dr.len >= RAG_SLOTS && dr.overflow) {
		dir_off = dr.overflow;
		vec_off = dir_off + sizeof dr;
		if (pread_full(fd, &dr, sizeof dr, (off_t)dir_off) != 0)
			goto out;
	}
	dlen = strlen(doc);
	tlen = strlen(text);
	blen = dlen + 1 + tlen;
	blob = malloc(blen);
	if (!blob)
		goto out;
	memcpy(blob, doc, dlen);
	blob[dlen] = '\n';
	memcpy(blob + dlen + 1, text, tlen);
	end = lseek(fd, 0, SEEK_END);
	if (end < (off_t)text_base)
		goto out;
	if (dr.len < RAG_SLOTS) {
		slot = dr.len;
		dr.sig[slot] = sig;
		dr.text_off[slot] = (uint32_t)(end - (off_t)text_base);
		dr.text_len[slot] = (uint32_t)blen;
		dr.len++;
		if (pwrite_full(fd, blob, blen, end) != 0)
			goto out;
		if (pwrite_full(fd, &dr, sizeof dr, (off_t)dir_off) != 0)
			goto out;
		if (pwrite_full(fd, bf, RAG_DIM * sizeof(uint16_t),
				(off_t)(vec_off + (uint64_t)slot * sizeof(struct rag_vec))) != 0)
			goto out;
	} else {
		struct rag_dir_record neu;
		struct rag_vec_record *vr = calloc(1, sizeof *vr);
		off_t pair;

		if (!vr)
			goto out;
		if (pwrite_full(fd, blob, blen, end) != 0) {
			free(vr);
			goto out;
		}
		pair = end + (off_t)blen;
		memset(&neu, 0, sizeof neu);
		neu.len = 1;
		neu.sig[0] = sig;
		neu.text_off[0] = (uint32_t)(end - (off_t)text_base);
		neu.text_len[0] = (uint32_t)blen;
		memcpy(vr->v[0].bf, bf, RAG_DIM * sizeof(uint16_t));
		dr.overflow = (uint64_t)pair;
		if (pwrite_full(fd, &neu, sizeof neu, pair) != 0 ||
		    pwrite_full(fd, vr, sizeof *vr, pair + (off_t)sizeof neu) != 0 ||
		    pwrite_full(fd, &dr, sizeof dr, (off_t)dir_off) != 0) {
			free(vr);
			goto out;
		}
		free(vr);
	}
	count++;
	if (pwrite_full(fd, &count, 4, 16) != 0)
		goto out;
	rc = 0;
out:
	free(blob);
	if (fd >= 0)
		close(fd);
	return rc;
}

int rag_store_put(const char *file, const char *doc, const char *text, const float *v)
{
	rag_store *s = NULL;
	uint16_t bf[RAG_DIM];
	uint64_t sig;
	int i, rc;

	if (rag_store_open(file, &s) != 0)
		return -1;
	sig = rag_sign(s->planes, v);
	rag_store_close(s);
	for (i = 0; i < RAG_DIM; i++)
		bf[i] = rag_f32_to_bf16(v[i]);
	rc = rag_store_put_sig(file, doc, text, bf, sig);
	return rc;
}

static int stage1(const char *file)
{
	rag_store *s = NULL;
	struct rag_dir_record neighbor, again, primary;
	uint32_t bucket = 0, nb, i, best_n = 0;
	uint64_t dir_base, neighbor_off, sig = 0;
	uint16_t bf[RAG_DIM];
	const char *ent, *nl;
	char *doc = NULL, *text = NULL;
	uint32_t elen;
	int rc = 1;

	if (rag_store_open(file, &s) != 0)
		return 1;
	for (i = 0; i < s->nrec; i++) {
		if (s->dirs[i].len >= best_n) {
			best_n = s->dirs[i].len;
			bucket = i;
		}
	}
	nb = (bucket + 1) % s->nrec;
	neighbor = s->dirs[nb];
	dir_base = (uint64_t)((const char *)s->dirs - (const char *)s->map);
	neighbor_off = dir_base + (uint64_t)nb * sizeof neighbor;
	if (s->dirs[bucket].len == 0) {
		rag_store_close(s);
		fprintf(stderr, "корзина пуста\n");
		return 1;
	}
	elen = s->dirs[bucket].text_len[0];
	ent = s->texts + s->dirs[bucket].text_off[0];
	nl = memchr(ent, '\n', elen);
	if (!nl) {
		rag_store_close(s);
		return 1;
	}
	doc = strndup(ent, (size_t)(nl - ent));
	text = strndup(nl + 1, elen - (size_t)(nl + 1 - ent));
	sig = s->dirs[bucket].sig[0];
	memcpy(bf, s->vecs[bucket].v[0].bf, sizeof bf);
	rag_store_close(s);
	if (!doc || !text)
		goto out;
	for (i = best_n; i < RAG_SLOTS; i++) {
		if (rag_store_put_sig(file, doc, text, bf, sig) != 0)
			goto out;
	}
	if (rag_store_put_sig(file, doc, text, bf, sig) != 0)
		goto out;
	if (rag_store_open(file, &s) != 0)
		goto out;
	again = s->dirs[nb];
	primary = s->dirs[bucket];
	if (memcmp(&neighbor, &again, sizeof neighbor) != 0 || primary.overflow == 0) {
		rag_store_close(s);
		goto out;
	}
	{
		const struct rag_dir_record *tail;
		uint64_t off = primary.overflow;
		int hop, found = 0;

		tail = (const struct rag_dir_record *)((const char *)s->map + off);
		for (hop = 0; hop < 8; hop++) {
			uint32_t sslot;

			for (sslot = 0; sslot < tail->len; sslot++) {
				if (tail->sig[sslot] == sig)
					found = 1;
			}
			if (!tail->overflow)
				break;
			off = tail->overflow;
			tail = (const struct rag_dir_record *)((const char *)s->map + off);
		}
		if (!found) {
			rag_store_close(s);
			goto out;
		}
		printf("сосед %u смещение %llu тот же\n", nb, (unsigned long long)neighbor_off);
		printf("overflow %llu подпись совпала\n", (unsigned long long)primary.overflow);
		rag_store_close(s);
		rc = 0;
	}
out:
	free(doc);
	free(text);
	return rc;
}

struct ram_slot {
	uint64_t id;
	uint16_t bf[RAG_DIM];
	float cos_file;
	float cos_ram;
};

static int stage2(const char *file, const char *q)
{
	rag_store *s = NULL;
	float v[RAG_DIM];
	uint16_t qbf[RAG_DIM];
	float dist[RAG_NPLANE];
	int order[RAG_NPLANE];
	uint64_t sig;
	uint32_t bucket, i, j, nb = 0, nseen = 0;
	uint32_t seen[16];
	struct ram_slot *hot = NULL;
	uint32_t nh = 0, cap = 0;
	uint64_t from_file[RAG_TOP], from_ram[RAG_TOP];
	int top, rc = 1;

	if (rag_store_open(file, &s) != 0)
		return 1;
	if (embed_query(q, v) != 0) {
		rag_store_close(s);
		return 1;
	}
	for (i = 0; i < RAG_DIM; i++)
		qbf[i] = rag_f32_to_bf16(v[i]);
	sig = rag_sign(s->planes, v);
	bucket = bucket_of(sig, s->bbits);
	for (i = 0; i < s->bbits && i < RAG_NPLANE; i++) {
		double acc = rag_dot_f32(s->planes[i].n, v, RAG_DIM);

		dist[i] = acc < 0 ? (float)-acc : (float)acc;
		order[i] = (int)i;
	}
	for (i = 0; i < s->bbits; i++) {
		for (j = i + 1; j < s->bbits; j++) {
			if (dist[order[j]] < dist[order[i]]) {
				int t = order[i];

				order[i] = order[j];
				order[j] = t;
			}
		}
	}
	seen[nseen++] = bucket;
	for (i = 0; i < s->bbits && nb < RAG_NFLIP; i++) {
		int plane = order[i];
		uint64_t flipped = sig ^ ((uint64_t)1 << (63 - plane));
		uint32_t b = bucket_of(flipped, s->bbits);

		if (seen_bucket(seen, nseen, b) || nseen >= 16)
			continue;
		seen[nseen++] = b;
		nb++;
	}
	if (s->bbits >= 2) {
		int p0 = order[0], p1 = order[1];
		uint64_t flipped = sig ^ ((uint64_t)1 << (63 - p0)) ^ ((uint64_t)1 << (63 - p1));
		uint32_t b = bucket_of(flipped, s->bbits);

		if (!seen_bucket(seen, nseen, b) && nseen < 16)
			seen[nseen++] = b;
	}
	for (i = 0; i < nseen; i++) {
		int primary = 1;
		uint64_t off = 0;
		int hop;

		for (hop = 0; hop < 8; hop++) {
			const struct rag_dir_record *d;
			const struct rag_vec_record *vec;
			uint32_t sslot;

			if (primary) {
				d = &s->dirs[seen[i]];
				vec = &s->vecs[seen[i]];
				off = 0;
			} else {
				if (off + sizeof *d + sizeof *vec > s->size)
					goto out;
				d = (const struct rag_dir_record *)((char *)s->map + off);
				vec = (const struct rag_vec_record *)((char *)d + sizeof *d);
			}
			for (sslot = 0; sslot < d->len && sslot < RAG_SLOTS; sslot++) {
				struct ram_slot slot;

				if (nh >= cap) {
					cap = cap ? cap * 2 : 64;
					hot = realloc(hot, cap * sizeof *hot);
					if (!hot)
						goto out;
				}
				slot.id = (off << 16) | ((uint64_t)seen[i] << 8) | sslot;
				memcpy(slot.bf, vec->v[sslot].bf, sizeof slot.bf);
				slot.cos_file = rag_cosine_bf16(vec->v[sslot].bf, qbf);
				slot.cos_ram = rag_cosine_bf16(slot.bf, qbf);
				hot[nh++] = slot;
			}
			if (!d->overflow)
				break;
			off = d->overflow;
			primary = 0;
		}
	}
	top = (int)nh < RAG_TOP ? (int)nh : RAG_TOP;
	{
		uint8_t *used = calloc(nh ? nh : 1, 1);

		if (!used)
			goto out;
		for (i = 0; i < (uint32_t)top; i++) {
			int best = -1;

			for (j = 0; j < nh; j++) {
				if (used[j])
					continue;
				if (best < 0 || hot[j].cos_file > hot[best].cos_file)
					best = (int)j;
			}
			used[best] = 1;
			from_file[i] = hot[best].id;
		}
		memset(used, 0, nh);
		for (i = 0; i < (uint32_t)top; i++) {
			int best = -1;

			for (j = 0; j < nh; j++) {
				if (used[j])
					continue;
				if (best < 0 || hot[j].cos_ram > hot[best].cos_ram)
					best = (int)j;
			}
			used[best] = 1;
			from_ram[i] = hot[best].id;
		}
		free(used);
	}
	for (i = 0; i < (uint32_t)top; i++) {
		if (from_file[i] != from_ram[i])
			goto out;
		printf("%llu\n", (unsigned long long)from_ram[i]);
	}
	printf("плита RAM %u векторов %zu байт\n", nh, (size_t)nh * sizeof(hot[0].bf));
	printf("список id совпал\n");
	rc = 0;
out:
	free(hot);
	rag_store_close(s);
	return rc;
}

static int stage3(const char *dst)
{
	const uint32_t nslot = 1000000;
	struct rag_plane *planes = NULL;
	uint16_t *bf = NULL;
	uint64_t *sig = NULL;
	uint32_t *bucket = NULL;
	uint32_t *cnt = NULL;
	uint32_t *at = NULL;
	uint32_t *ids = NULL;
	struct rag_dir_record *dirs = NULL;
	struct rag_vec_record *vr = NULL;
	char *blob = NULL;
	size_t blob_n = 0, blob_cap = 0;
	uint32_t bbits, nrec, i, g;
	struct rag_mwc rng;
	FILE *out = NULL;
	int dirfd = -1;
	char name[256];
	int published = 0;
	int rc = 1;

	bbits = (uint32_t)rag_bbits(nslot);
	nrec = 1u << bbits;
	planes = calloc(RAG_NPLANE, sizeof *planes);
	bf = malloc((size_t)nslot * RAG_DIM * sizeof *bf);
	sig = malloc((size_t)nslot * sizeof *sig);
	bucket = malloc((size_t)nslot * sizeof *bucket);
	cnt = calloc(nrec, sizeof *cnt);
	if (!planes || !bf || !sig || !bucket || !cnt)
		goto out;
	rag_planes_draw(planes, 0xA5A5u);
	rag_mwc_seed(&rng, 1u);
	for (i = 0; i < nslot; i++) {
		float v[RAG_DIM];
		uint32_t k;

		for (k = 0; k < RAG_DIM; k++)
			v[k] = ((int16_t)rag_mwc_next(&rng)) * 0x1.0p-15f;
		sig[i] = rag_sign(planes, v);
		for (k = 0; k < RAG_DIM; k++)
			bf[(size_t)i * RAG_DIM + k] = rag_f32_to_bf16(v[k]);
		bucket[i] = bucket_of(sig[i], bbits);
		cnt[bucket[i]]++;
		if ((i + 1) % 200000 == 0) {
			fprintf(stderr, "слот %u\n", i + 1);
			fflush(stderr);
		}
	}
	at = calloc(nrec, sizeof *at);
	ids = malloc((size_t)nslot * sizeof *ids);
	dirs = calloc(nrec, sizeof *dirs);
	vr = calloc(1, sizeof *vr);
	if (!at || !ids || !dirs || !vr)
		goto out;
	{
		uint32_t sum = 0;

		for (g = 0; g < nrec; g++) {
			uint32_t n = cnt[g];

			at[g] = sum;
			sum += n;
			cnt[g] = 0;
		}
	}
	for (i = 0; i < nslot; i++)
		ids[at[bucket[i]] + cnt[bucket[i]]++] = i;

	if (open_out_at(dst, name, sizeof name, &dirfd, &out) != 0)
		goto out;
	{
		uint8_t oh[RAG_HDR];
		uint32_t ver = 1, d = RAG_DIM, np = RAG_NPLANE;
		struct ov_item {
			uint32_t bucket;
			uint32_t at;
			struct rag_dir_record dr;
		} *ovs = NULL;
		uint32_t nov = 0;
		uint64_t base_dirs = RAG_HDR + (uint64_t)RAG_NPLANE * sizeof(*planes);
		uint64_t base_vecs = base_dirs + (uint64_t)nrec * sizeof(struct rag_dir_record);
		uint64_t base_text, ovpos;

		memset(oh, 0, sizeof oh);
		memcpy(oh, "RAG2", 4);
		memcpy(oh + 4, &ver, 4);
		memcpy(oh + 8, &d, 4);
		memcpy(oh + 12, &np, 4);
		memcpy(oh + 16, &nslot, 4);
		memcpy(oh + 20, &bbits, 4);
		if (write_all(out, oh, sizeof oh) != 0 || write_all(out, planes, sizeof(*planes) * RAG_NPLANE) != 0)
			goto out;
		for (g = 0; g < nrec; g++) {
			uint32_t n = cnt[g] > RAG_SLOTS ? RAG_SLOTS : cnt[g];
			uint32_t s;
			uint32_t cursor = n;

			dirs[g].len = n;
			for (s = 0; s < n; s++) {
				uint32_t id = ids[at[g] + s];
				char doc[32], body[16];
				uint32_t off = 0;

				snprintf(doc, sizeof doc, "m/%u", id);
				snprintf(body, sizeof body, "s");
				if (blob_add(&blob, &blob_n, &blob_cap, doc, strlen(doc), &off) != 0 ||
				    blob_add(&blob, &blob_n, &blob_cap, "\n", 1, NULL) != 0 ||
				    blob_add(&blob, &blob_n, &blob_cap, body, strlen(body), NULL) != 0)
					goto out;
				dirs[g].text_off[s] = off;
				dirs[g].text_len[s] = (uint32_t)(strlen(doc) + 1 + strlen(body));
				dirs[g].sig[s] = sig[id];
			}
			while (cursor < cnt[g]) {
				uint32_t take = cnt[g] - cursor;
				struct ov_item *it;
				uint32_t s;

				if (take > RAG_SLOTS)
					take = RAG_SLOTS;
				ovs = realloc(ovs, (nov + 1) * sizeof *ovs);
				if (!ovs)
					goto out;
				it = &ovs[nov];
				memset(it, 0, sizeof *it);
				it->bucket = g;
				it->at = cursor;
				it->dr.len = take;
				for (s = 0; s < take; s++) {
					uint32_t id = ids[at[g] + cursor + s];
					char doc[32], body[16];
					uint32_t off = 0;

					snprintf(doc, sizeof doc, "m/%u", id);
					snprintf(body, sizeof body, "s");
					if (blob_add(&blob, &blob_n, &blob_cap, doc, strlen(doc), &off) != 0 ||
					    blob_add(&blob, &blob_n, &blob_cap, "\n", 1, NULL) != 0 ||
					    blob_add(&blob, &blob_n, &blob_cap, body, strlen(body), NULL) != 0)
						goto out;
					it->dr.text_off[s] = off;
					it->dr.text_len[s] = (uint32_t)(strlen(doc) + 1 + strlen(body));
					it->dr.sig[s] = sig[id];
				}
				cursor += take;
				nov++;
			}
		}
		base_text = base_vecs + (uint64_t)nrec * sizeof(struct rag_vec_record);
		ovpos = base_text + blob_n;
		for (g = 0; g < nrec; g++) {
			uint64_t *link = &dirs[g].overflow;
			uint32_t k;

			for (k = 0; k < nov; k++) {
				if (ovs[k].bucket != g)
					continue;
				*link = ovpos;
				link = &ovs[k].dr.overflow;
				ovpos += sizeof(struct rag_dir_record) + sizeof *vr;
			}
		}
		if (fseek(out, (long)base_dirs, SEEK_SET) != 0 || write_all(out, dirs, nrec * sizeof *dirs) != 0) {
			free(ovs);
			goto out;
		}
		for (g = 0; g < nrec; g++) {
			uint32_t n = dirs[g].len;
			uint32_t s;

			memset(vr, 0, sizeof *vr);
			for (s = 0; s < n; s++) {
				uint32_t id = ids[at[g] + s];

				memcpy(vr->v[s].bf, bf + (size_t)id * RAG_DIM, RAG_DIM * sizeof(uint16_t));
			}
			if (write_all(out, vr, sizeof *vr) != 0) {
				free(ovs);
				goto out;
			}
		}
		if (blob_n && write_all(out, blob, blob_n) != 0) {
			free(ovs);
			goto out;
		}
		for (g = 0; g < nov; g++) {
			uint32_t s;

			if (write_all(out, &ovs[g].dr, sizeof ovs[g].dr) != 0) {
				free(ovs);
				goto out;
			}
			memset(vr, 0, sizeof *vr);
			for (s = 0; s < ovs[g].dr.len; s++) {
				uint32_t id = ids[at[ovs[g].bucket] + ovs[g].at + s];

				memcpy(vr->v[s].bf, bf + (size_t)id * RAG_DIM, RAG_DIM * sizeof(uint16_t));
			}
			if (write_all(out, vr, sizeof *vr) != 0) {
				free(ovs);
				goto out;
			}
		}
		free(ovs);
	}
	if (finish_publish(out, dirfd, name) != 0) {
		out = NULL;
		goto out;
	}
	out = NULL;
	published = 1;
	if (dirfd >= 0) {
		close(dirfd);
		dirfd = -1;
	}
	free(bf);
	bf = NULL;
	{
		rag_store *s = NULL;
		float qv[RAG_DIM];
		uint16_t qbf[RAG_DIM];
		float dist[RAG_NPLANE];
		int order[RAG_NPLANE];
		uint64_t qsig;
		uint32_t seen[16], nseen = 0, nb = 0, bucket, touched = 0;
		struct timespec t0, t1;

		if (rag_store_open(dst, &s) != 0)
			goto out;
		if (embed_query("прямая речь контракт", qv) != 0) {
			rag_store_close(s);
			goto out;
		}
		for (i = 0; i < RAG_DIM; i++)
			qbf[i] = rag_f32_to_bf16(qv[i]);
		qsig = rag_sign(s->planes, qv);
		bucket = bucket_of(qsig, s->bbits);
		for (i = 0; i < s->bbits && i < RAG_NPLANE; i++) {
			double acc = rag_dot_f32(s->planes[i].n, qv, RAG_DIM);

			dist[i] = acc < 0 ? (float)-acc : (float)acc;
			order[i] = (int)i;
		}
		for (i = 0; i < s->bbits; i++) {
			for (g = i + 1; g < s->bbits; g++) {
				if (dist[order[g]] < dist[order[i]]) {
					int t = order[i];

					order[i] = order[g];
					order[g] = t;
				}
			}
		}
		seen[nseen++] = bucket;
		for (i = 0; i < s->bbits && nb < RAG_NFLIP; i++) {
			uint64_t flipped = qsig ^ ((uint64_t)1 << (63 - order[i]));
			uint32_t b = bucket_of(flipped, s->bbits);

			if (seen_bucket(seen, nseen, b) || nseen >= 16)
				continue;
			seen[nseen++] = b;
			nb++;
		}
		clock_gettime(CLOCK_MONOTONIC, &t0);
		for (i = 0; i < nseen; i++) {
			int primary = 1;
			uint64_t off = 0;
			int hop;

			for (hop = 0; hop < 8; hop++) {
				const struct rag_dir_record *d;
				const struct rag_vec_record *vec;
				uint32_t sslot;

				if (primary) {
					d = &s->dirs[seen[i]];
					vec = &s->vecs[seen[i]];
				} else {
					d = (const struct rag_dir_record *)((char *)s->map + off);
					vec = (const struct rag_vec_record *)((char *)d + sizeof *d);
				}
				for (sslot = 0; sslot < d->len && sslot < RAG_SLOTS; sslot++) {
					(void)rag_cosine_bf16(vec->v[sslot].bf, qbf);
					touched++;
				}
				if (!d->overflow)
					break;
				off = d->overflow;
				primary = 0;
			}
		}
		clock_gettime(CLOCK_MONOTONIC, &t1);
		{
			double us = (t1.tv_sec - t0.tv_sec) * 1e6 + (t1.tv_nsec - t0.tv_nsec) / 1e3;

			printf("слотов %u корзин 2^%u\n", nslot, bbits);
			printf("тронуто %u\n", touched);
			printf("косинус %.0f мкс\n", us);
		}
		rag_store_close(s);
		if (touched == 0 || touched >= nslot)
			goto out;
	}
	rc = 0;
out:
	if (out)
		fclose(out);
	if (dirfd >= 0)
		close(dirfd);
	free(planes);
	free(bf);
	free(sig);
	free(bucket);
	free(cnt);
	free(at);
	free(ids);
	free(dirs);
	free(vr);
	free(blob);
	if (rc != 0 && published)
		remove(dst);
	return rc;
}

static unsigned long long disk_read_bytes(void)
{
	FILE *fp = fopen("/proc/self/io", "r");
	char line[128];
	unsigned long long n = 0;

	if (!fp)
		return 0;
	while (fgets(line, sizeof line, fp)) {
		if (sscanf(line, "read_bytes: %llu", &n) == 1)
			break;
	}
	fclose(fp);
	return n;
}

static int stage4(const char *file)
{
	FILE *fp = fopen(file, "rb");
	unsigned char *buf = NULL;
	long sz;
	h128_t dig;
	char hex[33];
	char intent_path[512];
	FILE *intent;
	rag_store *s = NULL;
	unsigned long long before, after;
	int rc = 1;

	if (!fp)
		return 1;
	if (fseek(fp, 0, SEEK_END) != 0 || (sz = ftell(fp)) < 0)
		goto out;
	if (fseek(fp, 0, SEEK_SET) != 0)
		goto out;
	buf = malloc((size_t)sz);
	if (!buf || fread(buf, 1, (size_t)sz, fp) != (size_t)sz)
		goto out;
	h128_fnv1a_fast(buf, (size_t)sz, &dig);
	h128_hex(&dig, hex);
	snprintf(intent_path, sizeof intent_path, "%s.intent", file);
	intent = fopen(intent_path, "a");
	if (!intent)
		goto out;
	fprintf(intent, "%s\n", hex);
	fclose(intent);
	fclose(fp);
	fp = NULL;
	free(buf);
	buf = NULL;
	if (rag_store_open(file, &s) != 0)
		goto out;
	if (rag_store_query(s, "прямая речь контракт") != 0)
		goto out;
	before = disk_read_bytes();
	if (rag_store_query(s, "прямая речь контракт") != 0)
		goto out;
	after = disk_read_bytes();
	fprintf(stderr, "h128 %s\n", hex);
	fprintf(stderr, "read_bytes %llu\n", after - before);
	if (after != before)
		goto out;
	rc = 0;
out:
	if (s)
		rag_store_close(s);
	if (fp)
		fclose(fp);
	free(buf);
	return rc;
}

static float fp8_e4m3_to_f32(uint8_t b)
{
	int sign = b >> 7;
	int exp = (b >> 3) & 15;
	int mant = b & 7;
	float x;

	if (exp == 0)
		x = ldexpf((float)mant / 8.f, -6);
	else if (exp == 15 && mant == 7)
		x = NAN;
	else
		x = ldexpf(1.f + (float)mant / 8.f, exp - 7);
	return sign ? -x : x;
}

/* Страница KV: Key слоя 0, 4 головы по 256, F8_E4M3, как сохраняет llama-server. */
static int kv_centroid(const char *kv, float *cent, uint32_t *ncell)
{
	FILE *fp = fopen(kv, "rb");
	uint32_t magic, ver, ntok, nstream, cell, i, d;
	uint32_t v_trans, n_layer, n_rot_k, n_rot_v, nseq;
	int32_t k_type;
	uint64_t k_row;
	double acc[RAG_DIM];

	if (!fp)
		return -1;
	if (fread(&magic, 4, 1, fp) != 1 || magic != 0x67677371u ||
	    fread(&ver, 4, 1, fp) != 1 || ver != 4 ||
	    fread(&ntok, 4, 1, fp) != 1)
		goto bad;
	if (fseek(fp, (long)ntok * 4, SEEK_CUR) != 0)
		goto bad;
	if (fread(&nstream, 4, 1, fp) != 1 || nstream != 1 ||
	    fread(&cell, 4, 1, fp) != 1 || cell == 0)
		goto bad;
	for (i = 0; i < cell; i++) {
		int32_t pos, x, y, tok;

		if (fread(&pos, 4, 1, fp) != 1 || fread(&nseq, 4, 1, fp) != 1 ||
		    fread(&x, 4, 1, fp) != 1 || fread(&y, 4, 1, fp) != 1 ||
		    fread(&tok, 4, 1, fp) != 1 || nseq != 1)
			goto bad;
		if (fseek(fp, 4, SEEK_CUR) != 0)
			goto bad;
	}
	if (fread(&v_trans, 4, 1, fp) != 1 || fread(&n_layer, 4, 1, fp) != 1 ||
	    fread(&n_rot_k, 4, 1, fp) != 1 || fread(&n_rot_v, 4, 1, fp) != 1)
		goto bad;
	(void)v_trans;
	(void)n_layer;
	(void)n_rot_k;
	(void)n_rot_v;
	if (fread(&k_type, 4, 1, fp) != 1 || k_type != 43 ||
	    fread(&k_row, 8, 1, fp) != 1 || k_row != RAG_DIM)
		goto bad;
	memset(acc, 0, sizeof acc);
	for (i = 0; i < cell; i++) {
		unsigned char row[RAG_DIM];

		if (fread(row, 1, RAG_DIM, fp) != RAG_DIM)
			goto bad;
		for (d = 0; d < RAG_DIM; d++)
			acc[d] += fp8_e4m3_to_f32(row[d]);
	}
	for (d = 0; d < RAG_DIM; d++)
		cent[d] = (float)(acc[d] / (double)cell);
	*ncell = cell;
	fclose(fp);
	return 0;
bad:
	fclose(fp);
	return -1;
}

static int copy_file(const char *src, const char *dst)
{
	FILE *in = fopen(src, "rb");
	FILE *out = fopen(dst, "wb");
	char buf[1 << 16];
	size_t n;

	if (!in || !out) {
		if (in)
			fclose(in);
		if (out)
			fclose(out);
		return -1;
	}
	while ((n = fread(buf, 1, sizeof buf, in)) > 0) {
		if (fwrite(buf, 1, n, out) != n) {
			fclose(in);
			fclose(out);
			return -1;
		}
	}
	fclose(in);
	fclose(out);
	return 0;
}

static int stage5(const char *store, const char *kv)
{
	float cent[RAG_DIM];
	float emb[RAG_DIM];
	uint32_t ncell = 0, bucket, hop, sslot;
	uint64_t sig, sig_emb, off;
	rag_store *s = NULL;
	const char *dst = "/tmp/rag.stage5";
	int found = 0;

	if (kv_centroid(kv, cent, &ncell) != 0)
		return 1;
	if (rag_store_open(store, &s) != 0)
		return 1;
	sig = rag_sign(s->planes, cent);
	rag_store_close(s);
	if (embed_query("страница", emb) != 0)
		return 1;
	if (rag_store_open(store, &s) != 0)
		return 1;
	sig_emb = rag_sign(s->planes, emb);
	rag_store_close(s);
	if (sig == sig_emb)
		return 1;
	if (copy_file(store, dst) != 0)
		return 1;
	if (rag_store_put(dst, "kv/layer0", "page", cent) != 0)
		return 1;
	if (rag_store_open(dst, &s) != 0)
		return 1;
	bucket = bucket_of(sig, s->bbits);
	off = 0;
	for (hop = 0; hop < 8; hop++) {
		const struct rag_dir_record *d;

		if (hop == 0)
			d = &s->dirs[bucket];
		else
			d = (const struct rag_dir_record *)((const char *)s->map + off);
		for (sslot = 0; sslot < d->len; sslot++) {
			if (d->sig[sslot] == sig)
				found = 1;
		}
		if (!d->overflow)
			break;
		off = d->overflow;
	}
	rag_store_close(s);
	if (!found)
		return 1;
	printf("слой 0 головы 4 по 256 ячеек %u\n", ncell);
	printf("подпись %016llx совпала с центроидом\n", (unsigned long long)sig);
	printf("эмбеддинг другая %016llx\n", (unsigned long long)sig_emb);
	return 0;
}

static int stage6(void)
{
	enum { N = 16 };
	float state[N];
	float B[N];
	float C[N];
	float A = -0.5f;
	float dt = 0.f;
	float x = 1.f;
	float y = 0.f;
	int i;

	for (i = 0; i < N; i++) {
		state[i] = 0.1f * (float)i;
		B[i] = 0.01f;
		C[i] = 1.f;
	}
	if (dt <= 20.f)
		dt = logf(1.f + expf(dt));
	{
		float dA = expf(dt * A);
		float x_dt = x * dt;

		for (i = 0; i < N; i++) {
			state[i] = state[i] * dA + B[i] * x_dt;
			y += state[i] * C[i];
		}
	}
	printf("state %d\n", N);
	printf("y %.6f\n", y);
	printf("слотов 0\n");
	return 0;
}

#ifndef RAG_APPLET
int main(int argc, char **argv)
{
	rag_store *s = NULL;
	int rc;
	char *config_file = NULL;
	GOptionEntry entries[] = {
		{ "config", 'c', 0, G_OPTION_ARG_FILENAME, &config_file, "config.json", "FILE" },
		{ NULL }
	};
	GOptionContext *opt = g_option_context_new("- store and search RAG2");
	int i, n = 1;

	g_option_context_add_main_entries(opt, entries, NULL);
	if (!g_option_context_parse(opt, &argc, &argv, NULL)) {
		g_option_context_free(opt);
		return 2;
	}
	g_option_context_free(opt);
	if (config_file && config_file[0]) {
		/* Явный -c уже выбран ключом, читаем его тем же json_value. */
		char *content = NULL;
		size_t length = 0;
		GSList *cfg, *embed, *rerank;

		if (!g_file_get_contents(config_file, &content, &length, NULL)) {
			fprintf(stderr, "нет %s\n", config_file);
			return 1;
		}
		cfg_root = json_value_end(content, content + length, NULL, NULL);
		g_free(content);
		if (!cfg_root)
			return 1;
		cfg = cfg_root->value.list;
		embed = json_get_array(cfg, TAG(embedder));
		rerank = json_get_array(cfg, TAG(reranker));
		embed_host = json_get_string(embed, TAG(host), NULL);
		embed_port = (int)json_get_uint(embed, TAG(port), 0);
		instruct = json_get_string(embed, TAG(instruct), NULL);
		rerank_host = json_get_string(rerank, TAG(host), NULL);
		rerank_port = (int)json_get_uint(rerank, TAG(port), 0);
	}
	for (i = 1; i < argc; i++) {
		if (argv[i][0] == '-') {
			if ((!strcmp(argv[i], "-c") || !strcmp(argv[i], "--config")) && i + 1 < argc)
				i++;
			continue;
		}
		argv[n++] = argv[i];
	}
	argc = n;
	argv[argc] = NULL;

	if (argc == 4 && strcmp(argv[1], "build") == 0)
		return rag_store_build(argv[2], argv[3]);
	if (argc == 4 && (strcmp(argv[1], "query") == 0 || strcmp(argv[1], "find") == 0)) {
		rc = rag_store_open(argv[2], &s);
		if (rc != 0)
			return rc;
		rc = rag_store_query(s, argv[3]);
		rag_store_close(s);
		return rc;
	}
	if (argc == 3 && strcmp(argv[1], "stage1") == 0)
		return stage1(argv[2]);
	if (argc == 4 && strcmp(argv[1], "stage2") == 0)
		return stage2(argv[2], argv[3]);
	if (argc == 3 && strcmp(argv[1], "million") == 0)
		return stage3(argv[2]);
	if (argc == 3 && strcmp(argv[1], "stage4") == 0)
		return stage4(argv[2]);
	if (argc == 4 && strcmp(argv[1], "stage5") == 0)
		return stage5(argv[2], argv[3]);
	if (argc == 2 && strcmp(argv[1], "stage6") == 0)
		return stage6();
	fprintf(stderr, "rag-store [-c config.json] build SRC DST | rag-store find FILE СТРОКА | rag-store stage1 FILE | rag-store stage2 FILE СТРОКА | rag-store million DST | rag-store stage4 FILE | rag-store stage5 STORE page.kv | rag-store stage6\n");
	return 2;
}
#endif
