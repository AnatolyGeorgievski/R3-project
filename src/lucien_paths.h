#ifndef LUCIEN_PATHS_H
#define LUCIEN_PATHS_H

/* Места сервера. Не каталог исходников.
 * Конфиг: /etc/lucien
 * Данные: /var/lib/lucien — на Linux это роль BSD /var/db.
 */
#include <errno.h>
#include <sys/stat.h>

#define LUCIEN_ETC          "/etc/lucien"
#define LUCIEN_VAR          "/var/lib/lucien"
#define LUCIEN_MCP          LUCIEN_ETC "/mcp.json"
#define LUCIEN_INDEX        LUCIEN_ETC "/index.conf"
#define LUCIEN_MEMORY_CONF  LUCIEN_ETC "/memory.conf"
#define LUCIEN_DB           LUCIEN_VAR "/lucien.db"
#define LUCIEN_SLAB         LUCIEN_VAR "/rag.slab"
#define LUCIEN_MEMORY       LUCIEN_VAR "/memory.%s"
#define LUCIEN_ARXIV_DB     LUCIEN_VAR "/arxiv.db"
#define LUCIEN_ARXIV_STORE  LUCIEN_VAR "/arxiv.store"
#define LUCIEN_ARXIV_START  LUCIEN_VAR "/arxiv.start"
#define LUCIEN_ARXIV_SEEN   LUCIEN_VAR "/arxiv.seen"
#define LUCIEN_EPRINT_DB    LUCIEN_VAR "/eprint.db"
#define LUCIEN_EPRINT_STORE LUCIEN_VAR "/eprint.store"
#define LUCIEN_EPRINT_SEEN  LUCIEN_VAR "/eprint.seen"
#define LUCIEN_LSH          LUCIEN_VAR "/lsh.db"
#define LUCIEN_STORE_BIN    "/usr/local/bin/rag-store"

static inline void lucien_var_dir(void)
{
	if (mkdir(LUCIEN_VAR, 0755) != 0 && errno != EEXIST)
		return;
}

#endif
