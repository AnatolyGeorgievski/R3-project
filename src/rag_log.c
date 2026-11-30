/* rag-index — утилита. Процесс может крутиться без конца.
 *
 * Я собираю журналы и дописываю в плиту RAGB только файлы новее плиты.
 * Старые вектора не эмбеддю. Изменённый файл снимаю и кладу заново.
 * Я не ищу. Искать — find.
 * Я не открываю log/expert и log/taburet.
 * Память каждого имени — свой файл. Каталоги внутри не смешиваю: ищет log -d.
 * В общую плиту каталог cursor не кладу. Чужие expert и taburet не открываю.
 * Я не пишу в журналы.
 * Тихий проход: ни один журнал не новее плиты, я сплю.
 */
#define _GNU_SOURCE
#include <stdint.h>
#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <math.h>
#include "http_client.h"
#include "lucien_paths.h"
#include "rag_work.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include <sys/wait.h>

#define DIM_MAX 4096
#define TOP_N 8
#define CHUNK_MAX 900
#define MODEL_NAME "Qwen3-Embedding-0.6B-Q8_0"

static char roots[16][1024];
static int nroots;
static const char *db_path = LUCIEN_SLAB;
static const char *embed_host = "127.0.0.1";
static int embed_port = 8081;

static char *read_all(FILE *fp, size_t *n_out)
{
	char *buf = NULL;
	size_t n = 0, cap = 0;
	char tmp[4096];
	size_t k;
	while ((k = fread(tmp, 1, sizeof tmp, fp)) > 0) {
		if (n + k + 1 > cap) {
			cap = cap ? cap * 2 : 8192;
			while (cap < n + k + 1)
				cap *= 2;
			buf = realloc(buf, cap);
			if (!buf)
				return NULL;
		}
		memcpy(buf + n, tmp, k);
		n += k;
	}
	if (buf)
		buf[n] = 0;
	if (n_out)
		*n_out = n;
	return buf;
}

/* Берёт первый внутренний массив чисел после слова embedding. */
static int parse_vec(const char *json, float *v, int cap, int *dim)
{
	const char *p = strstr(json, "\"embedding\"");
	const char *a, *b;
	int n = 0;
	if (!p)
		return -1;
	a = strchr(p, '[');
	if (!a)
		return -1;
	if (a[1] == '[')
		a++;
	b = a + 1;
	while (*b && *b != ']') {
		char *end = NULL;
		float x;
		while (*b && (*b == ',' || *b == ' ' || *b == '\n' || *b == '\r' || *b == '\t'))
			b++;
		if (*b == ']')
			break;
		x = strtof(b, &end);
		if (end == b)
			return -1;
		if (n >= cap)
			return -1;
		v[n++] = x;
		b = end;
	}
	*dim = n;
	return n > 0 ? 0 : -1;
}

/* text и v не NULL. Тело запроса — GString нити. */
static int embed(const char *text, float *v, int *dim)
{
	GString *body = http_session_body();
	GString *resp = http_session_resp();
	const char *payload;

	g_string_append(body, "{\"content\": \"");
	json_escape_append(body, text, strlen(text));
	g_string_append(body, "\"}");
	if (http_post(resp, embed_host, embed_port, "/embedding",
		      "application/json", body->str, body->len) != 0)
		return -1;
	payload = http_body(resp);
	return payload ? parse_vec(payload, v, DIM_MAX, dim) : -1;
}

static struct rag_build build;
static int n_added, dim_db;
static time_t since_time;

static int push_rec(const char *path, const char *text, const float *v, int dim)
{
	if (dim != RAG_SIM_DIM)
		return -1;
	rag_build_add(&build, path, text, v);
	n_added++;
	return 0;
}

static int skipped(const char *path)
{
	return strstr(path, "/expert/") || strstr(path, "/taburet/");
}

static void add_chunk(const char *path, const char *s, int len)
{
	float v[DIM_MAX];
	int dim = 0;
	char *text;
	while (len > 0 && isspace((unsigned char)s[0])) {
		s++;
		len--;
	}
	while (len > 0 && isspace((unsigned char)s[len - 1]))
		len--;
	if (len < 40)
		return;
	if (len > CHUNK_MAX)
		len = CHUNK_MAX;
	text = strndup(s, (size_t)len);
	if (!text)
		return;
	if (embed(text, v, &dim) != 0) {
		fprintf(stderr, "embed fail %s\n", path);
		free(text);
		return;
	}
	if (dim_db == 0)
		dim_db = dim;
	if (dim != dim_db) {
		fprintf(stderr, "dim %d != %d\n", dim, dim_db);
		free(text);
		return;
	}
	push_rec(path, text, v, dim);
	free(text);
	if (n_added % 25 == 0)
		fprintf(stderr, "добавлено %d\n", n_added);
}

static void chunk_file(const char *path, const char *text)
{
	const char *p = text;
	int parts = 0;
	while (*p && parts < 8) {
		const char *start, *end;
		while (*p == '\n' || *p == '\r')
			p++;
		if (!*p)
			break;
		start = p;
		end = strstr(p, "\n\n");
		if (!end)
			end = p + strlen(p);
		add_chunk(path, start, (int)(end - start));
		parts++;
		p = end;
	}
}

static int have_path(const char *path)
{
	const uint32_t *off;
	uint32_t i, k;
	if (!build.count || !build.names || !build.offs)
		return 0;
	k = (uint32_t)strlen(path);
	off = (const uint32_t *)build.offs->str;
	for (i = 0; i < build.count; i++) {
		const char *rec = build.names->str + off[i];
		if (strncmp(rec, path, k) == 0 && rec[k] == '\n')
			return 1;
	}
	return 0;
}

static void walk(const char *dir, int personal)
{
	DIR *dp = opendir(dir);
	struct dirent *de;
	if (!dp)
		return;
	while ((de = readdir(dp))) {
		char path[1024];
		struct stat st;
		if (de->d_name[0] == '.')
			continue;
		if (!strcmp(de->d_name, "expert") || !strcmp(de->d_name, "taburet"))
			continue;
		if (!personal && !strcmp(de->d_name, "cursor"))
			continue;
		snprintf(path, sizeof path, "%s/%s", dir, de->d_name);
		if (stat(path, &st) != 0)
			continue;
		if (S_ISDIR(st.st_mode))
			walk(path, personal);
		else if (S_ISREG(st.st_mode) && strstr(de->d_name, ".md") && !skipped(path)) {
			FILE *fp;
			size_t n = 0;
			char *text;
			if (have_path(path) && st.st_mtime <= since_time)
				continue;
			rag_build_omit_path(&build, path);
			fp = fopen(path, "r");
			if (!fp)
				continue;
			text = read_all(fp, &n);
			fclose(fp);
			if (text) {
				chunk_file(path, text);
				free(text);
			}
		}
	}
	closedir(dp);
}


static int load_lines(const char *file, char storage[][1024], int cap)
{
	FILE *fp = fopen(file, "r");
	char line[1024];
	int n = 0;
	if (!fp)
		return -1;
	while (n < cap && fgets(line, sizeof line, fp)) {
		char *s = line;
		char *e;
		while (*s == ' ' || *s == '\t')
			s++;
		if (*s == '#' || *s == '\n' || *s == 0)
			continue;
		e = s + strlen(s);
		while (e > s && (e[-1] == '\n' || e[-1] == '\r' || e[-1] == ' ' || e[-1] == '\t'))
			*--e = 0;
		snprintf(storage[n], sizeof storage[0], "%s", s);
		n++;
	}
	fclose(fp);
	return n;
}

static int load_roots(void)
{
	nroots = load_lines(LUCIEN_INDEX, roots, 16);
	if (nroots < 0) {
		fprintf(stderr, "нет %s\n", LUCIEN_INDEX);
		nroots = 0;
		return -1;
	}
	return 0;
}

static int do_index(void)
{
	struct stat st;
	size_t i;

	since_time = 0;
	n_added = 0;
	dim_db = RAG_SIM_DIM;
	if (stat(db_path, &st) == 0) {
		since_time = st.st_mtime;
		if (rag_build_load(&build, db_path) != 0)
			return 1;
		{
			uint32_t was = build.count;
			int r;
			char mems[16][1024];
			int nm = load_lines(LUCIEN_MEMORY_CONF, mems, 16);
			for (r = 0; r < nroots; r++) {
				char skip[1032];
				size_t n = 0;
				const char *s = roots[r];
				while (s[n] && n + 8 < sizeof skip)
					skip[n] = s[n], n++;
				memcpy(skip + n, "/cursor", 8);
				rag_build_omit_dir(&build, skip);
			}
			for (r = 0; r < nm; r++) {
				char *sp = strchr(mems[r], ' ');
				if (sp && sp[1])
					rag_build_omit_dir(&build, sp + 1);
			}
			if (build.count != was)
				n_added++;
		}
	} else {
		rag_build_begin(&build, RAG_SIM_DIM);
	}
	for (i = 0; i < (size_t)nroots; i++)
		walk(roots[i], 0);
	if (n_added == 0) {
		fprintf(stderr, "тихо, записей %u\n", build.count);
		rag_build_end(&build);
		return 0;
	}
	if (rag_build_write(&build, db_path) != 0) {
		rag_build_end(&build);
		fprintf(stderr, "index failed, added %d\n", n_added);
		return 1;
	}
	fprintf(stderr, "добавлено %d, всего %u, %s\n", n_added, build.count, db_path);
	rag_build_end(&build);
	return 0;
}


static int index_memory(const char *name, const char *dir)
{
	char slab[256];
	struct stat st;

	snprintf(slab, sizeof slab, LUCIEN_MEMORY, name);
	since_time = 0;
	n_added = 0;
	dim_db = RAG_SIM_DIM;
	if (stat(slab, &st) == 0) {
		since_time = st.st_mtime;
		if (rag_build_load(&build, slab) != 0)
			return 1;
	} else {
		rag_build_begin(&build, RAG_SIM_DIM);
	}
	walk(dir, 1);
	if (n_added == 0) {
		fprintf(stderr, "память %s тихо, записей %u\n", name, build.count);
		rag_build_end(&build);
		return 0;
	}
	if (rag_build_write(&build, slab) != 0) {
		rag_build_end(&build);
		return 1;
	}
	fprintf(stderr, "память %s добавлено %d, всего %u\n", name, n_added, build.count);
	rag_build_end(&build);
	return 0;
}

static int one_pass(void)
{
	char mems[16][1024];
	int i, n;
	if (load_roots() != 0)
		return 1;
	if (do_index() != 0)
		return 1;
	n = load_lines(LUCIEN_MEMORY_CONF, mems, 16);
	if (n < 0) {
		fprintf(stderr, "нет %s\n", LUCIEN_MEMORY_CONF);
		return 1;
	}
	for (i = 0; i < n; i++) {
		char *sp = strchr(mems[i], ' ');
		if (!sp || !sp[1])
			continue;
		*sp = 0;
		if (!strcmp(mems[i], "expert") || !strcmp(mems[i], "taburet"))
			continue;
		if (index_memory(mems[i], sp + 1) != 0)
			return 1;
	}
	return 0;
}

int main(int argc, char **argv)
{
	lucien_var_dir();
	int once = 0;
	int pause = 30;
	const char *only = NULL;
	int i;
	for (i = 1; i < argc; i++) {
		if (!strcmp(argv[i], "--once"))
			once = 1;
		else if (!strcmp(argv[i], "--memory") && i + 1 < argc)
			only = argv[++i];
		else if (!strcmp(argv[i], "--sleep") && i + 1 < argc)
			pause = atoi(argv[++i]);
		else {
			fprintf(stderr, "rag-index [--once] [--memory cursor] [--sleep СЕКУНДЫ]\n");
			return 2;
		}
	}
	lucien_var_dir();
	if (only) {
		char mems[16][1024];
		int n = load_lines(LUCIEN_MEMORY_CONF, mems, 16);
		int k;
		if (n < 0) {
			fprintf(stderr, "нет %s\n", LUCIEN_MEMORY_CONF);
			return 1;
		}
		for (k = 0; k < n; k++) {
			char *sp = strchr(mems[k], ' ');
			if (!sp || !sp[1])
				continue;
			*sp = 0;
			if (!strcmp(mems[k], only))
				return index_memory(only, sp + 1);
		}
		fprintf(stderr, "нет имени %s в %s\n", only, LUCIEN_MEMORY_CONF);
		return 2;
	}
	for (;;) {
		if (one_pass() != 0)
			return 1;
		if (once)
			return 0;
		sleep((unsigned)pause);
	}
}
