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
	_(d, dir,   TSTR, "project, optional; all logs if empty"), \
	_(t, when,  TSTR, "date in the path, optional: 2026-12")

APPLET(log,
       "this name's diary",
       "log -n ИМЯ -q СТРОКА [-d ПРОЕКТ] [-t ДАТА]\n",
       KEYS);

#undef _
#define _(s, n, t, d) KEY_##n

static int memory_listed(const char *name)
{
	FILE *fp;
	char line[1024];
	size_t nlen;

	if (!name || !name[0])
		return 0;
	nlen = strlen(name);
	fp = fopen(LUCIEN_MEMORY_CONF, "r");
	if (!fp)
		return 0;
	while (fgets(line, sizeof line, fp)) {
		char *s = line;

		while (*s == ' ' || *s == '\t')
			s++;
		if (*s == '#' || *s == '\n' || *s == '\0')
			continue;
		if (strncmp(s, name, nlen) == 0 && (s[nlen] == ' ' || s[nlen] == '\t')) {
			fclose(fp);
			return 1;
		}
	}
	fclose(fp);
	return 0;
}

int applet_log(int argc, char **argv)
{
	enum { KEYS, KEY_COUNT };
	long opt_msk = 0;
	char *opt_val[KEY_COUNT];
	const char *query, *name, *dir, *when;
	char file[256];
	int i;

	for (i = 0; i < KEY_COUNT; i++)
		opt_val[i] = NULL;
	if (r3_getopt(argc, argv, opt_val, &opt_msk, &MOD(log)) < 0)
		return 2;
	query = T(opt_msk, query) ? opt_val[KEY_query] : NULL;
	name = T(opt_msk, name) ? opt_val[KEY_name] : NULL;
	dir = T(opt_msk, dir) ? opt_val[KEY_dir] : NULL;
	when = T(opt_msk, when) ? opt_val[KEY_when] : NULL;
	if (!query || !name) {
		printf("log -n ИМЯ -q СТРОКА [-d ПРОЕКТ] [-t ДАТА]\n");
		return 2;
	}
	if (!strcmp(name, "expert") || !strcmp(name, "taburet")) {
		printf("чужой журнал в свою память не беру\n");
		fflush(stdout);
		return 0;
	}
	/* Имя человека даёт http_authorization этого потока. В сессии MCP его нет.
	 * Список пуст — -n остаётся явным аргументом.
	 * Имя есть в memory.conf — чужой -n память не открывает. */
	{
		extern const char *http_user(void);
		const char *who = http_user();

		if (who && memory_listed(who) && strcmp(who, name) != 0) {
			printf("чужое имя память не открывает\n");
			fflush(stdout);
			return 0;
		}
	}
	lucien_var_dir();
	snprintf(file, sizeof file, LUCIEN_MEMORY, name);
	return rag_work_query_log(file, query, dir, when);
}
