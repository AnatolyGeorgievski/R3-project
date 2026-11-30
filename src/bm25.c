#include "bm25.h"
#include <math.h>

/** Концепция.
 * Люсьен называет том по словам. Этот файл считает одно слово в одном томе.
 * Три вещи: как часто слово в томе (повтор насыщается), как редко оно на полке,
 * какой длины том. Косинус эмбеддинга и реранкер сюда не входят: это полка find.
 *
 * Источник формулы: Apache Lucene 9.12, класс BM25Similarity.
 * Множитель (k1+1) в числитель не входит: в score() Lucene его нет.
 *
 * Контракт.
 * bm25_default пишет k1 = 1.2 и b = 0.75.
 * bm25_idf(n, N) = ln(1 + (N - n + 0.5) / (n + 0.5)).
 * bm25_avgdl(sum, N) = sum / N. N == 0 возвращает 0: полка пустая.
 * bm25_term возвращает 0, если avgdl == 0 или freq <= 0.
 * Иначе счёт = boost * idf * freq / (freq + k1 * (1 - b + b * dl / avgdl)).
 * Функции не пишут глобальное состояние и память не берут.
 * s в bm25_default и bm25_term не NULL.
 *
 * Применение.
 * Обход дерева зовёт эти четыре функции. Апплет lucien входит в сборку project.
 * Сырой счёт не складывают с косинусом плиты:
 * find читает документы отдельно, когда ему передали каталог.
 *
 * Сборка:
 *   gcc -std=c11 -O2 -Wall -Wextra -c src/bm25.c -o bm25.o
 * Проверка чисел, из каталога R3-net:
 *   gcc -std=c11 -DBM25_CHECK -O2 -Wall -Wextra src/bm25.c -lm -o /tmp/bm25_check
 *   /tmp/bm25_check
 * Ноль в выводе и код выхода 0. Иначе строка fail и код 1.
 *
 * Тест:
 * Погрешность не больше 1e-9 (epsilon).
 * bm25_default: k1 == 1.2, b == 0.75.
 * bm25_avgdl(0, 0) == 0. bm25_avgdl(2500, 10) == 250.
 * bm25_idf(1, 100) == 4.210.
 * bm25_idf(80, 100) == 0.227.
 * bm25_idf(100, 100) == 0.005.
 * При k1=1.2, b=0.75, idf=2, dl и avgdl как ниже:
 * freq 0, dl 100, avgdl 100 → 0.
 * freq 3, dl 100, avgdl 0 → 0.
 * freq 3, dl 100, avgdl 100, boost 1 → 1.429.
 * freq 3, dl 200, avgdl 100, boost 1 → 1.176.
 * freq 3, dl 100, avgdl 100, boost 2.5 → 3.571.
 * Пример контракта: n=2, N=10, freq=3, dl=100, сумма длин 800 → 1.004.
 * Числа в этом списке округлены до трёх знаков. Программа проверки сравнивает полные значения.
 */

void bm25_default(struct bm25 *s)
{
	s->k1 = 1.2;
	s->b = 0.75;
}

double bm25_idf(unsigned long n, unsigned long N)
{
	return log(1.0 + ((double)N - (double)n + 0.5) / ((double)n + 0.5));
}

double bm25_avgdl(double sum_dl, unsigned long N)
{
	/* Пустая полка. Lucene в avgFieldLength на ноль узлов не делит. */
	if (N == 0)
		return 0.0;
	return sum_dl / (double)N;
}

double bm25_term(const struct bm25 *s, double freq, double dl, double avgdl,
		 double idf, double boost)
{
	double norm, tf;

	if (avgdl == 0.0 || freq <= 0.0)
		return 0.0;
	/* Lucene: cache = 1 / (k1 * ((1-b) + b * dl / avgdl)),
	 * score = weight * freq / (freq + k1 * norm). */
	norm = s->k1 * ((1.0 - s->b) + s->b * dl / avgdl);
	tf = freq / (freq + norm);
	return boost * idf * tf;
}

#ifdef BM25_CHECK
#include <stdio.h>

static int near(double got, double want)
{
	double d = got - want;
	if (d < 0)
		d = -d;
	return d <= 1e-9;
}

static int check(const char *name, double got, double want)
{
	if (near(got, want))
		return 0;
	printf("fail %s got %.15f want %.15f\n", name, got, want);
	return 1;
}

int main(void)
{
	struct bm25 s;
	int bad = 0;
	bm25_default(&s);
	bad += check("k1", s.k1, 1.2);
	bad += check("b", s.b, 0.75);
	bad += check("avg0", bm25_avgdl(0, 0), 0);
	bad += check("avg250", bm25_avgdl(2500, 10), 250);
	bad += check("idf_rare", bm25_idf(1, 100), 4.209655408733095);
	bad += check("idf_common", bm25_idf(80, 100), 0.226863332416742);
	bad += check("idf_stop", bm25_idf(100, 100), 0.004962789342129);
	bad += check("term0", bm25_term(&s, 0, 100, 100, 2, 1), 0);
	bad += check("term_empty", bm25_term(&s, 3, 100, 0, 2, 1), 0);
	bad += check("term_mid", bm25_term(&s, 3, 100, 100, 2, 1), 1.428571428571429);
	bad += check("term_long", bm25_term(&s, 3, 200, 100, 2, 1), 1.176470588235294);
	bad += check("term_boost", bm25_term(&s, 3, 100, 100, 2, 2.5), 3.571428571428571);
	bad += check("contract",
		bm25_term(&s, 3, 100, bm25_avgdl(800, 10), bm25_idf(2, 10), 1),
		1.004477654863875);
	if (bad)
		return 1;
	printf("ok\n");
	return 0;
}
#endif
