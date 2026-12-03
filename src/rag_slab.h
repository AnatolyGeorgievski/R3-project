#ifndef RAG_SLAB_H
#define RAG_SLAB_H

/* Сравнение одного вектора. Корзины здесь нет.
 * q и v — 1024 BF16 подряд из общего блока.
 * qn — сумма квадратов запроса, один раз снаружи.
 * Быстрый CPU-счёт того же блока — qnn_bf16. Ниже запасной цикл.
 */

#include <stdint.h>

#define RAG_SIM_DIM 1024

static inline float rag_bf16_f32(uint16_t h)
{
	union { uint32_t u; float f; } x;
	x.u = (uint32_t)h << 16;
	return x.f;
}

#if defined(__AVX2__)
#include <immintrin.h>
/* Тот же косинус, что ggml_vec_cos_bf16: BF16 -> FP32 сдвигом, MUL, ADD, SQRT, DIV. */
static inline __m256 rag_bf16x8_f32(__m128i h)
{
	return _mm256_castsi256_ps(_mm256_slli_epi32(_mm256_cvtepu16_epi32(h), 16));
}
static inline float rag_hsum256(__m256 v)
{
	__m128 lo = _mm256_castps256_ps128(v);
	__m128 hi = _mm256_extractf128_ps(v, 1);

	lo = _mm_add_ps(lo, hi);
	lo = _mm_add_ps(lo, _mm_movehl_ps(lo, lo));
	lo = _mm_add_ss(lo, _mm_movehdup_ps(lo));
	return _mm_cvtss_f32(lo);
}
static inline float rag_vec_cos_bf16(const uint16_t *a, const uint16_t *b, int n)
{
	__m256 dot = _mm256_setzero_ps();
	__m256 na = _mm256_setzero_ps();
	__m256 nb = _mm256_setzero_ps();
	int i = 0;
	float d, aa, bb;

	for (; i + 8 <= n; i += 8) {
		__m256 x = rag_bf16x8_f32(_mm_loadu_si128((const __m128i *)(a + i)));
		__m256 y = rag_bf16x8_f32(_mm_loadu_si128((const __m128i *)(b + i)));

		dot = _mm256_add_ps(dot, _mm256_mul_ps(x, y));
		na = _mm256_add_ps(na, _mm256_mul_ps(x, x));
		nb = _mm256_add_ps(nb, _mm256_mul_ps(y, y));
	}
	d = rag_hsum256(dot);
	aa = rag_hsum256(na);
	bb = rag_hsum256(nb);
	for (; i < n; i++) {
		float x = rag_bf16_f32(a[i]);
		float y = rag_bf16_f32(b[i]);

		d += x * y;
		aa += x * x;
		bb += y * y;
	}
	if (aa <= 0.f || bb <= 0.f)
		return 0.f;
	return d / __builtin_sqrtf(aa * bb);
}
#else
static inline float rag_vec_cos_bf16(const uint16_t *a, const uint16_t *b, int n)
{
	float dot = 0.f, na = 0.f, nb = 0.f;
	int i;

	for (i = 0; i < n; i++) {
		float x = rag_bf16_f32(a[i]);
		float y = rag_bf16_f32(b[i]);

		dot += x * y;
		na += x * x;
		nb += y * y;
	}
	if (na <= 0.f || nb <= 0.f)
		return 0.f;
	return dot / __builtin_sqrtf(na * nb);
}
#endif

static inline double rag_dot_bf16_f32(const uint16_t *a, const float *b, int n)
{
#if defined(__AVX2__)
	__m256 acc = _mm256_setzero_ps();
	int i = 0;
	double sum;

	for (; i + 8 <= n; i += 8) {
		__m256 x = rag_bf16x8_f32(_mm_loadu_si128((const __m128i *)(a + i)));
		__m256 y = _mm256_loadu_ps(b + i);

		acc = _mm256_add_ps(acc, _mm256_mul_ps(x, y));
	}
	sum = rag_hsum256(acc);
	for (; i < n; i++)
		sum += (double)rag_bf16_f32(a[i]) * b[i];
	return sum;
#else
	double sum = 0;
	int i;

	for (i = 0; i < n; i++)
		sum += (double)rag_bf16_f32(a[i]) * b[i];
	return sum;
#endif
}


static inline double rag_dot_f32(const float *a, const float *b, int n)
{
#if defined(__AVX2__)
	__m256 acc = _mm256_setzero_ps();
	int i = 0;
	double sum;

	for (; i + 8 <= n; i += 8) {
		__m256 x = _mm256_loadu_ps(a + i);
		__m256 y = _mm256_loadu_ps(b + i);

		acc = _mm256_add_ps(acc, _mm256_mul_ps(x, y));
	}
	sum = rag_hsum256(acc);
	for (; i < n; i++)
		sum += (double)a[i] * b[i];
	return sum;
#else
	double sum = 0;
	int i;

	for (i = 0; i < n; i++)
		sum += (double)a[i] * b[i];
	return sum;
#endif
}

static inline float rag_sim_cpu(const uint16_t *q, const uint16_t *v, float qn)
{
	(void)qn;
	return rag_vec_cos_bf16(q, v, RAG_SIM_DIM);
}

#endif
