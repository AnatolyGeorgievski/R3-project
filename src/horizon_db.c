/* Концепция.
 * Полотенце — список для правки. В памяти каталог — GNode.
 * Имя, титул и теги — кварки, как tag_id в json.h: строка не копируется в каждый узел.
 * Дерево — GNode из glib.h R3-lib, не из системного glib.
 * На диске кварка нет. Рядом со узлами пишется словарь. В узле стоит индекс строки.
 * ref — номер узла. parent — ref родителя. У корня parent равен -1.
 *
 * Контракт.
 * Пустая колонка в полотенце не стирает уже записанное поле.
 * Непустая колонка заменяет только это поле.
 * Каталога или проекта нет в полотенце — из базы он не удаляется.
 * Полка в памяти держит несколько проектов. На диске у корня проекта parent равен -1.
 * Одинаковая строка в словаре один раз.
 * Чтение базы заменяет индекс на кварк.
 * Удаление. struct vol берётся g_slice_new0. GNode тоже слайс: его ставит g_node_new.
 * tree_free снимает vol через g_slice_free, затем GNode через g_node_destroy.
 * g_node_destroy сам vol не освобождает. Кварк остаётся в таблице.
 * Узел, отданный другому дереву, tree_free не получает: его снимет корень нового дерева.
 *
 * Применение.
 * horizon_ask читает уже записанную полку и печатает первый каталог.
 * Слова запроса считаются порознь, счета складываются.
 * Эту же функцию вызывает апплет lucien. Он входит в netd_project.mak.
 * find отсюда не вызывается.
 *
 * Сборка, из каталога R3-net:
 *   gcc -std=c11 -O2 -Wall -Wextra -I../R3-lib/src -DHORIZON_DB_MAIN \
 *     src/horizon_db.c src/bm25.c ../R3-lib/libr3_x86_64.a -lm -o /tmp/horizon-db
 *   /tmp/horizon-db docs/полотенце.md нет, берётся godminer:
 *   /tmp/horizon-db /home/george/godminer/docs/полотенце.md /tmp/lucien.db
 * Печать ok и код 0. Иначе fail и код 1.
 *
 * Тест.
 * У ethash родитель src. У rules родитель .cursor.
 * Слово src в словаре одно, хотя оно и имя, и тег.
 * Пустой титул ethash не стирает старый. Новый титул меняет только его.
 * Замена тега fpga на плис, без смены числа слов, двигает счёт слова fpga только у этого каталога.
 * Удлинение тома двигает среднюю длину полки и поэтому все ненулевые счета. Это не проверка шага 3.
 * Каталог «лишнее» и проект seeklet, которых нет в полотенце, остаются в базе.
 * Запрос fpga первой строкой — fpga_interface_verified.md.
 */
#include "bm25.h"
#include <glib.h>
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

struct vol {
	GQuark name;
	GQuark title;
	GQuark tags;
	int ref;
	double score;
};
struct dict {
	GQuark *q;
	int n, cap;
};


static GNode *node_new(GNode *parent, const char *name, const char *title, const char *tags)
{
	struct vol *v = g_slice_new0(struct vol);
	GNode *n;
	v->name  = g_quark_from_string(name ? name : "");
	v->title = g_quark_from_string(title ? title : "");
	v->tags  = g_quark_from_string(tags ? tags : "");
	v->ref = -1;
	n = g_node_new(v);
	if (parent)
		g_node_append(parent, n);
	return n;
}

/* vol снимается, пока связи детей целы. Потом g_node_destroy снимает каркас GNode. */
static void vols_free(GNode *n)
{
	for (GNode *c = n->children; c; c = c->next)
		vols_free(c);
	if (n->data) {
		g_slice_free(struct vol, n->data);
		n->data = NULL;
	}
}

/* n NULL — ничего. Узел, уже отданный другому дереву, сюда не передавать. */
static void tree_free(GNode *n)
{
	if (!n)
		return;
	vols_free(n);
	g_node_destroy(n);
}

/**
 * @brief Подсчитывает количество узлов в дереве.
 * @param n Корень дерева.
 * @return Количество узлов.
 */
static unsigned int count_nodes(GNode *n) {
	unsigned int k = 0;
	GNode *c;
	for (c = n->children; c; c = c->next)
		k += count_nodes(c);
	return k+1;
}

static int shelf_node(GNode *n)
{
	const char *s = g_quark_to_string(((struct vol *)n->data)->name);
	return s[0] == 0;
}

static GNode *load_db(const char *path)
{
	FILE *fp = fopen(path, "r");
	char buf[2048];
	GQuark *qs = NULL;
	GNode **byref = NULL;
	int ndict = 0, nnodes = 0, i;
	GNode *root;
	if (!fp)
		return NULL;
	if (!fgets(buf, sizeof buf, fp) || strncmp(buf, "LUC1", 4) != 0) {
		fclose(fp);
		return NULL;
	}
	root = node_new(NULL, "", "", "");
	while (fgets(buf, sizeof buf, fp)) {
		if (strncmp(buf, "dict ", 5) == 0) {// одна запись - кварки для словаря
			ndict = atoi(buf + 5);// число слов в словаре
			qs = g_new0(GQuark, (unsigned)ndict);
			for (i = 0; i < ndict; i++) {
				int idx;
				char *tab;
				if (!fgets(buf, sizeof buf, fp))
					break;
				idx = atoi(buf);
				tab = strchr(buf, '\t');
				if (!tab || idx < 0 || idx >= ndict)
					continue;
				tab++;
				tab[strcspn(tab, "\r\n")] = 0;
				qs[idx] = g_quark_from_string(tab);
			}
		} else if (strncmp(buf, "nodes ", 6) == 0) {
			nnodes = atoi(buf + 6);
			int *pars = g_new(int, (unsigned)nnodes);
			byref = g_new0(GNode *, (unsigned)nnodes);
			for (i = 0; i < nnodes; i++)
				pars[i] = -1;
			for (i = 0; i < nnodes; i++) {
				int ref, parent, name, title, tags;
				if (!fgets(buf, sizeof buf, fp))
					break;
				if (sscanf(buf, "%d %d %d %d %d", &ref, &parent, &name, &title, &tags) != 5)
					continue;
				if (ref < 0 || ref >= nnodes || name < 0 || title < 0 || tags < 0)
					continue;
				if (!qs || name >= ndict || title >= ndict || tags >= ndict)
					continue;
				struct vol *v = g_slice_new0(struct vol);
				v->name = qs[name];
				v->title = qs[title];
				v->tags = qs[tags];
				v->ref = ref;
				GNode *n = g_node_new(v);

				byref[ref] = n;
				pars[ref] = parent;
			}
			for (i = 0; i < nnodes; i++) {
				GNode *n = byref[i];
				if (!n)
					continue;
				int parent = pars[i];
				if (parent >= 0 && parent < nnodes && byref[parent])
					g_node_append(byref[parent], n);
				else
					g_node_append(root, n);
			}
			g_free(pars);
		}
	}
	fclose(fp);
	g_free(qs);// один словарь
	g_free(byref);
	return root;
}

// Функция определена в r3_runtime.h
static inline int _utf8_len(uint32_t ch) {
    return ch>=0x80?__builtin_clz(~(ch<<24)): 1;
}
static int cp_len(const char *s)
{
	unsigned char c = (unsigned char)s[0];
	if (c < 0x80)
		return 1;
	if ((c & 0xE0) == 0xC0)
		return 2;
	if ((c & 0xF0) == 0xE0)
		return 3;
	if ((c & 0xF8) == 0xF0)
		return 4;
	return 1;
}
// \see gboolean g_unichar_isalpha (gunichar c)
static int cp_isalnum(uint32_t c)
{
	if (c < 128)
		return g_ascii_isalnum((char)c);
	return c >= 0x0400 && c <= 0x04FF;// поддержка кириллицы
}
// \see gunichar g_unichar_tolower (gunichar c)
static uint32_t cp_tolower(uint32_t c)
{
	if (c < 128)
		return (uint32_t)g_ascii_tolower((int)c);
	if (c >= 0x0410 && c <= 0x042F) // поддержка кириллицы
		return c + 0x20;
	if (c == 0x0401) // 'Ё' -> 'ё'
		return 0x0451;
	return c;
}
// \see int g_unichar_to_utf8(gunichar c, char *outbuf);
static int cp_put(uint32_t c, char *d)
{
	if (c < 0x80) {
		d[0] = (char)c;
		return 1;
	}
	if (c < 0x800) {
		d[0] = (char)(0xC0 | (c >> 6));
		d[1] = (char)(0x80 | (c & 0x3F));
		return 2;
	}
	d[0] = (char)(0xE0 | (c >> 12));
	d[1] = (char)(0x80 | ((c >> 6) & 0x3F));
	d[2] = (char)(0x80 | (c & 0x3F));
	return 3;
}

/* Слово — буквы, в том числе кириллица, и цифры. Слишком длинный кусок пропускается. */
static int next_span(const char *text, int *i, char *tmp, int ntmp)
{
	int len = 0;
	if (!text)
		return 0;
	while (text[*i]) {
		int l = cp_len(text + *i);
		uint32_t c = g_utf8_get_char(text + *i);
		if (cp_isalnum(c))
			break;
		*i += l;
	}
	if (!text[*i])
		return 0;
	while (text[*i]) {
		int l = cp_len(text + *i);
		uint32_t c = g_utf8_get_char(text + *i);
		int n;
		if (!cp_isalnum(c))
			break;
		c = cp_tolower(c);
		n = (c < 0x80) ? 1 : (c < 0x800) ? 2 : 3;
		if (len + n >= ntmp) {
			*i += l;
			while (text[*i] && cp_isalnum(g_utf8_get_char(text + *i)))
				*i += cp_len(text + *i);
			return 0;
		}
		len += cp_put(c, tmp + len);
		*i += l;
	}
	tmp[len] = 0;
	return 1;
}

static int token_freq(const char *text, const char *word)
{
	int n = 0, i = 0;
	char tmp[128];
	if (!text)
		return 0;
	while (text[i]) {
		int at = i, k;
		if (!next_span(text, &i, tmp, (int)sizeof tmp)) {
			if (!text[i])
				break;
			continue;
		}
		if (strcmp(tmp, word) == 0)
			n++;
		k = 0;
		while (tmp[k]) {
			int s = k, c;
			char pref[128];
			while (tmp[k] && (unsigned char)tmp[k] < 128 && g_ascii_isalpha((unsigned char)tmp[k]))
				k++;
			c = k;
			while (tmp[k] && (unsigned char)tmp[k] < 128 && g_ascii_isdigit((unsigned char)tmp[k]))
				k++;
			if (!(c > s && k > c) || k - s >= (int)sizeof pref) {
				if (k == s)
					k++;
				continue;
			}
			memcpy(pref, tmp + s, (size_t)(k - s));
			pref[k - s] = 0;
			if (strcmp(pref, word) == 0)
				n++;
		}
		if (i == at)
			i++;
	}
	return n;
}

static int token_len(const char *text)
{
	int n = 0, i = 0;
	char tmp[128];
	if (!text)
		return 0;
	while (text[i]) {
		int at = i;
		if (!next_span(text, &i, tmp, (int)sizeof tmp)) {
			if (!text[i])
				break;
			continue;
		}
		n++;
		if (i == at)
			i++;
	}
	return n;
}

static int node_dl(struct vol *v)
{
	return token_len(g_quark_to_string(v->name))
		+ token_len(g_quark_to_string(v->title))
		+ token_len(g_quark_to_string(v->tags));
}

static int query_token(const char *q, int *i, char *w, int n)
{
	return next_span(q, i, w, n);
}

/* Титул и теги тяжелее имени: boost 2.5 и 2.5, имя 1.
 * Каждое слово запроса считается само и прибавляется к счёту каталога.
 */
static void score_tree(GNode *root, const char *word)
{
	struct bm25 s;
	GNode *stack[256];
	int sp, N = 0, qi = 0;
	double sum = 0, avg;
	char w[128];
	bm25_default(&s);
	sp = 0;
	stack[sp++] = root;
	while (sp) {
		GNode *node = stack[--sp];
		struct vol *v = node->data;
		if (shelf_node(node)) {
			for (node = node->children; node; node = node->next)
				if (sp < 256)
					stack[sp++] = node;
			continue;
		}
		N++;
		sum += node_dl(v);
		v->score = 0;
		for (node = node->children; node; node = node->next)
			if (sp < 256)
				stack[sp++] = node;
	}
	avg = bm25_avgdl(sum, (unsigned long)N);
	while (query_token(word, &qi, w, (int)sizeof w)) {
		int n = 0;
		double idf;
		sp = 0;
		stack[sp++] = root;
		while (sp) {
			GNode *node = stack[--sp];
			struct vol *v = node->data;
			if (shelf_node(node)) {
				for (node = node->children; node; node = node->next)
					if (sp < 256)
						stack[sp++] = node;
				continue;
			}
			if (token_freq(g_quark_to_string(v->name), w)
			    || token_freq(g_quark_to_string(v->title), w)
			    || token_freq(g_quark_to_string(v->tags), w))
				n++;
			for (node = node->children; node; node = node->next)
				if (sp < 256)
					stack[sp++] = node;
		}
		idf = bm25_idf((unsigned long)n, (unsigned long)N);
		sp = 0;
		stack[sp++] = root;
		while (sp) {
			GNode *node = stack[--sp];
			struct vol *v = node->data;
			int dl;
			if (shelf_node(node)) {
				for (node = node->children; node; node = node->next)
					if (sp < 256)
						stack[sp++] = node;
				continue;
			}
			dl = node_dl(v);
			v->score += bm25_term(&s, token_freq(g_quark_to_string(v->name), w), dl, avg, idf, 1);
			v->score += bm25_term(&s, token_freq(g_quark_to_string(v->title), w), dl, avg, idf, 2.5);
			v->score += bm25_term(&s, token_freq(g_quark_to_string(v->tags), w), dl, avg, idf, 2.5);
			for (node = node->children; node; node = node->next)
				if (sp < 256)
					stack[sp++] = node;
		}
	}
}

static void print_top(GNode *root, int limit)
{
	GNode *stack[256];
	struct hit {
		double score;
		GNode *node;
	} *hits;
	int sp = 0, n = 0, i, N;
	N = (int)count_nodes(root);
	hits = g_new0(struct hit, (unsigned)N);
	stack[sp++] = root;
	while (sp) {
		GNode *node = stack[--sp];
		hits[n].score = ((struct vol *)node->data)->score;
		hits[n].node = node;
		n++;
		for (node = node->children; node; node = node->next)
			if (sp < 256)
				stack[sp++] = node;
	}
	for (i = 0; i < n; i++) {
		int j;
		for (j = i + 1; j < n; j++) {
			if (hits[j].score > hits[i].score) {
				struct hit tmp = hits[i];
				hits[i] = hits[j];
				hits[j] = tmp;
			}
		}
	}
	for (i = 0; i < n && i < limit; i++) {
		GNode *node;
		if (hits[i].score <= 0)
			break;
		{
			GQuark names[64];
			char path[1024];
			int spn = 0, len = 0;
			for (node = hits[i].node; node && spn < 64; node = node->parent)
				names[spn++] = ((struct vol *)node->data)->name;
			while (spn) {
				const char *nm;
				int k;
				spn--;
				nm = g_quark_to_string(names[spn]);
				if (!nm || !nm[0])
					continue;
				if (len && len < (int)sizeof path - 1)
					path[len++] = '/';
				for (k = 0; nm[k] && len < (int)sizeof path - 1; k++)
					path[len++] = nm[k];
			}
			path[len] = 0;
			printf("%.3f %s\n", hits[i].score, path);
		}
	}
	g_free(hits);
}

int horizon_ask(const char *db, const char *word)
{
	GNode *root;
	GNode *stack[256];
	int sp = 0;
	double best = 0;
	if (!db || !word || !word[0])
		return 1;
	root = load_db(db);
	if (!root)
		return 1;
	score_tree(root, word);
	stack[sp++] = root;
	while (sp) {
		GNode *n = stack[--sp];
		struct vol *v = n->data;
		if (v->score > best)
			best = v->score;
		for (n = n->children; n; n = n->next)
			if (sp < 256)
				stack[sp++] = n;
	}
	if (best <= 0) {
		tree_free(root);
		return 1;
	}
	print_top(root, 1);
	fflush(stdout);
	tree_free(root);
	return 0;
}
#ifdef HORIZON_DB_MAIN

static int dict_add(struct dict *d, GQuark q)
{
	int i;
	for (i = 0; i < d->n; i++) {
		if (d->q[i] == q)
			return i;
	}
	if (d->n == d->cap) {
		d->cap = d->cap ? d->cap * 2 : 32;
		d->q = g_realloc(d->q, (unsigned)d->cap * sizeof *d->q);
	}
	d->q[d->n] = q;
	return d->n++;
}

static void number_pre(GNode *n, int *next)
{
	GNode *c;
	((struct vol *)n->data)->ref = (*next)++;
	for (c = n->children; c; c = c->next)
		number_pre(c, next);
}

static void push_top(GNode *root, GNode **stack, int *sp)
{
	GNode *c;
	if (shelf_node(root)) {
		for (c = root->children; c; c = c->next)
			if (*sp < 256)
				stack[(*sp)++] = c;
	} else if (*sp < 256)
		stack[(*sp)++] = root;
}


static void write_pre(GNode *n, FILE *fp, struct dict *d)
{
	struct vol *v = n->data;
	int pi = -1;
	GNode *c;
	if (n->parent && !shelf_node(n->parent))
		pi = ((struct vol *)n->parent->data)->ref;
	fprintf(fp, "%d %d %d %d %d\n", v->ref, pi,
		dict_add(d, v->name), dict_add(d, v->title), dict_add(d, v->tags));
	for (c = n->children; c; c = c->next)
		write_pre(c, fp, d);
}

static int save_db(GNode *root, const char *path, double k1, double b)
{
	FILE *fp;
	struct dict d = {0};
	int next = 0;
	GNode *stack[256];
	int sp = 0;
	GNode *c;
	if (!root)
		return -1;
	if (shelf_node(root)) {
		for (c = root->children; c; c = c->next)
			number_pre(c, &next);
	} else
		number_pre(root, &next);
	fp = fopen(path, "w");
	if (!fp)
		return -1;
	fprintf(fp, "LUC1\n");
	fprintf(fp, "k1 %.3f\n", k1);
	fprintf(fp, "b %.3f\n", b);
	/* словарь пишется после обхода узлов, сначала собираем кварки */
	push_top(root, stack, &sp);
	while (sp) {
		GNode *n = stack[--sp];
		struct vol *v = n->data;
		dict_add(&d, v->name);
		dict_add(&d, v->title);
		dict_add(&d, v->tags);
		for (n = n->children; n; n = n->next) {
			if (sp < 256)
				stack[sp++] = n;
		}
	}
	fprintf(fp, "dict %d\n", d.n);
	{
		int i;
		for (i = 0; i < d.n; i++)
			fprintf(fp, "%d\t%s\n", i, g_quark_to_string(d.q[i]));
	}
	fprintf(fp, "nodes %d\n", next);
	{
		GNode *top[64];
		int nt = 0, i;
		push_top(root, top, &nt);
		for (i = nt - 1; i >= 0; i--)
			write_pre(top[i], fp, &d);
	}
	fclose(fp);
	g_free(d.q);
	return 0;
}

static char *trim(char *s)
{
	char *e;
	while (g_ascii_isspace(*s))
		s++;
	e = s + strlen(s);
	while (e > s && g_ascii_isspace(e[-1]))
		*--e = 0;
	return s;
}

static void split3(char *line, char **a, char **b, char **c)
{
	char *p1, *p2;
	*a = line;
	*b = "";
	*c = "";
	p1 = strchr(line, '|');
	if (p1){
		*p1 = 0;
		*b = p1 + 1;
		p2 = strchr(*b, '|');
		if (p2) {
			*p2 = 0;
			*c = p2 + 1;
			*c = trim(*c);
		}
		*b = trim(*b);
	}
	*a = trim(*a);
}

static GNode *load_towel(const char *path, double *k1, double *b)
{
	FILE *fp = fopen(path, "r");
	char buf[1024];
	GNode *root = NULL;
	GNode *stack[32];
	int i;
	if (!fp)
		return NULL;
	*k1 = 1.2;
	*b = 0.75;
	for (i = 0; i < 32; i++)
		stack[i] = NULL;
	while (fgets(buf, sizeof buf, fp)) {
		char *s = buf;
		int spaces = 0;
		char *name, *title, *tags, *dash;
		while (*s == ' ') {
			spaces++;
			s++;
		}
		if (*s == '\n' || *s == 0 || *s == '\r')
			continue;
		if (strncmp(s, "k1:", 3) == 0) {
			*k1 = atof(s + 3);
			continue;
		}
		if (strncmp(s, "b:", 2) == 0) {
			*b = atof(s + 2);
			continue;
		}
		if (strncmp(s, "# проект ", sizeof("# проект ") - 1) == 0) {
			split3(s + sizeof("# проект ") - 1, &name, &title, &tags);
			root = node_new(NULL, name, title, tags);
			stack[0] = root;
			continue;
		}
		dash = s;
		if (*dash != '-')
			continue;
		dash++;
		if (*dash == ' ')
			dash++;
		split3(dash, &name, &title, &tags);
		{
			int depth = spaces / 2;
			GNode *parent;
			if (!root || depth < 0 || depth > 30)
				continue;
			parent = stack[depth];
			if (!parent)
				parent = root;
			stack[depth + 1] = node_new(parent, name, title, tags);
		}
	}
	fclose(fp);
	return root;
}
static GNode *find_name(GNode *n, const char *name)
{
	GQuark q = g_quark_try_string(name);
	GNode *c;
	if (!n || q == 0)
		return NULL;
	if (((struct vol *)n->data)->name == q)
		return n;
	for (c = n->children; c; c = c->next) {
		GNode *hit = find_name(c, name);
		if (hit)
			return hit;
	}
	return NULL;
}

static GNode *child_named(GNode *parent, GQuark name)
{
	GNode *c;
	for (c = parent->children; c; c = c->next) {
		if (((struct vol *)c->data)->name == name)
			return c;
	}
	return NULL;
}

/* Пустое поле полотенца базу не меняет. Непустое заменяет только себя.
 * Узла нет в полотенце — он остаётся. Новая строка полотенца добавляет узел.
 */
static void merge_towel(GNode *db, GNode *tw)
{
	struct vol *d = db->data;
	struct vol *t = tw->data;
	const char *title = g_quark_to_string(t->title);
	const char *tags = g_quark_to_string(t->tags);
	GNode *c = tw->children;
	if (title && title[0])
		d->title = t->title;
	if (tags && tags[0])
		d->tags = t->tags;
	while (c) {
		GNode *next = c->next;
		GNode *m = child_named(db, ((struct vol *)c->data)->name);
		if (m)
			merge_towel(m, c);
		else {
			g_node_unlink(c);
			g_node_append(db, c);
		}
		c = next;
	}
}

static void merge_project(GNode *shelf, GNode *project)
{
	GNode *m = child_named(shelf, ((struct vol *)project->data)->name);
	if (!m)
		g_node_append(shelf, project);
	else
		merge_towel(m, project);
}
static int expect_parent(GNode *root, const char *name, const char *parent)
{
	GNode *n = find_name(root, name);
	struct vol *p;
	if (!n || !n->parent) {
		printf("fail %s нет родителя\n", name);
		return 1;
	}
	p = n->parent->data;
	if (strcmp(g_quark_to_string(p->name), parent) != 0) {
		printf("fail %s parent %s\n", name, g_quark_to_string(p->name));
		return 1;
	}
	return 0;
}

static int keep_absent(const char *towel, const char *src)
{
	GNode *shelf = load_db(src);
	GNode *gm, *tw;
	double k1, b;
	if (!shelf)
		return 1;
	gm = child_named(shelf, g_quark_from_string("godminer"));
	if (!gm)
		return 1;
	node_new(gm, "лишнее", "держать", "keep");
	node_new(shelf, "seeklet", "чужой индекс", "seeklet");
	if (save_db(shelf, "/tmp/lucien-keep.db", 1.2, 0.75) != 0)
		return 1;
	shelf = load_db("/tmp/lucien-keep.db");
	tw = load_towel(towel, &k1, &b);
	if (!shelf || !tw)
		return 1;
	merge_project(shelf, tw);
	if (!find_name(shelf, "лишнее") || !find_name(shelf, "seeklet") || !find_name(shelf, "ethash")) {
		printf("fail узел вне полотенца пропал\n");
		return 1;
	}
	return 0;
}
static int score_only_fpga(GNode *root)
{
	int N = (int)count_nodes(root);
	GNode **nodes = g_new0(GNode *, (unsigned)N);
	double *old = g_new0(double, (unsigned)N);
	GNode *stack[256];
	GNode *hit;
	int sp = 0, n = 0, i, bad = 0;
	GQuark kept;
	score_tree(root, "fpga");
	stack[sp++] = root;
	while (sp) {
		GNode *node = stack[--sp];
		nodes[n] = node;
		old[n] = ((struct vol *)node->data)->score;
		n++;
		for (node = node->children; node; node = node->next)
			if (sp < 256)
				stack[sp++] = node;
	}
	hit = find_name(root, "fpga_interface_verified.md");
	if (!hit) {
		g_free(nodes);
		g_free(old);
		return 1;
	}
	kept = ((struct vol *)hit->data)->tags;
	((struct vol *)hit->data)->tags = g_quark_from_string("плис");
	score_tree(root, "fpga");
	for (i = 0; i < n; i++) {
		double now = ((struct vol *)nodes[i]->data)->score;
		if (nodes[i] == hit) {
			if (now == old[i])
				bad = 1;
		} else if (now != old[i])
			bad = 1;
	}
	((struct vol *)hit->data)->tags = kept;
	g_free(nodes);
	g_free(old);
	if (bad)
		printf("fail счёт сдвинулся не только у fpga\n");
	return bad;
}

int main(int argc, char **argv)
{
	double k1, b;
	GNode *tree, *shelf, *back;
	int bad, catalogs, keep_godminer;
	if (argc != 3 && argc != 4) {
		fprintf(stderr, "horizon-db ПОЛОТЕНЦЕ БАЗА\n");
		return 2;
	}
	tree = load_towel(argv[1], &k1, &b);
	if (!tree) {
		fprintf(stderr, "полотенце не прочитано\n");
		return 1;
	}
	shelf = load_db(argv[2]);
	if (!shelf)
		shelf = node_new(NULL, "", "", "");
	keep_godminer = find_name(shelf, "godminer") != NULL;
	merge_project(shelf, tree);
	if (save_db(shelf, argv[2], k1, b) != 0)
		return 1;
	back = load_db(argv[2]);
	if (!back)
		return 1;
	if (keep_godminer && !find_name(back, "godminer")) {
		printf("fail godminer пропал\n");
		return 1;
	}
	if (!find_name(tree, "ethash"))
		goto ask;
	bad = 0;
	bad += expect_parent(back, "ethash", "src");
	bad += expect_parent(back, "rules", ".cursor");
	bad += expect_parent(back, "src", "godminer");
	{
		GNode *tw = load_towel(argv[1], &k1, &b);
		GNode *eth_db = find_name(back, "ethash");
		GNode *eth_tw = find_name(tw, "ethash");
		GQuark kept;
		if (!eth_db || !eth_tw)
			return 1;
		kept = ((struct vol *)eth_db->data)->title;
		((struct vol *)eth_tw->data)->title = g_quark_from_string("");
		merge_project(back, tw);
		if (((struct vol *)eth_db->data)->title != kept) {
			printf("fail пустой титул стёр базу\n");
			return 1;
		}
		((struct vol *)eth_tw->data)->title = g_quark_from_string("DAG иначе");
		merge_project(back, tw);
		if (strcmp(g_quark_to_string(((struct vol *)eth_db->data)->title), "DAG иначе") != 0) {
			printf("fail титул не заменился\n");
			return 1;
		}
		if (((struct vol *)find_name(back, "run")->data)->title == g_quark_from_string("DAG иначе")) {
			printf("fail соседний титул изменился\n");
			return 1;
		}
		((struct vol *)eth_db->data)->title = kept;
	}
	if (score_only_fpga(back))
		return 1;
	if (keep_absent(argv[1], argv[2])) {
		return 1;
	}
	score_tree(back, "fpga");
	{
		GNode *top = NULL;
		double best = -1;
		GNode *stack[256];
		int sp = 0;
		stack[sp++] = back;
		while (sp) {
			GNode *n = stack[--sp];
			struct vol *v = n->data;
			if (v->score > best) {
				best = v->score;
				top = n;
			}
			for (n = n->children; n; n = n->next)
				if (sp < 256)
					stack[sp++] = n;
		}
		if (!top || strcmp(g_quark_to_string(((struct vol *)top->data)->name),
				   "fpga_interface_verified.md") != 0) {
			printf("fail fpga %s\n", top ? g_quark_to_string(((struct vol *)top->data)->name) : "нет");
			return 1;
		}
	}
	if (bad)
		return 1;
ask:
	catalogs = (int)count_nodes(back);
	if (shelf_node(back))
		catalogs--;
	printf("ok k1 %.3f b %.3f узлов %d\n", k1, b, catalogs);
	fflush(stdout);
	if (argc > 3 && horizon_ask(argv[2], argv[3]) != 0)
		return 1;
	return 0;
}
#endif
