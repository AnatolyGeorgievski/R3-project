/* MWC64X/32 1.0 — Sebastiano Vigna, 2026.
 * https://github.com/vigna/MWCPRNG/blob/main/prngs/MWC64X_32.c
 *
 * Выход — цифра xor перенос. Голые цифры не отдаю.
 * 0 < c < MWC_A1 - 1. Зерно развожу SplitMix, как написано в том файле:
 * c = 1 + (r * (MWC_A1 - 2) >> 32). Перенос не фиксирую.
 * SplitMix64: https://prng.di.unimi.it/splitmix64.c
 * Отступы jump (2^32) и long_jump (2^48) из того файла дают вектор
 * генераторов: у каждой дорожки свой старт. Пригодится при переносе на GPU.
 */
#ifndef RAG_MWC_H
#define RAG_MWC_H

#include <stdint.h>

#define RAG_MWC_A1 0xfff145f8u

struct rag_mwc {
	uint32_t x;
	uint32_t c;
};

static inline uint64_t rag_splitmix64(uint64_t *s)
{
	uint64_t z = (*s += 0x9e3779b97f4a7c15ull);

	z = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9ull;
	z = (z ^ (z >> 27)) * 0x94d049bb133111eb;
	return z ^ (z >> 31);
}

static inline void rag_mwc_seed(struct rag_mwc *s, uint32_t seed)
{
	uint64_t sm = seed;
	uint32_t r;

	s->x = (uint32_t)rag_splitmix64(&sm);
	r = (uint32_t)rag_splitmix64(&sm);
	s->c = 1u + (uint32_t)(((uint64_t)r * (RAG_MWC_A1 - 2u)) >> 32);
}

static inline uint32_t rag_mwc_next(struct rag_mwc *s)
{
	uint32_t result = s->x ^ s->c;
	uint64_t t = (uint64_t)RAG_MWC_A1 * s->x + s->c;

	s->x = (uint32_t)t;
	s->c = (uint32_t)(t >> 32);
	return result;
}

#endif
