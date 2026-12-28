/* find — поиск по плите. Сбор базы сюда не входит. */
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <errno.h>

#include "json.h"
#include "r3_module.h"
#include "rag_work.h"
#include "project_config.h"

#undef _
#define _(s, n, t, desc) #s #n "\x01" t desc
#define T(msk, n) ((msk) & (1uL << (KEY_##n)))
#define TAG(n) g_quark_from_string(#n)

#undef KEYS
#define KEYS \
	_(q, query, TSTR, "query string"), \
	_(f, file,  TSTR, "store path"), \
	_(d, dir,   TSTR, "catalog from lucien"), \
	_(c, config, PATH, "config.json")

APPLET(find,
       "search a rag store",
       "find -q СТРОКА [-d КАТАЛОГ] [-f ФАЙЛ] [-c config.json]\n",
       KEYS);

#undef _
#define _(s, n, t, d) KEY_##n
#define MOD(n) __r3_mod_##n

static JsonNode *cfg_root = NULL;
static char slab_path[512] = "";
static char memory_fmt[512] = "";
static char var_dir[512] = "";

static int load_lucien(const char *path)
{
	char found[512];
	if (cfg_root)
		return 0;
	path = project_config_file(found, sizeof found, path);
	char *content = NULL;
	size_t length = 0;
	if (!path || !g_file_get_contents(path, &content, &length, NULL)) {
		fprintf(stderr, "нет config.json\n");
		return -1;
	}
	cfg_root = json_value_end(content, content + length, NULL, NULL);
	g_free(content);
	if (!cfg_root || (cfg_root->type != JSON_OBJECT && cfg_root->type != JSON_ARRAY))
		return -1;
	GSList *lucien = json_get_array(cfg_root->value.list, TAG(lucien));
	const char *var = json_get_string(lucien, TAG(var), NULL);
	const char *slab = json_get_string(lucien, TAG(slab), NULL);
	const char *memory = json_get_string(lucien, TAG(memory), NULL);
	if (!var || !slab || !memory)
		return -1;
	snprintf(var_dir, sizeof var_dir, "%s", var);
	snprintf(slab_path, sizeof slab_path, "%s", slab);
	snprintf(memory_fmt, sizeof memory_fmt, "%s", memory);
	if (mkdir(var_dir, 0755) != 0 && errno != EEXIST)
		return -1;
	return 0;
}

int applet_find(int argc, char **argv)
{
	enum { KEYS, KEY_COUNT };
	long opt_msk = 0;
	char *opt_val[KEY_COUNT] = { NULL };
	if (r3_getopt(argc, argv, opt_val, &opt_msk, &MOD(find)) < 0)
		return 2;
	const char *query = opt_val[KEY_query];
	if (load_lucien(opt_val[KEY_config]) != 0)
		return 1;
	const char *file = opt_val[KEY_file] ? opt_val[KEY_file] : slab_path;
	const char *dir = opt_val[KEY_dir];
	if (!query)
		return 2;
	return rag_work_query_dir(file, query, dir);
}

#undef _
#define _(s, n, t, desc) #s #n "\x01" t desc
#undef KEYS
#define KEYS \
	_(q, query, TSTR, "query string"), \
	_(n, name,  TSTR, "whose memory: cursor, nil"), \
	_(d, dir,   TSTR, "project, optional; all logs if empty"), \
	_(t, when,  TSTR, "date in the path, optional: 2026-12"), \
	_(c, config, PATH, "config.json")

APPLET(log,
       "this name's diary",
       "log -n ИМЯ -q СТРОКА [-d ПРОЕКТ] [-t ДАТА] [-c config.json]\n",
       KEYS);

#undef _
#define _(s, n, t, d) KEY_##n

int applet_log(int argc, char **argv)
{
	enum { KEYS, KEY_COUNT };
	long opt_msk = 0;
	char *opt_val[KEY_COUNT] = { NULL };

	if (r3_getopt(argc, argv, opt_val, &opt_msk, &MOD(log)) < 0)
		return 2;
	const char *query = opt_val[KEY_query];
	const char *name = opt_val[KEY_name];
	const char *dir = opt_val[KEY_dir];
	const char *when = opt_val[KEY_when];
	if (!query || !name)
		return 2;
	if (!strcmp(name, "expert") || !strcmp(name, "taburet")) {
		printf("чужой журнал в свою память не беру\n");
		fflush(stdout);
		return 0;
	}
	if (load_lucien(opt_val[KEY_config]) != 0)
		return 1;
	{
		const char *who = r3_getenv("USER");

		if (who && strcmp(who, name) != 0) {
			printf("чужое имя память не открывает\n");
			fflush(stdout);
			return 0;
		}
	}
	char file[256];
	snprintf(file, sizeof file, memory_fmt, name);
	return rag_work_query_log(file, query, dir, when);
}
