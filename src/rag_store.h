/*! \file rag_store.h — поиск log, стадия 0
 *
 * Я храню журнал одним файлом rag.store.
 * Я не кладу в него d_page_base, d_page_cap, d_page_len.
 * Повторный запрос корпус на :8081 не шлёт.
 *
 * Файл:
 *   magic[4] = "RAG2"
 *   version u32 = 1, dim u32 = 1024, nplane u32 = 64
 *   count u32, bbits u32
 *   rag_plane[64]
 *   rag_dir_record[1<<bbits]
 *   rag_vec_record[1<<bbits]
 *   тексты подряд
 *
 * Смещение рекорда i от начала плиты — i * 131072.
 * overflow — 0 или смещение следующей пары каталог+рекорд в этом же файле.
 * Число корзин 2^b. b — наименьшее, при котором 2^b * 64 >= count.
 * На 2084 это 6. На 1000000 это 14.
 *
 * Сборка: gcc -O2 -std=gnu11 -Wall -Wextra -I/home/george/R3-lib/src -o rag-store src/rag_store.c /home/george/R3-lib/src/h128.c -lm
 * Запуск: rag-store build SRC DST | rag-store query FILE СТРОКА | rag-store stage1 FILE | rag-store stage2 FILE СТРОКА | rag-store million DST | rag-store stage4 FILE | rag-store stage5 STORE page.kv | rag-store stage6
 */
#ifndef RAG_STORE_H
#define RAG_STORE_H

#include <stdint.h>

#define RAG_DIM 1024
#define RAG_NPLANE 64
#define RAG_SLOTS 64

struct rag_plane {
	float n[RAG_DIM];
};

struct rag_vec {
	uint16_t bf[RAG_DIM];
};

struct rag_vec_record {
	struct rag_vec v[RAG_SLOTS];
};

struct rag_dir_record {
	uint32_t len; /* 0..64 живых в этом рекорде */
	uint32_t pad;
	uint64_t overflow; /* 0 или смещение следующей пары */
	uint64_t sig[RAG_SLOTS];
	uint32_t text_off[RAG_SLOTS];
	uint32_t text_len[RAG_SLOTS];
};

typedef struct rag_store rag_store;

/** Я беру наименьшее b: 2^b * 64 >= nrows. 2084 → 6, 1000000 → 14. */
int rag_bbits(uint32_t nrows);

/** Я пишу 64 единичные нормали в p. Зерно 0xA5A5. Длина каждой — 1. */
void rag_planes_draw(struct rag_plane *p, uint32_t seed);

/** Бит 63−i — знак p[i] · v: единица, если произведение >= 0. Старшие b бит — корзина. */
uint64_t rag_sign(const struct rag_plane *p, const float *v);

/** Я перевожу float32 в BF16, округление к ближайшему чётному. */
uint16_t rag_f32_to_bf16(float x);

/** Я возвращаю BF16 в float32. Младшие 16 бит мантиссы — нули. */
float rag_bf16_to_f32(uint16_t h);

/** Косинус двух BF16 ширины 1024. Суммы коплю в float32. */
float rag_cosine_bf16(const uint16_t *a, const uint16_t *b);

/**
 * Я один раз читаю RAG1 по src и пишу dst.
 * RAG1: magic "RAG1", version u32, dim u32, count u32, model[64],
 * затем записи: длина пути u32, путь, длина текста u32, текст, float[dim].
 * Вектора кладу в BF16. Подпись — rag_sign. Корзина — старшие b бит.
 * :8081 я здесь не зову: вектора уже лежат в RAG1.
 * Готово, когда dst открывается и count на stderr совпадает с RAG1.
 */
int rag_store_build(const char *src, const char *dst);

/** Я отображаю файл. Корпус не эмбеддю и на :8081 не шлю.
 *  Не static: апплет find и утилита rag-store зовут её снаружи файла.
 *  path и out не NULL. Объект — g_slice, пара с rag_store_close.
 */
int rag_store_open(const char *path, rag_store **out);

/** Я закрываю отображение. s не NULL. */
void rag_store_close(rag_store *s);

/**
 * Я эмбеддю только строку q.
 * POST embedder из config.json /embedding {"content":"..."}.
 * Ответ: embedding — список из одного списка 1024 float.
 * Префикс: "Instruct: Given a query, retrieve relevant passages from the project logs that answer the query\\nQuery: ".
 * Открываю свою корзину и цепочку overflow, затем до четырёх рекордов
 * с одним перевёрнутым битом, ближние плоскости первыми по |q·n_i|.
 * Пару битов открываю, только если кандидатов меньше 64, у двух ближайших плоскостей.
 * Восемь лучших по косинусу отдаю на reranker из config.json POST /v1/rerank.
 * Счёт читаю из relevance_score.
 * Печатаю число тронутых векторов, затем путь, счёт и строку.
 * Готово, когда на «прямая речь контракт» первая строка —
 * log/2026-10-29 прямая речь контракт.md, и :8081 для корпуса молчит.
 * s и q не NULL.
 */
int rag_store_query(rag_store *s, const char *q);

/**
 * Я дописываю одну запись в её корзину.
 * Рекорд полон — новая пара каталог+рекорд в конце файла, её смещение в overflow.
 * Чужую корзину не переписываю.
 * Готово, когда смещение соседней корзины то же, а подпись читается из пары по overflow.
 * file, doc, text и v не NULL.
 */
int rag_store_put(const char *file, const char *doc, const char *text, const float *v);

#endif
