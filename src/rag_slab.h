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

static inline float rag_sim_cpu(const uint16_t *q, const uint16_t *v, float qn)
{
	float dot = 0.f, vv = 0.f;
	int i;

	for (i = 0; i < RAG_SIM_DIM; i++) {
		float qf = rag_bf16_f32(q[i]);
		float vf = rag_bf16_f32(v[i]);
		dot += qf * vf;
		vv += vf * vf;
	}
	vv = qn * vv;
	if (vv <= 0.f)
		return 0.f;
	return dot / __builtin_sqrtf(vv);
}

#endif
