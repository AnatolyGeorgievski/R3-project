/* Концепция.
 * Люсьен называет каталог, не файл. Этот прогон обходит одно дерево и считает BM25
 * по именам. Каталог — узел. Имена файлов внутри добавляют словам этого каталога
 * частоту и сами в выдачу не входят. Содержимое файлов не читается.
 * Граница слова: из GD32E10X берутся gd32e10x и gd32. Это строка прогона, не полотенце.
 *
 * Контракт.
 * Узел печатается только если это каталог.
 * Счёт — bm25_term из bm25.c. Пустая полка даёт ноль строк.
 * Корень, . и .svn не являются отдельными томами запроса: .svn пропускается.
 *
 * Применение.
 * В сборку project не входит: это прогон шага 1.
 * Апплет lucien читает уже записанную полку.
 *
 * В памяти каталог — GNode из glib.h R3-lib: parent и children.
 * Сборка, из каталога R3-net:
 *   gcc -std=c11 -O2 -Wall -Wextra -I../R3-lib/src \
 *     src/horizon_walk.c src/bm25.c ../R3-lib/libr3_x86_64.a -lm -o /tmp/horizon-walk
 *   /tmp/horizon-walk КОРЕНЬ GD32
 *
 * Тест.
 * Корень — установленная копия geolab/miner.
 * Первая строка содержит firmware/hal/GD32 и не кончается на .h.
 * На копии geolab/miner это firmware/hal/GD32F4XX со счётом 1.342.
 * Счёт в выдаче округлён до трёх знаков.
 */
#define _GNU_SOURCE
#include "r3_runtime.h"
#include "bm25.h"
#include <glib.h>

#include <ctype.h>
#include <fcntl.h>
#include <stdio.h>
#include <unistd.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#define MAX_NODES 250000
#define MAX_TERMS 120000
#define MAX_POST  2000000
#define TOP_K 12	//!< количество результатов для вывода

/* Данные каталога. Связь с родителем и детьми — поля GNode, не этот struct. */
struct vol {
	GQuark name;  //!< имя каталога, кварк. Путь собирается по parent и не хранится.
	int dl;       //!< длина тома: токены имени каталога и имён файлов внутри.
	double score; //!< счёт запроса, сумма bm25_term.
};

struct post {
	GNode *node;
	int freq;
	int next;
};

struct term {
	GQuark q;
	int npost;
	int head;
};

static int nnodes = 0;
static GNode *shelf = NULL;
static struct term terms[MAX_TERMS] = {{0}};
static int nterms = 0;
static struct post posts[MAX_POST] = {{0}};
static int nposts = 0;
static int bucket[262144] = {0};

static int term_find(GQuark q, unsigned *slot)
{
	unsigned i, mask = 262144 - 1;
	const char *s = g_quark_to_string(q);

	for (i = g_str_hash(s) & mask; bucket[i]; i = (i + 1) & mask) {
		if (terms[bucket[i] - 1].q == q) {
			if (slot)
				*slot = i;
			return bucket[i] - 1;
		}
	}
	if (slot)
		*slot = i;
	return -1;
}

static int term_id(GQuark q)
{
	unsigned slot;
	int id = term_find(q, &slot);

	if (id >= 0)
		return id;
	if (nterms >= MAX_TERMS)
		return -1;
	terms[nterms].q = q;
	terms[nterms].npost = 0;
	terms[nterms].head = -1;
	bucket[slot] = nterms + 1;
	return nterms++;
}

struct bag {
	int id;
	int freq;
};

static void emit_span(struct bag *bag, int *nbag, const char *s, int a, int b)
{
	char tmp[128];
	int i, id;
	if (b - a < 2 || b - a >= (int)sizeof tmp)
		return;
	for (i = 0; i < b - a; i++)
		tmp[i] = (char)g_ascii_tolower(s[a + i]);
	tmp[b - a] = 0;
	id = term_id(g_quark_from_string(tmp));
	if (id < 0)
		return;
	for (i = 0; i < *nbag; i++) {
		if (bag[i].id == id) {
			bag[i].freq++;
			return;
		}
	}
	if (*nbag < 64) {
		bag[*nbag].id = id;
		bag[*nbag].freq = 1;
		(*nbag)++;
	}
}

/* Имя → слова в мешок. GD32E10X даёт целое gd32e10x и кусок gd32. */
static void tokens_of(const char *name, struct bag *bag, int *nbag)
{
	int i, start, len;
	len = (int)strlen(name);
	i = 0;
	while (i < len) {
		while (i < len && !g_ascii_isalnum(name[i]))
			i++;
		start = i;
		while (i < len && g_ascii_isalnum(name[i]))
			i++;
		if (i == start)
			break;
		emit_span(bag, nbag, name, start, i);
		{
			int k = start;
			while (k < i) {
				int a = k, c;
				while (k < i && g_ascii_isalpha(name[k]))
					k++;
				c = k;
				while (k < i && g_ascii_isdigit(name[k]))
					k++;
				if (c > a && k > c)
					emit_span(bag, nbag, name, a, k);
				else if (k == a)
					k++;
			}
		}
	}
}

/* Частота слова в уже созданном каталоге. Второй раз то же слово сливается. */
static int add_freq(GNode *node, int tid, int freq)
{
	struct vol *v = node->data;
	int k;
	if (tid < 0)
		return 0;
	for (k = terms[tid].head; k >= 0; k = posts[k].next) {
		if (posts[k].node == node) {
			posts[k].freq += freq;
			v->dl += freq;
			return 0;
		}
	}
	if (nposts >= MAX_POST)
		return -1;
	posts[nposts].node = node;
	posts[nposts].freq = freq;
	posts[nposts].next = terms[tid].head;
	terms[tid].head = nposts;
	nposts++;
	terms[tid].npost++;
	v->dl += freq;
	return 0;
}

static int add_name(GNode *node, const char *name)
{
	struct bag bag[64];
	int nbag = 0, i;
	tokens_of(name, bag, &nbag);
	for (i = 0; i < nbag; i++) {
		if (add_freq(node, bag[i].id, bag[i].freq) != 0)
			return -1;
	}
	return 0;
}

static GNode *new_dir(GNode *parent, const char *path)
{
	struct vol *v;
	GNode *n;
	const char *base;
	if (nnodes >= MAX_NODES)
		return NULL;
	v = g_slice_new0(struct vol);
	n = g_node_new(v);
	if (parent)
		g_node_append(parent, n);
	else
		shelf = n;
	base = strrchr(path, '/');
	base = base ? base + 1 : path;
	v->name = g_quark_from_string(base);
	if (add_name(n, base) != 0)
		return NULL;
	nnodes++;
	return n;
}

static int walk(GNode *parent, const char *dir);

struct walk_ctx {
	GNode *id;
	const char *dir;
	int err;
};
/**
 * @brief Обработка одного элемента каталога.
 * @param de Элемент каталога.
 * @param user_data Указатель на структуру данных.
 * @return 0 в случае успеха, -1 в случае ошибки.
 */
static int walk_ent(const dirent_t *de, void *user_data)
{
	struct walk_ctx *ctx = user_data;
	char path[512];
	struct stat st;
/* Пропуск скрытых файлов и каталогов (.svn) -- обобщить на другие скрытые файлы и каталоги */
	if (de->d_name[0] == '.' && strcmp(de->d_name, ".svn") == 0)
		return 0;
	snprintf(path, sizeof path, "%s/%s", ctx->dir, de->d_name);
	if (lstat(path, &st) != 0)
		return 0;
	if (S_ISLNK(st.st_mode))
		return 0;
	if (S_ISDIR(st.st_mode)) {
		if (walk(ctx->id, path) != 0) {
			ctx->err = -1;
			return 1;
		}
	} else if (add_name(ctx->id, de->d_name) != 0) {
		ctx->err = -1;
		return 1;
	}
	return 0;
}
/**
 * @brief Обход каталога и добавление узлов в структуру данных.
 * @param parent Родительский узел.
 * @param dir Каталог для обхода.
 * @return 0 в случае успеха, -1 в случае ошибки.
 */
static int walk(GNode *parent, const char *dir)
{
	struct walk_ctx ctx;
	uint8_t page[4096];
	GNode *id;
	int fd, cursor = 0, next = 0;

	id = new_dir(parent, dir);
	if (!id)
		return -1;
	fd = open(dir, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
	if (fd < 0)
		return -1;
	ctx.id = id;
	ctx.dir = dir;
	ctx.err = 0;
	do {
		int n = dirent_page(fd, page, sizeof page, NULL, 0, walk_ent, &ctx, cursor, &next);
		if (n < 0 || ctx.err) {
			close(fd);
			return -1;
		}
		cursor = next;
	} while (next >= 0);
	close(fd);
	return 0;
}

struct hit {
	double score;
	GNode *node;
};

static int hit_cmp(const void *a, const void *b) {
	double d = ((const struct hit *)b)->score - ((const struct hit *)a)->score;
	return d < 0 ? -1 : d > 0 ? 1 : 0;
}

typedef void (*node_fn)(GNode *node, void *user);

static void _node_foreach(GNode *node, node_fn cb, void *user) {
	cb(node, user);
	for (GNode *child = node->children; child; child = child->next)
		_node_foreach(child, cb, user);
}

static void add_dl(GNode *node, void *user_data) {
	double *sum = (double *)user_data;
	*sum += ((struct vol *)node->data)->dl;
}

struct hit_fill {
	struct hit *hits;
	int n;
};

static void take_hit(GNode *node, void *user_data) {
	struct hit_fill *f = (struct hit_fill *)user_data;
	struct vol *v = node->data;

	f->hits[f->n].score = v->score;
	f->hits[f->n].node = node;
	f->n++;
}

int main(int argc, char **argv)
{
	struct bm25 s;
	struct hit *hits;
	double sum_dl = 0, avg, idf;
	char word[128];
	int i, nshow, wi;
	if (argc != 3) {
		fprintf(stderr, "horizon-walk КОРЕНЬ СЛОВО\n");
		return 2;
	}
	const char *root  = argv[1];
	const char *query = argv[2];
	memset(bucket, 0, sizeof bucket);
	if (walk(NULL, root) != 0) {
		fprintf(stderr, "обход не кончился: узлов %d\n", nnodes);
		return 1;
	}
	if (!shelf)
		return 0;
	_node_foreach(shelf, add_dl, &sum_dl);
	avg = bm25_avgdl(sum_dl, (unsigned long)nnodes);
	bm25_default(&s);
	hits = calloc((size_t)nnodes, sizeof *hits);
	if (!hits)
		return 1;
	wi = 0;
	while (query[wi]) {
		int a, tid, k;
		while (query[wi] && !g_ascii_isalnum(query[wi]))
			wi++;
		a = wi;
		while (query[wi] && g_ascii_isalnum(query[wi]))
			wi++;
		if (wi == a)
			break;
		if (wi - a >= (int)sizeof word)
			continue;
		for (k = 0; k < wi - a; k++)
			word[k] = (char)g_ascii_tolower(query[a + k]);
		word[wi - a] = 0;
		tid = term_find(g_quark_from_string(word), NULL);
		if (tid < 0)
			continue;
		idf = bm25_idf((unsigned long)terms[tid].npost, (unsigned long)nnodes);
		for (k = terms[tid].head; k >= 0; k = posts[k].next) {
			struct vol *v = posts[k].node->data;
			v->score +=	bm25_term(&s, posts[k].freq, v->dl, avg, idf, 1);
		}
	}
	{
		struct hit_fill fill = { hits, 0 };
		_node_foreach(shelf, take_hit, &fill);
	}
	qsort(hits, (size_t)nnodes, sizeof *hits, hit_cmp);
	fprintf(stderr, "каталогов %d слов %d avgdl %.3f\n", nnodes, nterms, avg);
	nshow = nnodes < TOP_K ? nnodes : TOP_K;
	for (i = 0; i < nshow; i++) {
		GQuark names[64];
		GNode *n;
		int sp;
		if (hits[i].score <= 0)
			break;
		sp = 0;
		for (n = hits[i].node; n; n = n->parent) {
			if (sp < 64)
				names[sp++] = ((struct vol *)n->data)->name;
		}
		printf("%.3f ", hits[i].score);
		while (sp) {
			sp--;
			fputs(g_quark_to_string(names[sp]), stdout);
			if (sp)
				putchar('/');
		}
		putchar('\n');
	}
	return 0;
}
