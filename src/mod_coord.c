/**
 * coord — project chat / среда (пакет A, Ring-3). Applet: post | list.
 *
 * Эталон argv/KEYS: net_ubi.c · net_gpio.c · r3_mcp_applet.c (typed KEYS).
 * Вывод MCP: GString → coord_emit → printf (не fputs). Capture: net_printf.c.
 * Store: COORD_HOME/<project>/chat.jsonl · cursor.<name> · atomic next_id.
 * Ход: {"id","role","name","content":[части MCP],"timestamp"}.
 * timestamp — unix UTC, время сервера. role можно опустить: его восстанавливают из name, это роль на проекте.
 *
 * Навигация (не дублировать контракт сюда):
 *   R3-net/root/README.md
 *   R3-net/log/2026-11-23 coord.md
 *   /coord/notes/2026-11-23 ТЗ · mod_coord · контракт MVP.md
 *   /coord/notes/2026-11-23 ТЗ · среда общения.md
 *
 * Открыто: config/manifest/index · линк netd · json_escape общий · cursor-гонки.
 * Ready/callfile: touch COORD_HOME/<p>/ready после post (сигнал трею/шлюзу → Qwen).
* Не здесь: трей/шлюз, admin UI, планирование.
 */
/**
 * Журнал — одна строка на сообщение:
 *   {"id","role","name","content":[ часть, ... ],"timestamp"}
 * timestamp — целое unix UTC, часы сервера в момент записи.
 * role опционален. Нет поля — роль берётся из name: это роль участника на проекте.
 * Части — блоки MCP:
 *   {"type":"text","text"}
 *   {"type":"image","data","mimeType"}
 *   {"type":"resource_link","uri","name","mimeType"}
 * resource_link и есть файл. В чате uri — <uuid>.<ext>.
 * Полный адрес собирается приставкой coord://ЧАТ/file/. Каталог files/ в uri не входит.
 * В text метка [имя](uuid.ext) и ![имя](uuid.ext) — то же имя.
 * Имя участника стоит рядом с role. Список человеку — yaml-ish.
 * Метка времени у входящего хода — отдельное поле, не текст сообщения.
 *
 * $COORD_HOME/
 * ├── index.jsonl                 # кэш чатов; нет файла или рассинхрон — обход каталогов
 * └── <chat>/                     # имя проекта или uuid
 *     ├── info.json
 *     ├── chat.jsonl
 *     ├── cursor.<name>           # позиция чтения list
 *     ├── files/
 *     │   ├── <uuid>.<ext>
 *     │   └── index.jsonl         # исходное имя и content-type
 *     ├── tools/
 *     │   └── <tool_call_id>.json
 *     └── compaction/
 *         ├── index.jsonl
 *         └── <seg>.jsonl.gz



Системные гарантии (POSIX)

• Имена файлов: Использование строго uuid_unparse_lower(u, out) (36 байт + \0) гарантирует отсутствие коллизий, 
валидность символов для любой ФС и защиту от инъекций в пути. Оригинальное имя файла и Content-Type хранятся 
в JSON-записи сообщения или в files/index.jsonl.
• Блокировки: На каждый чат достаточно flock() на файл info.json при записи (append в chat.jsonl или ротации в compaction/), 
чтобы избежать гонок между потоками/воркерами.
• Атомарность: Перезапись info.json и index.jsonl делается через запись в <file>.tmp.<pid> -> fsync() -> rename().

```c
    char uuid_str[38]; // 36 символов + '\0'
    // Генерируем случайный UUIDv4
    uuid_generate_random(u);
    // Преобразуем в строку в нижнем регистре
    uuid_unparse_lower(u, uuid_str);
    printf("UUID: %s\n", uuid_str);
```
*/

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <fcntl.h>
#include <unistd.h>
#include <dirent.h>
#include <sys/stat.h>
#include <time.h>
#include <uuid/uuid.h>

#include <glib.h>
#include "r3_module.h"
#include "r3_runtime.h"
#include "iot_objects.h"
#include "r3_mcp.h"
#include "http.h"
#include "h128.h"
#include "hmac.h"
#include "json.h"
#include "project_config.h"

/*! \defgroup chat_msg Chat message functions
"anyOf": [
	{ "$ref": "#/$defs/TextContent" },
	{ "$ref": "#/$defs/ImageContent" },
	{ "$ref": "#/$defs/AudioContent" },
	{ "$ref": "#/$defs/ToolUseContent" },
	{ "$ref": "#/$defs/ToolResultContent" },
	{ "$ref": "#/$defs/ResourceLink" },
	{ "$ref": "#/$defs/EmbeddedResource" }
  ]
*/
//! \{
static inline void msg_append_comma(GString *buf) {
	if (buf->str[buf->len-2] == ']' && buf->str[buf->len-1] == '}') {
		g_string_truncate(buf, buf->len-2);
		if (buf->str[buf->len-1] != '[') g_string_append_c(buf, ',');
	}
}

static GString *msg_line(GString *buf, uint32_t id, uint32_t timestamp,	const char *role, const char *name)
{
	g_string_append_printf(buf, "{\"id\":%u,\"ts\":%u", id, timestamp);
	if (role && role[0]) 
		g_string_append_printf(buf, ",\"role\":\"%s\"", role);
	if (name && name[0]) 
		g_string_append_printf(buf, ",\"name\":\"%s\"", name);
	g_string_append(buf, ",\"content\":[]}");
	return buf;
}

static GString *json_base64(GString *buf, uint8_t *data, size_t len)
{
	size_t n = 4 * ((len + 2) / 3);
	uint8_t *tmp = g_malloc(n + 1);
	uint8_t *end = base64_enc(tmp, data, (int)len);
	g_string_append_c(buf, '"');
	g_string_append_len(buf, (char *)tmp, end - tmp);
	g_string_append_c(buf, '"');
	g_free(tmp);
	return buf;
}

static GString *msg_append_text(GString *buf, const char *text, size_t len)
{
	msg_append_comma(buf);
	g_string_append(buf, "{\"type\":\"text\",\"text\":");
	buf = json_escape(buf, text, len);
	g_string_append(buf, "}]}");
	return buf;
}
/**
 * @brief Добавить блок данных в сообщение
 * @param buf буфер для записи сообщения
 * @param type тип данных "audio", "image"
 * @param mimeType mime type данных, например "audio/wav", "image/jpeg", "image/png"
 * @param data данные кодируются Base64
 * @param len длина данных
 * @return указатель на буфер
 */
static GString *msg_append_blob(GString *buf, const char *type, const char *mimeType, uint8_t* data, size_t len)
{
	msg_append_comma(buf);
	g_string_append_printf(buf, "{\"type\":\"%s\"", type);
	g_string_append_printf(buf, ",\"mimeType\":\"%s\"", mimeType);
	g_string_append(buf, ",\"data\":");
	buf = json_base64(buf, data, len);
	g_string_append(buf, "}]}");
	return buf;
}

static GString *msg_append_uri(GString *buf, const char *name, const char *mimeType, const char* ref)
{
	msg_append_comma(buf);
	g_string_append_printf(buf, "{\"type\":\"resource_link\",\"name\":\"%s\"", name ? name : "");
	g_string_append_printf(buf, ",\"mimeType\":\"%s\"", mimeType ? mimeType : "");
	g_string_append_printf(buf, ",\"uri\":\"%s\"", ref ? ref : "");
	g_string_append(buf, "}]}");
	return buf;
}

// \}


#undef _
#define _(s, n, t, desc) #s #n "\x01" t desc
#define T(msk, n) ((msk) & (1uL << (KEY_##n)))

#undef KEYS
#define KEYS \
	_(p, project, TSTR, "project id"), \
	_(r, role,    TSTR, "OpenAI role"), \
	_(n, name,    TSTR, "species / OpenAI name"), \
	_(c, content, TSTR, "message content"), \
	_(i, id,      UINT, "list from id"), \
	_(l, limit,   UINT, "list page size"), \
	_(f, file,    TSTR, "path of a file to load"), \
	_(C, config,  PATH, "config.json")

APPLET(coord,
       "project chat / environment server (Ring-3)",
       "coord post -p PROJECT -r ROLE -n NAME -c CONTENT\n"
       "coord list -p PROJECT [-n NAME] [-i ID] [-l N]\n"
       "coord ready -p PROJECT   # touch callfile (wake signal)\n"
       "coord file -p PROJECT -f PATH   # md, pdf, jpeg, png, gif, webp\n"
       "coord files -p PROJECT\n",
       KEYS);

#undef _
#define _(s, n, t, d) KEY_##n
#define MOD(n) __r3_mod_##n

#define COORD_FILE_MAX (8u * 1024u * 1024u) // 8MB

// глобальная переменная для хранения домашней директории проекта
static char coord_home_buf[512] = "";
static const char *coord_home = NULL;
static JsonNode *coord_cfg = NULL;
static int coord_home_fd = -1;
static GQuark coord_dom = 0;

/* ---- A. projects в памяти; push с головы атомарно ---- */
typedef struct coord_project coord_project_t;
struct coord_project {
	struct coord_project *next;
	GQuark name_id;
	volatile uint32_t next_id;	/* следующий свободный id; старт 1 */
};

static volatile coord_project_t * g_projects = NULL;// вершина стека проектов


static inline coord_project_t *coord_project_id_find(GQuark name_id) {
	coord_project_t *p = (coord_project_t *)g_projects;
	for (; p; p = p->next) {
		if (p->name_id == name_id) break;
	}
	return p;
}


static uint32_t coord_jsonl_max_id(const char *project_jsonl);
/**
 * @brief Найти проект на стеке проектов или создать новую запись на вершине стека
 * @param name имя проекта
 * @return указатель на проект
 */
__attribute__((nonnull(1)))
static coord_project_t *coord_project_get(const char *name)
{
	GQuark name_id = g_quark_from_string(name);
	coord_project_t *p = coord_project_id_find(name_id);
	if (p)
		return p;
	p = g_slice_new0(coord_project_t);
	p->name_id = name_id;
	p->next_id = 1;
	atomic_list_push((volatile void**)&g_projects, (List_t*)p);
	/* два вызова могут оба не найти имя и оба положить запись.
	 * поиск возвращает вершину стека. */
	return p;
}

static int coord_paths(const char *project, char *dir, size_t dsz,
		       char *jsonl, size_t jsz)
{
	const char *home = coord_home && coord_home[0] ? coord_home : ".";
	if (!project || !project[0])
		return -1;
	if (snprintf(dir, dsz, "%s/%s", home, project) >= (int)dsz)
		return -1;
	if (snprintf(jsonl, jsz, "%s/chat.jsonl", dir) >= (int)jsz)
		return -1;
	return 0;
}

/**
 * @brief Создать сообщение для чата в формате json
 * @param buf буфер для записи сообщения
 * @param id id сообщения
 * @param role роль (user или assistant)
 * @param name имя 
 * @param content содержимое сообщения
 * @param len длина сообщения в байтах
 */
static void coord_msg_append(GString *buf, uint32_t id, const char *role,
			     const char *name, const char *content, size_t len)
{
	if (!content)
		len = 0;
	else if (len == (size_t)-1)
		len = strlen(content);
	msg_line(buf, id, (uint32_t)time(NULL), role && role[0] ? role : NULL, name);
	msg_append_text(buf, content ? content : "", len);
}

static int coord_cursor_path(const char *dir, const char *name,
			     char *out, size_t osz)
{
	if (!name || !name[0])
		return -1;
	if (snprintf(out, osz, "%s/cursor.%s", dir, name) >= (int)osz)
		return -1;
	return 0;
}

static long coord_cursor_get(const char *dir, const char *name)
{
	char path[512];
	char buf[32];
	if (coord_cursor_path(dir, name, path, sizeof path) != 0)
		return 0;
	FILE *fp = fopen(path, "r");
	if (!fp)
		return 0;
	long v = 0;
	if (fgets(buf, sizeof buf, fp))
		v = strtol(buf, NULL, 10);
	fclose(fp);
	return v;
}

/* id в начале строки jsonl: {"id":N,…} — без scanf */
static inline uint32_t coord_line_id(const char *line)
{
	if (_strncmp(line, "{\"id\":", 6) != 0)	return 0;
	return _strtoul(line + 6, NULL, 10);
}

static void coord_cursor_set(const char *dir, const char *name, long id)
{
	char path[512];
	if (coord_cursor_path(dir, name, path, sizeof path) != 0)
		return;
	FILE *fp = fopen(path, "w");
	if (!fp)
		return;
	fprintf(fp, "%ld\n", id);
	fclose(fp);
}

/* stdout applet → MCP только через printf (net_printf 4KiB); куски — один текст */
static void coord_emit(const GString *out)
{
	const char *p;
	size_t left;

	if (!out || !out->len)
		return;
	p = out->str;
	left = out->len;
	while (left) {
		size_t n = left > 4000 ? 4000 : left;
        // TODO другой способ разбивки, по предложениям или целым строкам. Новая запись - новое сообщение, лучше вообще не допускать длинных сообщений, возвращать ошибку
		printf("%.*s", (int)n, p);
		p += n;
		left -= n;
	}
}

/**
 * @brief Найти максимальный id в jsonl файле проекта
 * @param project_jsonl путь к чату проекта
 * @return максимальный id
 * @note ограничение на длину сообщения 4096 байт
 * @note при записи может нарушаться последовательность id
 */
static uint32_t coord_jsonl_max_id(const char *project_jsonl)
{
	FILE *fp = fopen(project_jsonl, "r");
	if (!fp) return 0;
	char buf[4096];// ограничение на длину сообщения	
	uint32_t max = 0;
	while (fgets(buf, sizeof buf, fp)) {
		uint32_t id = coord_line_id(buf);
		if (id > max) max = id;
	}
	fclose(fp);
	return max;
}

/* C. post: atomic id + GString + один fwrite в jsonl; ответ — один emit */
/* callfile внимания: mtime ready — сигнал слушателю (трей / шлюз → Qwen) */
static int coord_ready_touch(int dirfd, const char *project)
{
	int chat, fd;

	if (dirfd < 0 || !project || !project[0])
		return 1;
	if (mkdirat(dirfd, project, 0755) != 0 && errno != EEXIST)
		return 1;
	chat = openat(dirfd, project, O_RDONLY | O_DIRECTORY);
	if (chat < 0)
		return 1;
	fd = openat(chat, "ready", O_WRONLY | O_CREAT | O_TRUNC, 0644);
	close(chat);
	if (fd < 0)
		return 1;
	dprintf(fd, "project=%s\n", project);
	close(fd);
	return 0;
}

int coord_ready(const char *project)
{
	GString *out = g_string_sized_new(128);
	int rc = coord_ready_touch(coord_home_fd, project);

	if (rc == 0)
		g_string_append(out, "  status: ok\n  ready: touched\n");
	else
		g_string_append(out, "  status: fail\n  ready: error\n");
	coord_emit(out);
	g_string_free(out, 1);
	return rc;
}
static uint32_t coord_take_id(const char *project, const char *jsonl)
{
	coord_project_t *proj = coord_project_get(project);
	uint32_t need = coord_jsonl_max_id(jsonl) + 1;

	if (proj->next_id < need)
		proj->next_id = need;
	return (uint32_t)atomic_fetch_add((volatile int *)&proj->next_id, 1);
}

static int coord_line_commit(const char *project, const char *jsonl, GString *line)
{
	FILE *fp;
	size_t w;
	char uri[160];

	g_string_append_c(line, '\n');
	fp = fopen(jsonl, "a");
	if (!fp)
		return 1;
	w = fwrite(line->str, 1, line->len, fp);
	fclose(fp);
	if (w != line->len)
		return 1;
	(void)coord_ready_touch(coord_home_fd, project);
	if (snprintf(uri, sizeof uri, "coord://%s/journal", project) < (int)sizeof uri)
		(void)mcp_notify_resource(uri);
	return 0;
}

/**
 * @brief Добавить сообщение в проект
 * @param project имя проекта
 * @param role роль user или assistant
 * @param name имя пользователя или assistant
 * @param content содержимое сообщения
 * @return 0 если сообщение добавлено, 1 если ошибка
 */
__attribute__((nonnull(1)))
int coord_post(const char *project, const char *role,
	       const char *name, const char *content)
{
	char dir[512], jsonl[576];
	if (coord_paths(project, dir, sizeof dir, jsonl, sizeof jsonl) != 0)
		return 1;
	int rc = mkdirat(coord_home_fd, project, 0755);
	if (rc != 0 && errno != EEXIST)
		return rc;

	uint32_t id = coord_take_id(project, jsonl);

	GString *line = g_string_sized_new(512);
	GString *out = g_string_sized_new(512);
	coord_msg_append(line, id, role, name, content, content ? strlen(content) : 0);
	g_string_append_c(line, '\n');

	FILE *fp = fopen(jsonl, "a");
	rc = 1;
	if (fp) {
		size_t w = fwrite(line->str, 1, line->len, fp);
		fclose(fp);
		if (w == line->len) {// на завершение записи
			if (name && name[0])
				coord_cursor_set(dir, name, id);
			g_string_append(out, "  status: ok\n  message: ");
			g_string_append_len(out, line->str,
					   line->len ? line->len - 1 : 0);
			g_string_append_c(out, '\n');
			coord_emit(out);
			(void)coord_ready_touch(coord_home_fd, project);
			{
				char uri[160];
				if (snprintf(uri, sizeof uri, "coord://%s/journal", project) < (int)sizeof uri)
					(void)mcp_notify_resource(uri);
			}
			rc = 0;
		}
	}
	g_string_free(out, 1);
	g_string_free(line, 1);
	return rc;
}

/* D. list — фильтр по id; весь YAML-ish ответ в одном GString → emit */
int coord_list(const char *project, const char *name,
	       const char *from_id, int limit)
{
	char dir[512], jsonl[576];
	if (coord_paths(project, dir, sizeof dir, jsonl, sizeof jsonl) != 0)
		return 1;

	long after = 0;
	if (from_id && from_id[0])
		after = strtol(from_id, NULL, 10);
	else if (name && name[0])
		after = coord_cursor_get(dir, name);

	if (limit < 1)
		limit = 32;

	GString *out = g_string_sized_new(512);
	g_string_append(out, "  status: ok\n  messages:\n");

	FILE *fp = fopen(jsonl, "r");
	if (!fp) {
		coord_emit(out);
		g_string_free(out, 1);
		return 0;
	}

	/* строка журнала может нести base64; fgets на 4 КиБ режет её пополам */
	GString *row = g_string_sized_new(256);
	long last = after;
	int got = 0;
	int c;
	while (got < limit) {
		long id;
		g_string_truncate(row, 0);
		while ((c = fgetc(fp)) != EOF && c != '\n') {
			if (c != '\r')
				g_string_append_c(row, (char)c);
		}
		if (row->len == 0 && c == EOF)
			break;
		id = coord_line_id(row->str);
		if (id <= after)
			continue;
		g_string_append(out, "    - ");
		g_string_append_len(out, row->str, row->len);
		g_string_append_c(out, '\n');
		last = id;
		got++;
	}
	g_string_free(row, 1);
	fclose(fp);

	if (name && name[0] && got > 0)
		coord_cursor_set(dir, name, last);
	coord_emit(out);
	g_string_free(out, 1);
	return 0;
}

static int coord_token_ok(const char *s)
{
	if (!s || !s[0] || strlen(s) > 64)
		return 0;
	for (const char *p = s; *p; p++) {
		unsigned char c = (unsigned char)*p;
		if (g_ascii_isalnum(c) || c == '_' || c == '-')
			continue;
		return 0;
	}
	return 1;
}

static int coord_fname_ok(const char *name)
{
	size_t n;
	if (!name || !(n = strlen(name)) || n > 128 || strchr(name, '/') || strstr(name, ".."))
		return 0;
	for (const char *p = name; *p; p++) {
		unsigned char c = (unsigned char)*p;
		if (g_ascii_isalnum(c) || c == '.' || c == '_' || c == '-')
			continue;
		return 0;
	}
	return strchr(name, '.') != NULL;
}

static const char *coord_mime_of(const char *name)
{
	int ct = -1;
	const char *mime;

	if (!name)
		return NULL;
	mime = http_mime_type_guess(name, &ct);
	if (ct < 0)
		return NULL;
	return mime;
}

static int coord_file_add(const char *project, const char *src)
{
	char dir[512], jsonl[576], files[576], dest[640], index[640], tmp[640];
	const char *base, *mime;
	FILE *in, *out, *idx, *old;
	unsigned char *buf = NULL;
	size_t len = 0, n;
	h128_t dig;
	char hex[33];
	char line[1024];
	char key[160];
	char stored[80];
	GString *rep;
	int rc = 1;

	if (!coord_token_ok(project))
		return 1;
	base = src ? strrchr(src, '/') : NULL;
	base = base ? base + 1 : src;
	if (!coord_fname_ok(base) || !(mime = coord_mime_of(base)))
		return 1;
	if (coord_paths(project, dir, sizeof dir, jsonl, sizeof jsonl) != 0)
		return 1;
	if ((rc = mkdirat(coord_home_fd, project, 0755)) != 0 && errno != EEXIST)
		return rc;
	if (snprintf(files, sizeof files, "%s/files", project) >= (int)sizeof files)
		return 1;
	if ((rc = mkdirat(coord_home_fd, files, 0755)) != 0 && errno != EEXIST)
		return rc;
	if (snprintf(files, sizeof files, "%s/files", dir) >= (int)sizeof files)
		return 1;
	{
		uuid_t u;
		char id[37];
		const char *dot = strrchr(base, '.');

		if (!dot || strlen(dot) > 8)
			return 1;
		uuid_generate_random(u);
		uuid_unparse_lower(u, id);
		if (snprintf(stored, sizeof stored, "%s%s", id, dot) >= (int)sizeof stored)
			return 1;
		if (snprintf(dest, sizeof dest, "%s/%s", files, stored) >= (int)sizeof dest)
			return 1;
	}
	in = fopen(src, "rb");
	if (!in)
		return 1;
	if (fseek(in, 0, SEEK_END) != 0) {
		fclose(in);
		return 1;
	}
	off_t sz = ftello(in);
	if (sz < 0 || (size_t)sz > COORD_FILE_MAX) {
		fclose(in);
		return 1;
	}
	fseeko(in, 0, SEEK_SET);
	if (sz && !(buf = malloc((size_t)sz))) {
		fclose(in);
		return 1;
	}
	while (len < (size_t)sz && (n = fread(buf + len, 1, (size_t)sz - len, in)) > 0)
		len += n;
	fclose(in);
	if (len != (size_t)sz) {
		free(buf);
		return 1;
	}
	h128(buf, len, &dig);
	h128_hex(&dig, hex);
	out = fopen(dest, "wb");
	if (!out) {
		free(buf);
		return 1;
	}
	if (len && fwrite(buf, 1, len, out) != len) {
		fclose(out);
		free(buf);
		return 1;
	}
	fclose(out);

	snprintf(index, sizeof index, "%s/index.jsonl", files);
	snprintf(tmp, sizeof tmp, "%s/index.jsonl.tmp", files);
	snprintf(key, sizeof key, "\"name\":\"%s\"", base);
	old = fopen(index, "r");
	idx = fopen(tmp, "w");
	if (!idx) {
		if (old)
			fclose(old);
		free(buf);
		return 1;
	}
	if (old) {
		while (fgets(line, sizeof line, old)) {
			if (strstr(line, key))
				continue;
			fputs(line, idx);
		}
		fclose(old);
	}
	fprintf(idx, "{\"name\":\"%s\",\"file\":\"%s\",\"mime\":\"%s\",\"doc\":\"%s\",\"bytes\":%zu}\n",
		base, stored, mime, hex, len);
	fclose(idx);
	if (rename(tmp, index) != 0) {
		free(buf);
		return 1;
	}

	{
		uint32_t id = coord_take_id(project, jsonl);
		GString *msg = g_string_sized_new(len + 256);

		msg_line(msg, id, (uint32_t)time(NULL), NULL, NULL);
		msg_append_uri(msg, base, mime, stored);
		if (!strncmp(mime, "image/", 6) && strcmp(mime, "image/svg+xml") != 0)
			msg_append_blob(msg, "image", mime, buf, len);
		else if (!strncmp(mime, "audio/", 6))
			msg_append_blob(msg, "audio", mime, buf, len);
		else if (!strncmp(mime, "text/", 5)
			 || !strcmp(mime, "image/svg+xml")
			 || !strcmp(mime, "application/json")
			 || !strcmp(mime, "application/javascript")
			 || !strcmp(mime, "application/xml"))
			msg_append_text(msg, (const char *)buf, len);
		free(buf);
		if (coord_line_commit(project, jsonl, msg) != 0) {
			g_string_free(msg, 1);
			return 1;
		}
		rep = g_string_sized_new(msg->len + 128);
		g_string_append_printf(rep, "  status: ok\n  name: %s\n  file: %s\n  mark: [%s](%s)\n  mime: %s\n  doc: %s\n  bytes: %zu\n  uri: coord://%s/file/%s\n  message: ",
				       base, stored, base, stored, mime, hex, len, project, stored);
		g_string_append_len(rep, msg->str, msg->len ? msg->len - 1 : 0);
		g_string_append_c(rep, '\n');
		coord_emit(rep);
		g_string_free(rep, 1);
		g_string_free(msg, 1);
	}
	{
		char uri[256];
		if (snprintf(uri, sizeof uri, "coord://%s/file/%s", project, stored) < (int)sizeof uri)
			(void)mcp_notify_resource(uri);
	}
	rc = 0;
	return rc;
}

static int coord_files_list(const char *project)
{
	char dir[512], jsonl[576], index[640];
	FILE *fp;
	char line[1024];
	GString *out;

	if (!coord_token_ok(project))
		return 1;
	if (coord_paths(project, dir, sizeof dir, jsonl, sizeof jsonl) != 0)
		return 1;
	if (snprintf(index, sizeof index, "%s/files/index.jsonl", dir) >= (int)sizeof index)
		return 1;
	out = g_string_sized_new(256);
	g_string_append(out, "  status: ok\n  files:\n");
	fp = fopen(index, "r");
	if (fp) {
		while (fgets(line, sizeof line, fp)) {
			size_t n = strlen(line);
			while (n && (line[n - 1] == '\n' || line[n - 1] == '\r'))
				n--;
			g_string_append(out, "    - ");
			g_string_append_len(out, line, n);
			g_string_append_c(out, '\n');
		}
		fclose(fp);
	}
	coord_emit(out);
	g_string_free(out, 1);
	return 0;
}

int applet_coord(int argc, char **argv)
{
//	(void)r3_project_dtree_seed(); -- george убрал 2026-12-16
	enum { KEYS, KEY_COUNT };
	long  opt_msk = 0;
	char *opt_val[KEY_COUNT] = { NULL };

	/* MCP ставит флаги перед операндом: coord -p default list.
	 * CLI оставляет подкоманду первой: coord list -p default.
	 * Подкоманду ищем среди argv, r3_getopt сам пропускает операнд. */
	if (argc < 2)
		return -1;
	int ai;
	const char *cmd = NULL;
	for (ai = 1; ai < argc; ai++) {
		if (!argv[ai] || argv[ai][0] == '-')
			continue;
		if (!strcmp(argv[ai], "post") || !strcmp(argv[ai], "list") ||
		    !strcmp(argv[ai], "ready") || !strcmp(argv[ai], "file") ||
		    !strcmp(argv[ai], "files")) {
			cmd = argv[ai];
			break;
		}
	}
	if (!cmd)
		return -1;
	int opt_id;
	if (argv[1] && argv[1][0] != '-')
		opt_id = r3_getopt(argc - 1, argv + 1, opt_val, &opt_msk, &MOD(coord));
	else
		opt_id = r3_getopt(argc, argv, opt_val, &opt_msk, &MOD(coord));
	if (opt_id < 0)
		return -1;

	const char *project = T(opt_msk, project) ? opt_val[KEY_project] : NULL;
	const char *role    = T(opt_msk, role)    ? opt_val[KEY_role]    : NULL;
	const char *name    = T(opt_msk, name)    ? opt_val[KEY_name]    : NULL;
	const char *content = T(opt_msk, content) ? opt_val[KEY_content] : NULL;
	const char *id      = T(opt_msk, id)      ? opt_val[KEY_id]      : NULL;
	int limit = T(opt_msk, limit) && opt_val[KEY_limit]
		? (int)strtoul(opt_val[KEY_limit], NULL, 10) : 32;

	const char *file = T(opt_msk, file) ? opt_val[KEY_file] : NULL;
	if (!strcmp(cmd, "files"))
		return coord_files_list(project);
	if (!strcmp(cmd, "file"))
		return coord_file_add(project, file);
	if (cmd[0] == 'p')
		return coord_post(project, role, name, content);
	if (cmd[0] == 'l')
		return coord_list(project, name, id, limit);
	if (cmd[0] == 'r')
		return coord_ready(project);
	return -1;
}

static GString *coord_file_read(GString *pdu, const char *uri, const char *proj,
				const char *name, GError **error)
{
	char path[640];
	unsigned char *buf = NULL;
	FILE *fp;
	off_t sz;
	size_t len = 0, n;
	const char *mime;
	if (!name[0] || strchr(name, '/') || strstr(name, "..")) {
		if (error)
			*error = g_error_new_literal(coord_dom, MCP_ERR_INVALID_PARAMS, "bad file name");
		return NULL;
	}
	if (snprintf(path, sizeof path, "%s/%s/files/%s", coord_home, proj, name) >= (int)sizeof path) {
		if (error)
			*error = g_error_new_literal(coord_dom, MCP_ERR_INVALID_PARAMS, "path too long");
		return NULL;
	}
	fp = fopen(path, "rb");
	if (!fp) {
		if (error)
			*error = g_error_new_literal(coord_dom, MCP_ERR_INVALID_PARAMS, "resource not found");
		return NULL;
	}
	struct stat st;
	if (fstat(fileno(fp), &st) != 0 || st.st_size < 0 || st.st_size > 8 * 1024 * 1024) {
		fclose(fp);
		if (error)
			*error = g_error_new_literal(coord_dom, MCP_ERR_INVALID_PARAMS, "file too large");
		return NULL;
	}
	sz = st.st_size;
	buf = g_malloc((size_t)sz + 1);
	if (!buf) {
		fclose(fp);
		return NULL;
	}
	while (len < (size_t)sz && (n = fread(buf + len, 1, (size_t)sz - len, fp)) > 0)
		len += n;
	fclose(fp);
	buf[len] = 0;
	int ct = 0;
	mime = http_mime_type_guess(name, &ct);
	if (!strncmp(mime, "text/", 5))
		pdu = mcp_contents_text(pdu, uri, mime, (char *)buf);
	else
		pdu = mcp_contents_blob(pdu, uri, mime, buf, len);
	g_free(buf);
	return pdu;
}

/**
 * @brief Чтение ресурса по URI coord://PROJECT/journal или coord://PROJECT/file/NAME
 * @param pdu буфер для заполнения 
 * @param uri URI ресурса
 * @param error Ошибка загрузки данных
 * @return PDU с данными ресурса
 */
static GString *coord_scheme(GString *pdu, const char *uri, GError **error)
{
	const char *rest = uri + 8;
	const char *slash = strchr(rest, '/');
	char proj[80], path[640];
	size_t plen;
	char *text = NULL;
	size_t len = 0;
	if (!slash) {
		if (error)
			*error = g_error_new_literal(coord_dom, MCP_ERR_INVALID_PARAMS,
				"coord uri: expect coord://PROJECT/journal or /file/NAME");
		return NULL;
	}
	plen = (size_t)(slash - rest);
	if (plen == 0 || plen >= sizeof proj || memchr(rest, '.', plen) || memchr(rest, '/', plen)) {
		if (error)
			*error = g_error_new_literal(coord_dom, MCP_ERR_INVALID_PARAMS, "bad project in coord uri");
		return NULL;
	}
	memcpy(proj, rest, plen);
	proj[plen] = 0;
	if (strncmp(slash, "/file/", 6) == 0)
		return coord_file_read(pdu, uri, proj, slash + 6, error);
	if (strcmp(slash, "/journal") != 0) {
		if (error)
			*error = g_error_new_literal(coord_dom, MCP_ERR_INVALID_PARAMS,
				"coord uri: expect coord://PROJECT/journal or /file/NAME");
		return NULL;
	}
	{
		char dir[512];
		if (coord_paths(proj, dir, sizeof dir, path, sizeof path) != 0) {
			if (error)
				*error = g_error_new_literal(coord_dom, MCP_ERR_INVALID_PARAMS, "path too long");
			return NULL;
		}
	}
	if (!g_file_get_contents(path, &text, &len, NULL)) {
		text = g_strdup("");
		len = 0;
	}
	pdu = mcp_contents_text(pdu, uri, "application/x-ndjson", text);
	g_free(text);
	return pdu;
}

static void coord_load_one(const char *name)
{
	char dir[512], jsonl[576];
	coord_project_t *p;

	if (!name || !name[0] || name[0] == '.')
		return;
	if (coord_paths(name, dir, sizeof dir, jsonl, sizeof jsonl) != 0)
		return;
	p = coord_project_get(name);
	p->next_id = coord_jsonl_max_id(jsonl) + 1;
}

static void coord_load_chats(void)
{
	char index[512];
	FILE *fp;
	int fd;
	DIR *dir;
	struct dirent *de;

	if (coord_home_fd < 0)
		return;
	snprintf(index, sizeof index, "%s/index.jsonl", coord_home);
	fp = fopen(index, "r");
	if (fp) {
		char line[256];
		while (fgets(line, sizeof line, fp)) {
			char *s = line;
			char *name;
			size_t n;
			while (*s == ' ' || *s == '\t')
				s++;
			name = strstr(s, "\"name\":\"");
			if (name) {
				name += 8;
				n = strcspn(name, "\"");
			} else {
				name = s;
				n = strcspn(name, " \t\r\n");
			}
			if (n == 0 || n >= 80)
				continue;
			name[n] = 0;
			coord_load_one(name);
		}
		fclose(fp);
		return;
	}
	fd = dup(coord_home_fd);
	if (fd < 0)
		return;
	dir = fdopendir(fd);
	if (!dir) {
		close(fd);
		return;
	}
	while ((de = readdir(dir))) {
		struct stat st;
		if (de->d_name[0] == '.')
			continue;
		if (fstatat(coord_home_fd, de->d_name, &st, 0) != 0 || !S_ISDIR(st.st_mode))
			continue;
		coord_load_one(de->d_name);
	}
	closedir(dir);
}

static void coord_scheme_init(void) __attribute__((constructor));
static void coord_scheme_init(void) {
	char found[512];
	char *content = NULL;
	size_t length = 0;
	const char *path;
	const char *home = NULL;
	GSList *coord;

	path = project_config_file(found, sizeof found, NULL);
	if (path && g_file_get_contents(path, &content, &length, NULL)) {
		coord_cfg = json_value_end(content, content + length, NULL, NULL);
		g_free(content);
		if (coord_cfg && (coord_cfg->type == JSON_OBJECT || coord_cfg->type == JSON_ARRAY)) {
			coord = json_get_array(coord_cfg->value.list, g_quark_from_string("coord"));
			home = json_get_string(coord, g_quark_from_string("home"), NULL);
		}
	}
	if (!home || !home[0]) {
		fprintf(stderr, "coord: нет coord.home в config.json\n");
		coord_home_fd = -1;
		coord_home = "";
	} else {
		snprintf(coord_home_buf, sizeof coord_home_buf, "%s", home);
		coord_home = coord_home_buf;
		if (mkdir(coord_home, 0755) != 0 && errno != EEXIST)
			coord_home_fd = -1;
		else
			coord_home_fd = open(coord_home, O_RDONLY | O_DIRECTORY);
	}
	mcp_scheme_add("coord://", coord_scheme);
	coord_dom = g_quark_from_static_string("mcp");
	coord_load_chats();
	{
		coord_project_t *d = coord_project_id_find(g_quark_from_string("default"));
		fprintf(stderr, "coord: home %s fd %d default next_id %u\n",
			coord_home, coord_home_fd, d ? d->next_id : 0);
	}
}
MODULE_MAIN(applet_coord);
