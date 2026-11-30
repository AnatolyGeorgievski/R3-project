#ifndef BM25_H
#define BM25_H

/* Lucene 9.12 BM25Similarity, без множителя (k1+1).
 * idf: log(1 + (N - n + 0.5) / (n + 0.5))
 * вес: boost * idf * freq / (freq + k1 * (1 - b + b * dl / avgdl))
 * k1 = 1.2, b = 0.75, пока полотенце не сказало иначе.
 */

#ifdef __cplusplus
extern "C" {
#endif

struct bm25 {
	double k1; /* насыщение повтора, по умолчанию 1.2 */
	double b;  /* доля длины тома, 0..1, по умолчанию 0.75 */
};

/* Пишет k1 и b. s не NULL. */
void bm25_default(struct bm25 *s);

/* n — в скольких томах слово есть. N — сколько томов на полке. */
double bm25_idf(unsigned long n, unsigned long N);

/* sum_dl / N. N == 0 → 0: полка пустая, делить не на что. */
double bm25_avgdl(double sum_dl, unsigned long N);

/* Вклад одного слова. s не NULL. avgdl == 0 или freq <= 0 → 0. */
double bm25_term(const struct bm25 *s, double freq, double dl, double avgdl,
		 double idf, double boost);

#ifdef __cplusplus
}
#endif

#endif
