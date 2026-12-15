#ifndef RAG_WORK_H
#define RAG_WORK_H

#include "glib.h"
#include "rag_slab.h"
#include <stdint.h>

/* Рабочий конец. Корзины сюда не входят.
 * Файл RAGB: заголовок 64 байта, затем один блок BF16,
 * затем таблица смещений имён и сами имена.
 * Вектор i — с i * 1024. Имена нужны только когда id уже выбран.
 */

struct rag_build {
	GString *vecs;
	GString *names;
	GString *offs;
	uint32_t count;
	uint32_t dim;
};

/* b и v не NULL. name не NULL. dim записи — 1024. */
void rag_build_begin(struct rag_build *b, uint32_t dim);
/* 0 — плита разобрана в b. Файла нет или magic не RAGB — -1. */
int rag_build_load(struct rag_build *b, const char *path);
/* Снимает записи, чьё имя равно path до перевода строки. Вектора не эмбеддит. */
void rag_build_omit_path(struct rag_build *b, const char *path);
/* Снимает записи, чей путь лежит в каталоге dir. Вектора не эмбеддит. */
void rag_build_omit_dir(struct rag_build *b, const char *dir);
/* Оставляет записи только этого каталога. Чужой путь из памяти имени уходит. */
void rag_build_keep_dir(struct rag_build *b, const char *dir);
/* text не NULL. В плиту кладётся не длиннее 1500 байт, после имени. */
void rag_build_add(struct rag_build *b, const char *name, const char *text, const float *v);
int rag_build_write(struct rag_build *b, const char *path);
void rag_build_end(struct rag_build *b);

/* file и q не NULL. Печатает путь и счёт.
 * dir не NULL: в счёт входят только записи этого каталога.
 * Каталог может быть хвостом абсолютного пути: godminer/docs
 * совпадает с /home/george/godminer/docs/файл.
 */
int rag_work_query(const char *file, const char *q);
int rag_work_query_dir(const char *file, const char *q, const char *dir);
/* Дневник: все записи в косинусе. bucket — предварительный отбор, здесь он выключен.
 * dir и when могут быть NULL. when ищется в пути: 2026, 2026-12, 2026-12-15. */
int rag_work_query_log(const char *file, const char *q, const char *dir, const char *when);
int rag_path_in_dir(const char *path, size_t n, const char *dir);

#endif
