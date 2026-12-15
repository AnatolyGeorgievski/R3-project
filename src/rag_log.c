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
#include "r3_runtime.h"
#include <stdint.h>
#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include "http_app.h"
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
	if (http_call(resp, &r3_tcp_driver, embed_host, embed_port, "POST", "/embedding",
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

/* Длинный абзац не обрезается: режется по предложению, хвост остаётся следующим куском. */
static void add_span(const char *path, const char *s, int len)
{
	while (len > CHUNK_MAX) {
		int cut = CHUNK_MAX;
		int i;

		for (i = cut; i > cut - 240 && i > 40; i--) {
			char c = s[i - 1];

			if ((c == '.' || c == '!' || c == '?' || c == ';')
			    && (i == len || s[i] == ' ' || s[i] == '\n')) {
				cut = i;
				break;
			}
		}
		add_chunk(path, s, cut);
		if (cut >= len)
			return;
		s += cut;
		len -= cut;
		while (len > 0 && (*s == ' ' || *s == '\n')) {
			s++;
			len--;
		}
	}
	if (len > 0)
		add_chunk(path, s, len);
}

static void chunk_file(const char *path, const char *text)
{
	const char *p = text;
	while (*p) {
		const char *start, *end;
		while (*p == '\n' || *p == '\r')
			p++;
		if (!*p)
			break;
		start = p;
		end = strstr(p, "\n\n");
		if (!end)
			end = p + strlen(p);
		add_span(path, start, (int)(end - start));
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

static int ends_with(const char *name, const char *suf)
{
	size_t n = strlen(name), k = strlen(suf);
	return n >= k && !strcmp(name + n - k, suf);
}

static int doc_name(const char *name)
{
	return ends_with(name, ".md") || ends_with(name, ".txt")
		|| ends_with(name, ".odt") || ends_with(name, ".docx");
}

static void root_split(const char *line, char *logic, size_t nl, char *fs, size_t nf)
{
	const char *sp = strchr(line, ' ');
	if (sp && sp[1] == '/') {
		size_t n = (size_t)(sp - line);
		if (n >= nl)
			n = nl - 1;
		memcpy(logic, line, n);
		logic[n] = 0;
		snprintf(fs, nf, "%s", sp + 1);
	} else {
		logic[0] = 0;
		snprintf(fs, nf, "%s", line);
	}
}

static void stored_name(char *out, size_t n, const char *logic,
			const char *fs_root, const char *full)
{
	const char *rel;
	if (!logic[0]) {
		snprintf(out, n, "%s", full);
		return;
	}
	rel = full + strlen(fs_root);
	if (*rel == '/')
		rel++;
	snprintf(out, n, "%s/%s", logic, rel);
}

static char *read_office(const char *path)
{
	char q[1200], cmd[1400], *raw, *text;
	FILE *fp;
	size_t n = 0, i, w = 0;
	q[w++] = '\'';
	for (i = 0; path[i] && w + 6 < sizeof q; i++) {
		if (path[i] == '\'') {
			memcpy(q + w, "'\\''", 4);
			w += 4;
		} else
			q[w++] = path[i];
	}
	q[w++] = '\'';
	q[w] = 0;
	snprintf(cmd, sizeof cmd, "unzip -p %s word/document.xml 2>/dev/null", q);
	fp = popen(cmd, "r");
	if (!fp)
		return NULL;
	raw = read_all(fp, &n);
	pclose(fp);
	if (!raw)
		return NULL;
	text = malloc(n + 1);
	if (!text) {
		free(raw);
		return NULL;
	}
	w = 0;
	for (i = 0; i < n; i++) {
		if (raw[i] == '<') {
			while (i < n && raw[i] != '>')
				i++;
			if (w && text[w - 1] != ' ')
				text[w++] = ' ';
			continue;
		}
		text[w++] = raw[i];
	}
	text[w] = 0;
	free(raw);
	return text;
}

static void walk(const char *dir, const char *fs_root, const char *logic, int personal);

struct walk_cx {
	const char *dir;
	const char *fs_root;
	const char *logic;
	int personal;
};

static int walk_ent(const dirent_t *de, void *user)
{
	struct walk_cx *cx = user;
	char path[1024];
	char name[1024];
	struct stat st;

	if (de->d_name[0] == '.')
		return 0;
	if (!strcmp(de->d_name, "expert") || !strcmp(de->d_name, "taburet"))
		return 0;
	/* history — сжатый чат. README и *-state.md — не запись дневника. */
	if (cx->personal && (!strcmp(de->d_name, "history")
			    || !strcmp(de->d_name, "README.md")
			    || strstr(de->d_name, "-state.md")))
		return 0;
	if (!cx->personal && !strcmp(de->d_name, "cursor"))
		return 0;
	snprintf(path, sizeof path, "%s/%s", cx->dir, de->d_name);
	if (stat(path, &st) != 0)
		return 0;
	if (S_ISDIR(st.st_mode))
		walk(path, cx->fs_root, cx->logic, cx->personal);
	else if (S_ISREG(st.st_mode) && doc_name(de->d_name) && !skipped(path)) {
		char *text = NULL;
		stored_name(name, sizeof name, cx->logic, cx->fs_root, path);
		if (have_path(name) && st.st_mtime <= since_time)
			return 0;
		rag_build_omit_path(&build, name);
		if (ends_with(de->d_name, ".odt") || ends_with(de->d_name, ".docx"))
			text = read_office(path);
		else {
			FILE *fp = fopen(path, "r");
			size_t n = 0;
			if (fp) {
				text = read_all(fp, &n);
				fclose(fp);
			}
		}
		if (text) {
			chunk_file(name, text);
			free(text);
		}
	}
	return 0;
}

static void walk(const char *dir, const char *fs_root, const char *logic, int personal)
{
	struct walk_cx cx;
	uint8_t page[4096];
	int fd, cursor = 0, next = 0;

	fd = open(dir, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
	if (fd < 0)
		return;
	cx.dir = dir;
	cx.fs_root = fs_root;
	cx.logic = logic;
	cx.personal = personal;
	do {
		int n = dirent_page(fd, page, sizeof page, NULL, 0, walk_ent, &cx, cursor, &next);
		if (n < 0)
			break;
		cursor = next;
	} while (next >= 0);
	close(fd);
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
				char logic[256], fs[768], skip[1032];
				size_t n = 0;
				root_split(roots[r], logic, sizeof logic, fs, sizeof fs);
				while (fs[n] && n + 8 < sizeof skip)
					skip[n] = fs[n], n++;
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
	for (i = 0; i < (size_t)nroots; i++) {
		char logic[256], fs[768];
		root_split(roots[i], logic, sizeof logic, fs, sizeof fs);
		walk(fs, fs, logic, 0);
	}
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
		uint32_t was;
		if (rag_build_load(&build, slab) != 0)
			return 1;
		was = build.count;
		rag_build_keep_dir(&build, dir);
		{
			char hist[512];
			snprintf(hist, sizeof hist, "%s/history", dir);
			rag_build_omit_dir(&build, hist);
		}
		if (build.count != was)
			n_added++;
	} else {
		rag_build_begin(&build, RAG_SIM_DIM);
	}
	walk(dir, dir, "", 1);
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
	int slab = 0;
	int pause = 30;
	const char *only = NULL;
	int i;
	for (i = 1; i < argc; i++) {
		if (!strcmp(argv[i], "--once"))
			once = 1;
		else if (!strcmp(argv[i], "--slab"))
			slab = 1;
		else if (!strcmp(argv[i], "--memory") && i + 1 < argc)
			only = argv[++i];
		else if (!strcmp(argv[i], "--sleep") && i + 1 < argc)
			pause = atoi(argv[++i]);
		else {
			fprintf(stderr, "rag-index [--once] [--slab] [--memory cursor] [--sleep СЕКУНДЫ]\n");
			return 2;
		}
	}
	lucien_var_dir();
	if (slab) {
		if (load_roots() != 0)
			return 1;
		return do_index();
	}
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
