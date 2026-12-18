#include <stdint.h>
#include <stdio.h>
#include <errno.h>
#include <locale.h>
#include <pthread.h>
#include "json.h"
#include "proc.h"

typedef struct _MainOptions MainOptions;
struct _MainOptions {
    char *  input_file;	//!< входной 
    char * output_file;	//!< выходной файл
    char * config_file;	//!< конфигурационный файл в формате JSON: settings.json

    char * model;		//!< LLM модель в формате GGUF
    char * mmproj;		//!< проектор CLIP, SigLIP в формате GGUF
	char * manifest; 	//!< список хэшей от тензоров в одном файле

	char * serial;		//!< серийный номер устройства
    char * url;			//!< адрес в формате "http://{IP address}:{port}/{uri}"
// параметры соединения протокола RPC
	char * rpc; 		//!< перечисление IP адресов кластера ({IP address}:{port})+
	char * device;		//!< идентификатор типа устройства 
    char * worker;		//!< учетная запись для подключения к кластеру
    char * passwd;		//!< пароль
// параметры сессии
	char * API_key;		//!< ключ для подключения к кластеру, идентифицирует сессию
	char * prompt;		//!< текстовый запрос, содержащий перечисление функций

// параметры расчета 
	char* alg;			//!< алгоритм расчета хэш: sha256, xxh64, h128
    int n_gpu;			//!< число ускорителей для расчета на GPU
    int n_threads;		//!< число процессов для расчета на CPU
	int n_batch;		//!< размер пакета на GPU
	int n_ubatch;		//!< размер пакета на GPU
	int n_ctx;			//!< размер контекста 0-по умолчанию размер из модели
	int n_cache_reuse;	//!< размер кеша на GPU
	int flash_attn;		//!< использование Flash Attention
	int fa;				//!< использование Flash Attention	
	int ngl;			//!< число слоев на GPU
	int count;			//!< число кадров с нарезке
	int jinja;			//!< использование шаблонов Jinja2
//

	int all;
	int verbose;		//!< выводить информацию о прогрессе
	int version;		//!< выводить информацию о версии программы
	int overwrite;		//!< перезаписывать выходной файл

};

MainOptions options = {
	.url = "http://192.168.1.126:8080/mcp",
	.alg = "h128",// алгоритм хеширования: sha256, xxh64, h128
	.n_threads = 8,// 4 ядерный проц, выбрать автоматически
    .config_file = "config/settings.json", // настройки проекта
    .manifest = "config/mcp.json",
	.count = 0
};
static GOptionEntry entries[] =
{
  { "input",  	'i', 0, G_OPTION_ARG_FILENAME, &options.input_file,  "input  `filename`", "*.gguf"},
  { "output", 	'o', 0, G_OPTION_ARG_FILENAME, &options.output_file, "output `filename`", "*.gguf" },
  { "config", 	'c', 0, G_OPTION_ARG_FILENAME, &options.config_file, "config `filename`", "config.json" },

  { "model", 	'm', 0, G_OPTION_ARG_FILENAME, &options.model, 		 "model  `filename`", "*.gguf" },
  { "mmproj", 	'P', 0, G_OPTION_ARG_FILENAME, &options.mmproj, 	 "mmproj `filename`", "*.gguf" },
  { "manifest", 'M', 0, G_OPTION_ARG_FILENAME, &options.manifest, 	 "output `filename`", "*.manifest" },

  { "url", 		'u', 0, G_OPTION_ARG_STRING, &options.url,    "streamer URL", 	NULL },
  { "device", 	'd', 0, G_OPTION_ARG_STRING, &options.device, "device", 	NULL },
  { "worker", 	'w', 0, G_OPTION_ARG_STRING, &options.worker, "worker", 	NULL },
  { "pass", 	 0 , 0, G_OPTION_ARG_STRING, &options.passwd, "password", 	NULL },

  { "alg", 		'a', 0, G_OPTION_ARG_STRING, &options.alg,    "algorithm", NULL },
  { "ncpu", 	'n', 0, G_OPTION_ARG_INT, &options.n_threads, "CPU count", NULL },
  { "ngl", 		'g', 0, G_OPTION_ARG_INT, &options.ngl,  	  "layers on GPU", NULL },
  { "rpc", 		'R', 0, G_OPTION_ARG_INT, &options.rpc, 	  "RPC server", NULL },
  { "count", 	  0, 0, G_OPTION_ARG_INT, &options.count, 	  "num images", NULL },
  { "prompt", 	'p', 0, G_OPTION_ARG_STRING, &options.prompt, 	 "p `prompt as text`", "utf8 string" },
  
  { "all", 		'a', 0, G_OPTION_ARG_NONE, &options.all, "show all info", 	NULL },
  { "overwrite",'O', 0, G_OPTION_ARG_NONE, &options.overwrite, "overwtite output", NULL },
  { "verbose", 	'v', 0, G_OPTION_ARG_NONE, &options.verbose, "Be verbose", 	NULL },
  { "version", 	'V', 0, G_OPTION_ARG_NONE, &options.version, "program info", NULL },
  { NULL }
};

#ifndef PROJECT_CLI
#include <gtk/gtk.h>
#include "hall.h"
#include "chat.h"
#include "resource.h"
static int chat_seen;
static int status_seen;

static void chat_pick_uri(const char *uri, gpointer user)
{
    (void)user;
    if (!uri || (chat_flag & CHAT_PICK))
        return;
    snprintf(chat_pick, sizeof chat_pick, "%s", uri);
    chat_flag |= CHAT_PICK;
}

static gboolean chat_on_flag(gpointer data)
{
    Hall *hall = data;
    struct chat_res *r;
    struct chat_note *n;

    if (chat_status_seq != status_seen) {
        status_seen = chat_status_seq;
        if (chat_status[0])
            hall_post(hall, chat_status);
    }
    if (chat_seq == chat_seen)
        return TRUE;
    chat_seen = chat_seq;
    for (r = chat_resources; r; r = r->next)
        resource_add(hall_resource(hall), r->name, r->uri, r->mime);
    chat_clear(hall_chat(hall));
    for (n = chat_notes; n; n = n->next)
        chat_add(hall_chat(hall), n->from, n->when, n->text, n->flags & CHAT_MINE);
    if (hall_svg(hall)) {
        char *base = g_path_get_basename(hall_svg(hall));
        chat_add_svg(hall_chat(hall), "схема", "", base, hall_svg(hall), 0);
        g_free(base);
    }
    if (chat_flag & CHAT_FAIL)
        hall_post(hall, "чат: журнал не прочитан");
    else if (chat_flag & CHAT_EMPTY)
        hall_post(hall, "чат: пусто");
    else
        hall_post(hall, "чат прочитан");
    return TRUE;
}
#endif
#define TAG(name) g_quark_from_static_string(#name)
volatile int proc_runing = 0; //!< флаг работы процессов MCP
int main(int argc, char **argv)
{

    //	setlocale(LC_ALL, "ru_RU.UTF-8");
    setlocale(LC_ALL, "");
    setlocale(LC_NUMERIC, "C");
    GOptionContext *opt_context = g_option_context_new ("- command line interface");
    g_option_context_add_main_entries (opt_context, entries, NULL/*GETTEXT_PACKAGE*/);
    if (!g_option_context_parse (opt_context, &argc, &argv, NULL)) {
        //printf ("option parsing failed: %s\n", error->message);
        _Exit(1);
    }
    g_option_context_free (opt_context);
    if (options.version) {
        printf ("MCP project UI\n");
        return 0;
    }

    /* Загрузка конфигурации */
    char* config_content = NULL;
    char* manifest_content = NULL;
    size_t len = 0;
    if (!g_file_get_contents(options.config_file, &config_content, &len, NULL)) {
        fprintf(stderr, "config '%s' error %s\n", options.config_file, strerror(errno));
        return -1;
    }
    if (!g_file_get_contents(options.manifest, &manifest_content, &len, NULL)) {
        fprintf(stderr, "mcp '%s' error %s\n", options.manifest, strerror(errno));
        return -1;
    }
    JsonNode *config   = json_value(config_content, NULL, NULL);
    JsonNode *manifest = json_value(manifest_content, NULL, NULL);
    if (!config || !manifest) {
        return -1;
    }
    const char *mcp_url = NULL;
    const char *auth = NULL;
    const char *chat = json_get_string(config->value.list, TAG(chat), "default");
    const char *name = json_get_string(config->value.list, TAG(name), "");
    JsonNode *servers = json_object_get(manifest, g_quark_from_static_string("mcpServers"));
    if (servers && servers->type == JSON_OBJECT && servers->value.list) {
        JsonNode *srv = servers->value.list->data;
        JsonNode *headers = json_object_get(srv, g_quark_from_static_string("headers"));

        mcp_url = json_object_get_string(srv, g_quark_from_static_string("url"), NULL);
        if (headers && headers->type == JSON_OBJECT)
            auth = json_object_get_string(headers, g_quark_from_static_string("Authorization"), NULL);
    }
    ProcStart start = { .url = mcp_url, .auth = auth, .chat = chat, .name = name };

#ifndef PROJECT_CLI
    gtk_init(&argc, &argv);
    Hall *hall = hall_new();
    if (config) {
        const char *title = json_get_string(config->value.list, TAG(title), "untitled");
        hall_set_title(hall, title);
    }
    GtkWidget *window = hall_window(hall);
    gtk_widget_show_all(window);
    resource_on_pick(hall_resource(hall), chat_pick_uri, NULL);
    g_timeout_add(200, chat_on_flag, hall);

    proc_runing = 1;
    pthread_t thread;
    if (pthread_create(&thread, NULL, project_thread, &start) != 0) {
        fprintf(stderr, "pthread_create: %s\n", strerror(errno));
        return -1;
    }
    gtk_main();

    proc_runing = 0;
    pthread_join(thread, NULL);
#else
    project_thread(&start);
    chat_dump();
#endif
    /* узлы дерева отдельно, строки лежат в тексте файла */
    json_free_antistatic(config);
    json_free_antistatic(manifest);
    g_free(config_content);
    g_free(manifest_content);
    return 0;
}
