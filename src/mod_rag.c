/* find — поиск по плите. Сбор базы сюда не входит. */
#include <stdio.h>
#include <string.h>

#include "lucien_paths.h"
#include "r3_module.h"
#include "rag_work.h"

#undef _
#define _(s, n, t, desc) #s #n "\x01" t desc
#define T(msk, n) ((msk) & (1uL << (KEY_##n)))

#undef KEYS
#define KEYS \
	_(q, query, TSTR, "query string"), \
	_(f, file,  TSTR, "store path"), \
	_(d, dir,   TSTR, "catalog from lucien")

APPLET(find,
       "search a rag store",
       "find -q СТРОКА [-d КАТАЛОГ] [-f ФАЙЛ]\n",
       KEYS);

#undef _
#define _(s, n, t, d) KEY_##n
#define MOD(n) __r3_mod_##n

int applet_find(int argc, char **argv)
{
	enum { KEYS, KEY_COUNT };
	long opt_msk = 0;
	char *opt_val[KEY_COUNT];
	const char *query;
	const char *file;
	const char *dir;
	int i;

	for (i = 0; i < KEY_COUNT; i++)
		opt_val[i] = NULL;
	if (r3_getopt(argc, argv, opt_val, &opt_msk, &MOD(find)) < 0)
		return 2;
	query = T(opt_msk, query) ? opt_val[KEY_query] : NULL;
	lucien_var_dir();
	file = T(opt_msk, file) ? opt_val[KEY_file] : LUCIEN_SLAB;
	dir = T(opt_msk, dir) ? opt_val[KEY_dir] : NULL;
	if (!query) {
		printf("%s", __r3_mod_find.usage);
		return 2;
	}
	return rag_work_query_dir(file, query, dir);
}

#undef _
#define _(s, n, t, desc) #s #n "\x01" t desc
#undef KEYS
#define KEYS \
	_(q, query, TSTR, "query string"), \
	_(n, name,  TSTR, "whose memory: cursor, nil"), \
	_(d, dir,   TSTR, "one catalog; own logs are not mixed")

APPLET(log,
       "this name's own logs in one catalog",
       "log -n ИМЯ -d КАТАЛОГ -q СТРОКА\n",
       KEYS);

#undef _
#define _(s, n, t, d) KEY_##n

int applet_log(int argc, char **argv)
{
	enum { KEYS, KEY_COUNT };
	long opt_msk = 0;
	char *opt_val[KEY_COUNT];
	const char *query, *name, *dir;
	char file[256];
	int i;

	for (i = 0; i < KEY_COUNT; i++)
		opt_val[i] = NULL;
	if (r3_getopt(argc, argv, opt_val, &opt_msk, &MOD(log)) < 0)
		return 2;
	query = T(opt_msk, query) ? opt_val[KEY_query] : NULL;
	name = T(opt_msk, name) ? opt_val[KEY_name] : NULL;
	dir = T(opt_msk, dir) ? opt_val[KEY_dir] : NULL;
	if (!query || !name || !dir) {
		printf("свои журналы не смешиваю: log -n ИМЯ -d КАТАЛОГ -q СТРОКА\n");
		return 2;
	}
	if (!strcmp(name, "expert") || !strcmp(name, "taburet")) {
		printf("чужой журнал в свою память не беру\n");
		fflush(stdout);
		return 0;
	}
	lucien_var_dir();
	snprintf(file, sizeof file, LUCIEN_MEMORY, name);
	return rag_work_query_dir(file, query, dir);
}
