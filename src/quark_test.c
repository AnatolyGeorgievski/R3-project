/* Прогон кварков. Ноль — отсутствие. Первый живой номер — 1.
 * Длина строки в словаре — один байт перед текстом, потолок 255.
 */
#define _GNU_SOURCE
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include "glib.h"

#define NCHAIN 512
#define NSTR 4096
#define NGROW 1500
#define NTH 4
#define NTH_EACH 400

static int fails = 0;

static void fail(const char *s)
{
	fprintf(stderr, "fail %s\n", s);
	fails++;
}

#define JSON_NS ID(machine), ID(power), ID(type), ID(id), ID(i2c_addr), ID(version), ID(tpl), \
	ID(sensor), ID(iic), ID(index), ID(x), ID(y), ID(gpio), ID(pic), ID(psu), \
	ID(fan), ID(position), ID(direction), ID(ctrlboardsensor), ID(eeprom), \
	ID(chain), ID(chain_num), ID(chain_row), ID(chain_column), ID(chain_domain_num), ID(chain_asic_num), \
	ID(asic), ID(asic_id), ID(asic_addr), ID(asic_core_num)

#define ID(id) #id
static const char *json_names[] = { JSON_NS };
#undef ID
#define ID(id) JSON_ID_##id
enum { JSON_NS, JSON_ID_COUNT };
static GQuark json_ids[JSON_ID_COUNT] = {0};
#undef ID

static const char *json_tools[] = {
	"op", "path", "value", "method", "params", "jsonrpc", "token_type", NULL
};

static const char *horizon_names[] = {
	"", "godminer", "src", "ethash", "fpga", "плис", "документы", "DAG иначе", NULL
};

static void test_undef(void)
{
	GQuark miss = g_quark_try_string("нет такого кварка");
	GQuark first = g_quark_from_string("fpga");
	GQuark again = g_quark_try_string("fpga");

	if (miss != 0)
		fail("отсутствие не ноль");
	if (again != first)
		fail("повторный поиск fpga");
	if (strcmp(g_quark_to_string(first), "fpga") != 0)
		fail("to_string fpga");
	if (first == 0)
		fail("первый кварк совпал с отсутствием");
	if (g_quark_try_string("нет такого кварка") != 0)
		fail("отсутствие после вставки");
}

static void test_empty_and_len(void)
{
	GQuark e = g_quark_from_string("");
	GQuark e2 = g_quark_try_string("");
	GQuark abc = g_quark_from_string("abc");
	GQuark abc2 = g_quark_try_string("abc");

	if (e == 0)
		fail("пустая строка UNDEF");
	if (e2 != e)
		fail("повтор пустой");
	if (g_quark_to_string(e)[0] != 0)
		fail("to_string пустой");
	if (abc == 0 || abc != abc2)
		fail("abc");
	if (strcmp(g_quark_to_string(abc), "abc") != 0)
		fail("to_string abc");
}

static void test_json_ns(void)
{
	int i;

	for (i = 0; i < JSON_ID_COUNT; i++) {
		json_ids[i] = g_quark_from_static_string(json_names[i]);
		if (json_ids[i] == 0) {
			fail("JSON_NS UNDEF");
			return;
		}
	}
	for (i = 0; i < JSON_ID_COUNT; i++) {
		GQuark q = g_quark_try_string(json_names[i]);

		if (q != json_ids[i])
			fail("JSON_NS try");
		if (strcmp(g_quark_to_string(q), json_names[i]) != 0)
			fail("JSON_NS to_string");
	}
	if (g_quark_from_static_string("machine") != json_ids[0])
		fail("JSON_NS machine повтор");
}

static void test_tool_names(void)
{
	int i;

	for (i = 0; json_tools[i]; i++) {
		GQuark a = g_quark_from_string(json_tools[i]);
		GQuark b = g_quark_try_string(json_tools[i]);

		if (a == 0 || a != b)
			fail("json.c ключ");
	}
	for (i = 0; horizon_names[i]; i++) {
		GQuark a = g_quark_from_string(horizon_names[i]);
		GQuark b = g_quark_try_string(horizon_names[i]);

		if (a == 0 || a != b)
			fail("горизонт имя");
		if (strcmp(g_quark_to_string(a), horizon_names[i]) != 0)
			fail("горизонт to_string");
	}
}

static void test_chain_grow(void)
{
	char name[32];
	GQuark id[NGROW];
	int i;

	for (i = 0; i < NGROW; i++) {
		snprintf(name, sizeof name, "q%04d", i);
		id[i] = g_quark_from_string(name);
		if (id[i] == 0) {
			fail("рост цепи UNDEF");
			return;
		}
	}
	if (id[NCHAIN - 1] == 0 || id[NCHAIN] == 0 || id[NCHAIN * 2] == 0)
		fail("граница блока цепи");
	for (i = 0; i < NGROW; i++) {
		snprintf(name, sizeof name, "q%04d", i);
		if (g_quark_try_string(name) != id[i]) {
			fail("поиск после роста цепи");
			return;
		}
		if (strcmp(g_quark_to_string(id[i]), name) != 0) {
			fail("строка после роста цепи");
			return;
		}
	}
	for (i = 1; i < NGROW; i++) {
		if (id[i] == id[0]) {
			fail("коллизия номеров");
			return;
		}
	}
}

static void test_dynstr_grow(void)
{
	char buf[80];
	GQuark id[80];
	int i, n = 80;

	memset(buf, 'x', sizeof buf - 1);
	buf[sizeof buf - 1] = 0;
	for (i = 0; i < n; i++) {
		buf[0] = 'A' + (i % 26);
		buf[1] = '0' + (i / 26);
		id[i] = g_quark_from_string(buf);
		if (id[i] == 0) {
			fail("рост словаря UNDEF");
			return;
		}
	}
	for (i = 0; i < n; i++) {
		buf[0] = 'A' + (i % 26);
		buf[1] = '0' + (i / 26);
		if (g_quark_try_string(buf) != id[i])
			fail("поиск после роста словаря");
		if (strlen(g_quark_to_string(id[i])) != sizeof buf - 1)
			fail("длина после роста словаря");
	}
}


/* Одна нить. Цепь через 512, 1024, 1536, 2048. Словарь через блоки по 4096.
 * Длина 255 — потолок байта длины перед строкой. 256 в контракт не входит. */
static void test_span(void)
{
	enum { NSPAN = 2500, NLONG = 48, LONGN = 200 };
	char name[32];
	char longb[LONGN + 1];
	char s255[256];
	GQuark id[NSPAN];
	GQuark lid[NLONG];
	GQuark q255, q255b;
	int i;
	static const unsigned edge[] = { 511, 512, 1023, 1024, 1535, 1536, 2047, 2048 };

	memset(s255, 'k', 255);
	s255[255] = 0;
	s255[254] = 'Q';
	q255 = g_quark_from_string(s255);
	s255[254] = 'R';
	q255b = g_quark_from_string(s255);
	if (q255 == 0 || q255b == 0 || q255 == q255b)
		fail("длина 255");
	s255[254] = 'Q';
	if (g_quark_try_string(s255) != q255 || strlen(g_quark_to_string(q255)) != 255)
		fail("повтор длины 255");

	memset(longb, 'm', LONGN);
	longb[LONGN] = 0;
	for (i = 0; i < NLONG; i++) {
		longb[0] = 'A' + (i % 26);
		longb[1] = 'a' + ((i / 26) % 26);
		lid[i] = g_quark_from_string(longb);
		if (lid[i] == 0) {
			fail("длинная строка UNDEF");
			return;
		}
	}
	for (i = 0; i < NSPAN; i++) {
		snprintf(name, sizeof name, "g%04d", i);
		id[i] = g_quark_from_string(name);
		if (id[i] == 0) {
			fail("пролёт цепи UNDEF");
			return;
		}
	}
	for (i = 0; i < (int)(sizeof edge / sizeof edge[0]); i++) {
		if (id[edge[i]] == 0) {
			fail("граница пролёта");
			return;
		}
	}
	for (i = 0; i < NSPAN; i++) {
		snprintf(name, sizeof name, "g%04d", i);
		if (g_quark_try_string(name) != id[i] || strcmp(g_quark_to_string(id[i]), name) != 0) {
			fail("поиск после пролёта");
			return;
		}
	}
	for (i = 0; i < NLONG; i++) {
		longb[0] = 'A' + (i % 26);
		longb[1] = 'a' + ((i / 26) % 26);
		if (g_quark_try_string(longb) != lid[i] || strlen(g_quark_to_string(lid[i])) != LONGN) {
			fail("словарь после пролёта");
			return;
		}
	}
}

struct th_arg {
	int t;
	GQuark id[NTH_EACH];
};

static void *th_fill(void *p)
{
	struct th_arg *a = p;
	char name[32];
	int i;

	for (i = 0; i < NTH_EACH; i++) {
		snprintf(name, sizeof name, "t%dt%04d", a->t, i);
		a->id[i] = g_quark_from_string(name);
	}
	return NULL;
}

static void test_threads(void)
{
	pthread_t th[NTH];
	struct th_arg arg[NTH];
	char name[32];
	int t, i;

	alarm(20);
	for (t = 0; t < NTH; t++) {
		arg[t].t = t;
		if (pthread_create(&th[t], NULL, th_fill, &arg[t]) != 0)
			fail("pthread");
	}
	for (t = 0; t < NTH; t++)
		pthread_join(th[t], NULL);
	alarm(0);
	for (t = 0; t < NTH; t++) {
		for (i = 0; i < NTH_EACH; i++) {
			snprintf(name, sizeof name, "t%dt%04d", t, i);
			if (arg[t].id[i] == 0 || g_quark_try_string(name) != arg[t].id[i]) {
				fail("поток после роста");
				return;
			}
		}
	}
}

int main(void)
{
	test_undef();
	test_empty_and_len();
	test_json_ns();
	test_tool_names();
	test_chain_grow();
	test_dynstr_grow();
	test_span();
	test_threads();
	if (fails) {
		fprintf(stderr, "fail кварки %d\n", fails);
		return 1;
	}
	printf("ok кварки JSON_NS %d цепь %d пролёт 2500 словарь 48×200 потоки %d×%d\n",
	       JSON_ID_COUNT, NGROW, NTH, NTH_EACH);
	return 0;
}
