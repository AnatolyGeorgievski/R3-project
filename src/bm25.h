#ifndef BM25_H
#define BM25_H
#include <math.h>
/* Lucene 9.12 BM25Similarity, без множителя (k1+1).
 * idf: log(1 + (N - n + 0.5) / (n + 0.5))
 * вес: boost * idf * freq / (freq + k1 * (1 - b + b * dl / avgdl))
 * k1 = 1.2, b = 0.75, пока полотенце не сказало иначе.
 */

#ifdef __cplusplus
extern "C" {
#endif
/**
 * @brief Параметры алгоритма ранжирования BM25.
 */
 struct bm25 {
	double k1; /**< Насыщение частоты повторов термина (по умолчанию 1.2) */
	double b;  /**< Коэффициент нормализации по длине тома, 0..1 (по умолчанию 0.75) */
};

/**
 * @brief Инициализирует параметры BM25 значениями по умолчанию (k1 = 1.2, b = 0.75).
 * @param[out] s Указатель на структуру параметров. Не должен быть NULL.
 */
static inline void bm25_default(struct bm25 *s) {
	s->k1 = 1.2;
	s->b = 0.75;
}

/**
 * @brief Вычисляет обратную документную частоту (IDF) термина.
 * @param n Количество томов на полке, содержащих искомый термин.
 * @param N Общее количество томов на полке.
 * @return Значение IDF (неотрицательное, по формуле Lucene/Robertson).
 */
static inline double bm25_idf(unsigned long n, unsigned long N) {
	return log(1.0 + ((double)N - (double)n + 0.5) / ((double)n + 0.5));
}

/**
 * @brief Вычисляет среднюю длину тома на полке.
 * @param sum_dl Суммарная длина (количество токенов) всех томов на полке.
 * @param N      Общее количество томов на полке.
 * @return Средняя длина тома или 0.0, если полка пуста (N == 0).
 */
static inline double bm25_avgdl(double sum_dl, unsigned long N) {
	/* Пустая полка. Lucene в avgFieldLength на ноль узлов не делит. */
	if (N == 0)
		return 0.0;
	return sum_dl / (double)N;
}

/**
 * @brief Вычисляет итоговый вклад (score) одного термина в релевантность тома.
 * @param[in] s     Указатель на параметры BM25. Не должен быть NULL.
 * @param     freq  Частота термина в текущем томе (TF).
 * @param     dl    Длина текущего тома (в токенах).
 * @param     avgdl Средняя длина тома на полке.
 * @param     idf   Предварительно вычисленный IDF термина.
 * @param     boost Множитель веса (усиления) термина или поля.
 * @return Вес термина для данного тома или 0.0, если avgdl == 0 или freq <= 0.
 */
 double bm25_term(const struct bm25 *s, double freq, double dl, double avgdl,
		 double idf, double boost);

#ifdef __cplusplus
}
#endif

#endif
