/*! Концепция.
 * Пост Люсьен: по словам называет том. Это не find и не косинус плиты.
 * Контракт и формула: docs/горизонт-поиск.md. Счёт: bm25.c.
 *
 * Контракт.
 * Без -q печатает справку и возвращает 2.
 * Со словами и -f БАЗА читает полку и печатает первый каталог, как horizon_ask.
 * Базы нет или слово не найдено — «дерева нет», код 0.
 *
 * Применение.
 * Без -f база /var/lib/lucien/lucien.db.
 *
 * \sa Apache Lucene BM25Similarity (https://lucene.apache.org/core/10_3_1/core/org/apache/lucene/search/similarities/BM25Similarity.html)
 * \sa Robertson & Zaragoza (2009), "The Probabilistic Relevance Framework: BM25 and Beyond"
 * \sa Нил Гейман, «Песочный человек. Книга 1. Прелюдии и ноктюрны» (пер. с англ., изд. «Азбука») —
 *     о библиотеке Люсьена (Lucien) в Царстве Снов, содержащей все написанные и ненаписанные книги.
 *
 * [[george]]: понимать отсылку к книге буквально, написанные и ненаписанные проекты ранжируются одинаково.
 */
#include <stdio.h>
#include "project_config.h"
#include <string.h>

#include "horizon_db.h"
#include "json.h"
#include "r3_module.h"
#include <errno.h>
#include <sys/stat.h>

#undef _
#define _(s, n, t, desc) #s #n "\x01" t desc
#define T(msk, n) ((msk) & (1uL << (KEY_##n)))

#undef KEYS
#define KEYS \
	_(q, query, TSTR, "words"), \
	_(f, file, TSTR, "shelf"), \
	_(c, config, PATH, "config.json")

APPLET(lucien,
       "which volume matches the question",
       "lucien -q СЛОВА [-f БАЗА] [-c config.json]\n",
       KEYS);

#undef _
#define _(s, n, t, d) KEY_##n
#define MOD(n) __r3_mod_##n

int applet_lucien(int argc, char **argv)
{
	enum { KEYS, KEY_COUNT };
	long opt_msk = 0;
	char *opt_val[KEY_COUNT];
	const char *query;
	const char *file;
	int i;

	for (i = 0; i < KEY_COUNT; i++)
		opt_val[i] = NULL;
	if (r3_getopt(argc, argv, opt_val, &opt_msk, &MOD(lucien)) < 0)
		return 2;
	query = T(opt_msk, query) ? opt_val[KEY_query] : NULL;
	{
		char found[512];
		char *content = NULL;
		size_t length = 0;
		const char *path = T(opt_msk, config) ? opt_val[KEY_config] : NULL;
		JsonNode *root;
		GSList *lucien;
		const char *var, *db;

		path = project_config_file(found, sizeof found, path);
		if (!path || !g_file_get_contents(path, &content, &length, NULL)) {
			printf("нет config.json\n");
			return 1;
		}
		root = json_value_end(content, content + length, NULL, NULL);
		g_free(content);
		if (!root)
			return 1;
		lucien = json_get_array(root->value.list, g_quark_from_string("lucien"));
		var = json_get_string(lucien, g_quark_from_string("var"), NULL);
		db = json_get_string(lucien, g_quark_from_string("db"), NULL);
		if (!var || !db)
			return 1;
		if (mkdir(var, 0755) != 0 && errno != EEXIST)
			return 1;
		file = T(opt_msk, file) ? opt_val[KEY_file] : db;
		if (!query) {
			printf("%s", __r3_mod_lucien.usage);
			return 2;
		}
		if (horizon_ask(file, query) != 0) {
			printf("дерева нет\n");
			fflush(stdout);
		}
		return 0;
	}
}
