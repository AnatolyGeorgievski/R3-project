/* Страницы корзин. Число корзин 2^16. Страница — степень двойки.
 *
 * Я кладу запись в следующий слот своей страницы.
 * Я не сдвигаю чужие страницы.
 * Страница полна — я беру страницу вдвое больше и копирую только себя.
 * Готово: после роста корзины 1 база корзины 2 та же, и её id на месте.
 */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define B_EXP 16
#define N_BUCKET (1u << B_EXP)
#define C0 4
#define PRIMARY (N_BUCKET << C0)

typedef struct {
	uint32_t base;
	uint8_t cap_exp;
	uint32_t len;
} page_t;

typedef struct {
	uint32_t base;
	int32_t next;
} free_node;

typedef struct rag_store rag_store;
struct rag_store {
	page_t page[N_BUCKET];
	uint32_t *ids;
	uint32_t ids_cap;
	uint32_t watermark;
	free_node *nodes;
	uint32_t node_cap;
	uint32_t node_n;
	int32_t free_head[28];
};

#include "rag_pages.h"

static uint32_t page_cap(const page_t *p)
{
	return 1u << p->cap_exp;
}

static int push_free(rag_store *s, int exp, uint32_t base)
{
	if (s->node_n >= s->node_cap)
		return -1;
	s->nodes[s->node_n].base = base;
	s->nodes[s->node_n].next = s->free_head[exp];
	s->free_head[exp] = (int32_t)s->node_n;
	s->node_n++;
	return 0;
}

static int take_free(rag_store *s, int exp, uint32_t buddy, uint32_t *out)
{
	int32_t prev = -1;
	int32_t i = s->free_head[exp];
	while (i >= 0) {
		if (s->nodes[i].base == buddy) {
			if (prev < 0)
				s->free_head[exp] = s->nodes[i].next;
			else
				s->nodes[prev].next = s->nodes[i].next;
			*out = buddy;
			return 1;
		}
		prev = i;
		i = s->nodes[i].next;
	}
	return 0;
}

static int pop_free(rag_store *s, int exp, uint32_t *out)
{
	int32_t i = s->free_head[exp];
	if (i < 0)
		return 0;
	*out = s->nodes[i].base;
	s->free_head[exp] = s->nodes[i].next;
	return 1;
}

static void free_page(rag_store *s, uint32_t base, int exp)
{
	uint32_t size = 1u << exp;
	uint32_t buddy = base ^ size;
	uint32_t got = 0;
	if (take_free(s, exp, buddy, &got)) {
		uint32_t lo = base < buddy ? base : buddy;
		free_page(s, lo, exp + 1);
		return;
	}
	push_free(s, exp, base);
}

static uint32_t alloc_page(rag_store *s, int exp)
{
	uint32_t base = 0;
	uint32_t size;
	if (pop_free(s, exp, &base))
		return base;
	size = 1u << exp;
	if ((s->watermark & (size - 1)) != 0)
		s->watermark = (s->watermark + size - 1) & ~(size - 1);
	if (s->watermark + size > s->ids_cap)
		return UINT32_MAX;
	base = s->watermark;
	s->watermark += size;
	return base;
}

int rag_store_open(rag_store **out)
{
	rag_store *s = calloc(1, sizeof *s);
	uint32_t b;
	int e;
	if (!s)
		return -1;
	s->ids_cap = PRIMARY + (1u << 16);
	s->ids = calloc(s->ids_cap, sizeof(uint32_t));
	s->node_cap = 4096;
	s->nodes = calloc(s->node_cap, sizeof(free_node));
	if (!s->ids || !s->nodes) {
		free(s->ids);
		free(s->nodes);
		free(s);
		return -1;
	}
	for (e = 0; e < 28; e++)
		s->free_head[e] = -1;
	s->watermark = PRIMARY;
	for (b = 0; b < N_BUCKET; b++) {
		s->page[b].base = b << C0;
		s->page[b].cap_exp = C0;
		s->page[b].len = 0;
	}
	*out = s;
	return 0;
}

static int grow(rag_store *s, uint32_t bucket)
{
	page_t *p = &s->page[bucket];
	int new_exp = p->cap_exp + 1;
	uint32_t nb = alloc_page(s, new_exp);
	uint32_t old = p->base;
	int old_exp = p->cap_exp;
	if (nb == UINT32_MAX)
		return -1;
	memcpy(s->ids + nb, s->ids + old, p->len * sizeof(uint32_t));
	p->base = nb;
	p->cap_exp = (uint8_t)new_exp;
	free_page(s, old, old_exp);
	return 0;
}

int rag_page_put(rag_store *s, uint32_t bucket, uint32_t id)
{
	page_t *p;
	if (bucket >= N_BUCKET)
		return -1;
	p = &s->page[bucket];
	if (p->len == page_cap(p)) {
		if (grow(s, bucket) != 0)
			return -1;
		p = &s->page[bucket];
	}
	s->ids[p->base + p->len] = id;
	p->len++;
	return 0;
}

uint32_t rag_page_base(const rag_store *s, uint32_t bucket)
{
	return s->page[bucket].base;
}

uint32_t rag_page_len(const rag_store *s, uint32_t bucket)
{
	return s->page[bucket].len;
}

uint8_t rag_page_exp(const rag_store *s, uint32_t bucket)
{
	return s->page[bucket].cap_exp;
}

uint32_t rag_page_id(const rag_store *s, uint32_t bucket, uint32_t i)
{
	return s->ids[s->page[bucket].base + i];
}

static int expect(int cond, const char *msg)
{
	if (cond)
		return 0;
	fprintf(stderr, "fail: %s\n", msg);
	return 1;
}

#ifdef RAG_PAGES_TEST
int main(void)
{
	rag_store *s = NULL;
	uint32_t base2, i;
	int rc = 0;
	if (rag_store_open(&s) != 0)
		return 1;
	rc |= expect(rag_page_base(s, 1) == (1u << C0), "base 1");
	rc |= expect(rag_page_base(s, 2) == (2u << C0), "base 2");
	for (i = 0; i < 16; i++) {
		if (rag_page_put(s, 1, 1000 + i) != 0)
			return 1;
	}
	rc |= expect(rag_page_base(s, 1) == (1u << C0), "base 1 full still home");
	rc |= expect(rag_page_exp(s, 1) == 4, "exp 4");
	if (rag_page_put(s, 2, 999) != 0)
		return 1;
	base2 = rag_page_base(s, 2);
	if (rag_page_put(s, 1, 1016) != 0)
		return 1;
	rc |= expect(rag_page_base(s, 1) != (1u << C0), "bucket 1 moved");
	rc |= expect(rag_page_exp(s, 1) == 5, "exp 5");
	rc |= expect(rag_page_len(s, 1) == 17, "len 17");
	rc |= expect(rag_page_base(s, 2) == base2, "bucket 2 stayed");
	rc |= expect(rag_page_id(s, 2, 0) == 999, "id 999");
	rc |= expect(rag_page_id(s, 1, 0) == 1000, "first id kept");
	rc |= expect(rag_page_id(s, 1, 16) == 1016, "grown id");
	if (rc == 0)
		printf("pages ok\n");
	free(s->ids);
	free(s->nodes);
	free(s);
	return rc;
}
#endif
