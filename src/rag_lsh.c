/* RAG. Сначала проекция на 64 плоскости, потом корзина, потом короткий список.
 *
 * Я читаю базу векторов rag.log.db.
 * Я строю подпись: бит i — знак v · n_i. Старшие 16 бит — корзина.
 * Я кладу id в страницу степени двойки.
 * Запрос идёт на :8081 с инструкцией, затем в свою корзину и 16 соседей.
 * Короткий список отдаю на :8082.
 * Готово: я печатаю, лежит ли лучший полный сосед в отобранных корзинах, и восемь строк.
 */
#include "lucien_paths.h"
#include "rag_pages.h"

#include <math.h>
#include "http_app.h"
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define DIM 1024
#define NPLANE 64
#define BBITS 16
#define TOP 8

static const char *db_path = LUCIEN_LSH;

typedef struct {
	char *path;
	char *text;
	uint16_t *bf;
	uint64_t sig;
} row_t;

static row_t *rows;
static int nrows;
static float plane[NPLANE][DIM];

static uint16_t f32_to_bf16(float x)
{
	uint32_t u, lsb, round;
	memcpy(&u, &x, 4);
	lsb = (u >> 16) & 1u;
	round = 0x7fffu + lsb;
	return (uint16_t)((u + round) >> 16);
}

static float bf16_to_f32(uint16_t h)
{
	uint32_t u = (uint32_t)h << 16;
	float x;
	memcpy(&x, &u, 4);
	return x;
}

static uint32_t rng(uint32_t *s)
{
	uint32_t x = *s;
	x ^= x << 13;
	x ^= x >> 17;
	x ^= x << 5;
	*s = x;
	return x;
}

static void make_planes(void)
{
	uint32_t st = 0xA5A5u;
	int i, j;
	for (i = 0; i < NPLANE; i++) {
		double n2 = 0;
		for (j = 0; j < DIM; j++) {
			float g = ((int)(rng(&st) & 65535) - 32768) / 32768.f;
			plane[i][j] = g;
			n2 += (double)g * g;
		}
		n2 = sqrt(n2);
		for (j = 0; j < DIM; j++)
			plane[i][j] = (float)(plane[i][j] / n2);
	}
}

static float dot_bf(const uint16_t *b, const float *p)
{
	double s = 0;
	int i;
	for (i = 0; i < DIM; i++)
		s += (double)bf16_to_f32(b[i]) * p[i];
	return (float)s;
}

static uint64_t signature(const uint16_t *b, float *abs16)
{
	uint64_t sig = 0;
	int i;
	for (i = 0; i < NPLANE; i++) {
		float d = dot_bf(b, plane[i]);
		if (d >= 0.f)
			sig |= 1ull << (63 - i);
		if (i < BBITS && abs16)
			abs16[i] = fabsf(d);
	}
	return sig;
}

static uint64_t signature_f(const float *v, float *abs16)
{
	uint64_t sig = 0;
	int i, j;
	for (i = 0; i < NPLANE; i++) {
		double s = 0;
		for (j = 0; j < DIM; j++)
			s += (double)v[j] * plane[i][j];
		if (s >= 0)
			sig |= 1ull << (63 - i);
		if (i < BBITS && abs16)
			abs16[i] = fabsf((float)s);
	}
	return sig;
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
	while (*b && *b != ']' && n < DIM) {
		char *end = NULL;
		while (*b == ',' || *b == ' ' || *b == '\n' || *b == '\r')
			b++;
		if (*b == ']')
			break;
		v[n++] = strtof(b, &end);
		if (end == b)
			return -1;
		b = end;
	}
	return n == DIM ? 0 : -1;
}

/* q и v не NULL. */
static int embed_query(const char *q, float *v)
{
	GString *body = http_session_body();
	GString *resp = http_session_resp();
	const char *payload;
	char prompted[4096];

	snprintf(prompted, sizeof prompted,
		"Instruct: Given a query, retrieve relevant passages from the project logs that answer the query\nQuery: %s",
		q);
	g_string_append(body, "{\"content\":\"");
	json_escape_append(body, prompted, strlen(prompted));
	g_string_append(body, "\"}");
	if (http_call(resp, &r3_tcp_driver, "127.0.0.1", 8081, "POST", "/embedding",
		      "application/json", body->str, body->len) != 0)
		return -1;
	payload = http_body(resp);
	return payload ? parse_vec(payload, v) : -1;
}

static int rerank(const char *q, int *cand, int n, float *scores)
{
	GString *body = http_session_body();
	GString *resp;
	const char *p;
	int i;

	g_string_append(body, "{\"query\":\"");
	json_escape_append(body, q, strlen(q));
	g_string_append(body, "\",\"documents\":[");
	for (i = 0; i < n; i++) {
		if (i)
			g_string_append_c(body, ',');
		g_string_append_c(body, '"');
		json_escape_append(body, rows[cand[i]].text, strlen(rows[cand[i]].text));
		g_string_append_c(body, '"');
	}
	g_string_append(body, "]}");
	resp = http_session_resp();
	if (http_call(resp, &r3_tcp_driver, "127.0.0.1", 8082, "POST", "/v1/rerank",
		      "application/json", body->str, body->len) != 0)
		return -1;
	p = http_body(resp);
	if (!p)
		return -1;
	for (i = 0; i < n; i++)
		scores[i] = -1.f;
	p = strstr(p, "\"results\"");
	while (p && (p = strstr(p, "\"index\""))) {
		int idx;
		float sc;
		const char *ip = strchr(p, ':');
		const char *sp = strstr(p, "\"relevance_score\"");
		if (!ip)
			break;
		idx = atoi(ip + 1);
		sc = 0;
		if (sp) {
			const char *c = strchr(sp, ':');
			if (c)
				sc = strtof(c + 1, NULL);
		}
		if (idx >= 0 && idx < n)
			scores[idx] = sc;
		p = ip + 1;
	}
	return 0;
}

static int load_db(void)
{
	FILE *fp = fopen(db_path, "rb");
	char magic[4];
	uint32_t ver, d, c, i;
	if (!fp)
		return -1;
	fread(magic, 1, 4, fp);
	if (memcmp(magic, "RAG1", 4) != 0) {
		fclose(fp);
		return -1;
	}
	fread(&ver, 4, 1, fp);
	fread(&d, 4, 1, fp);
	fread(&c, 4, 1, fp);
	fseek(fp, 64, SEEK_CUR);
	if (d != DIM)
		return -1;
	rows = calloc(c, sizeof *rows);
	nrows = (int)c;
	for (i = 0; i < c; i++) {
		uint32_t lp, lt, j;
		float *tmp;
		fread(&lp, 4, 1, fp);
		rows[i].path = malloc(lp + 1);
		fread(rows[i].path, 1, lp, fp);
		rows[i].path[lp] = 0;
		fread(&lt, 4, 1, fp);
		rows[i].text = malloc(lt + 1);
		fread(rows[i].text, 1, lt, fp);
		rows[i].text[lt] = 0;
		tmp = malloc(DIM * sizeof(float));
		fread(tmp, sizeof(float), DIM, fp);
		rows[i].bf = malloc(DIM * sizeof(uint16_t));
		for (j = 0; j < DIM; j++)
			rows[i].bf[j] = f32_to_bf16(tmp[j]);
		free(tmp);
	}
	fclose(fp);
	return 0;
}

static int seen_has(const int *seen, int n, int id)
{
	int i;
	for (i = 0; i < n; i++)
		if (seen[i] == id)
			return 1;
	return 0;
}

static void add_bucket(rag_store *s, uint32_t b, int *seen, int *n)
{
	uint32_t len = rag_page_len(s, b), i;
	for (i = 0; i < len; i++) {
		int id = (int)rag_page_id(s, b, i);
		if (*n < 4096 && !seen_has(seen, *n, id))
			seen[(*n)++] = id;
	}
}

int main(int argc, char **argv)
{
	lucien_var_dir();
	rag_store *store = NULL;
	float qv[DIM], abs16[BBITS], rs[TOP];
	int order[BBITS];
	int *cand;
	int nc = 0, i, k, best = 0, bbits = 1;
	uint64_t qsig;
	char query[2048];
	if (argc < 2) {
		fprintf(stderr, "Ты даёшь слова: rag-lsh слова\n");
		return 1;
	}
	query[0] = 0;
	for (i = 1; i < argc; i++) {
		if (query[0])
			strncat(query, " ", sizeof query - strlen(query) - 1);
		strncat(query, argv[i], sizeof query - strlen(query) - 1);
	}
	if (load_db() != 0) {
		fprintf(stderr, "нет базы %s\n", db_path);
		return 1;
	}
	make_planes();
	if (rag_store_open(&store) != 0)
		return 1;
	while ((1 << bbits) < nrows / 16 && bbits < BBITS)
		bbits++;
	for (i = 0; i < nrows; i++) {
		rows[i].sig = signature(rows[i].bf, NULL);
		if (rag_page_put(store, (uint32_t)(rows[i].sig >> (64 - bbits)), (uint32_t)i) != 0)
			return 1;
	}
	if (embed_query(query, qv) != 0) {
		fprintf(stderr, "эмбеддер :8081 молчит\n");
		return 1;
	}
	qsig = signature_f(qv, abs16);
	for (i = 0; i < bbits; i++)
		order[i] = i;
	for (i = 0; i < bbits; i++) {
		int m = i;
		for (k = i + 1; k < bbits; k++)
			if (abs16[order[k]] < abs16[order[m]])
				m = k;
		k = order[i];
		order[i] = order[m];
		order[m] = k;
	}
	cand = calloc(4096, sizeof(int));
	add_bucket(store, (uint32_t)(qsig >> (64 - bbits)), cand, &nc);
	for (i = 0; i < bbits; i++) {
		uint64_t flipped = qsig ^ (1ull << (63 - order[i]));
		add_bucket(store, (uint32_t)(flipped >> (64 - bbits)), cand, &nc);
	}
	for (i = 0; i < bbits; i++) {
		for (k = i + 1; k < bbits; k++) {
			uint64_t flipped = qsig ^ (1ull << (63 - order[i])) ^ (1ull << (63 - order[k]));
			add_bucket(store, (uint32_t)(flipped >> (64 - bbits)), cand, &nc);
		}
	}
	{
		float bests = -2.f;
		for (i = 0; i < nrows; i++) {
			float s = dot_bf(rows[i].bf, qv);
			if (s > bests) {
				bests = s;
				best = i;
			}
		}
	}
	printf("записей %d корзин 2^%d кандидатов %d полный сосед в корзинах: %s\n",
		nrows, bbits, nc, seen_has(cand, nc, best) ? "да" : "нет");
	printf("полный сосед %.4f %s\n", dot_bf(rows[best].bf, qv), rows[best].path);
	{
		float cs[4096];
		int nkeep = nc < TOP ? nc : TOP;
		int a, b;
		for (a = 0; a < nc; a++)
			cs[a] = dot_bf(rows[cand[a]].bf, qv);
		for (a = 0; a < nkeep; a++) {
			int m = a;
			for (b = a + 1; b < nc; b++)
				if (cs[b] > cs[m])
					m = b;
			if (m != a) {
				float ts = cs[a];
				int ti = cand[a];
				cs[a] = cs[m];
				cand[a] = cand[m];
				cs[m] = ts;
				cand[m] = ti;
			}
		}
		nc = nkeep;
	}
	if (rerank(query, cand, nc, rs) != 0) {
		for (i = 0; i < nc; i++)
			rs[i] = dot_bf(rows[cand[i]].bf, qv);
	}
	for (k = 0; k < nc; k++) {
		int m = k;
		for (i = k + 1; i < nc; i++)
			if (rs[i] > rs[m])
				m = i;
		if (m != k) {
			float ts = rs[k];
			int ti = cand[k];
			rs[k] = rs[m];
			cand[k] = cand[m];
			rs[m] = ts;
			cand[m] = ti;
		}
		printf("%.4f %s\n  %.80s\n", rs[k], rows[cand[k]].path, rows[cand[k]].text);
	}
	return 0;
}
