/* Одна варп-группа — один вектор. Локальный размер 32.
 * q и vecs — BF16 подряд, вектор id лежит с id * 1024.
 * qn — сумма квадратов запроса, считается один раз снаружи.
 * Группа пишет симилярити в out[номер группы].
 *
 * Нить lane читает элементы lane, lane+32, lane+64, …
 * Соседние нити читают соседние ushort: один такт группы — слитое чтение.
 * Сложение внутри группы — sub_group_reduce_add, не через локальную память.
 */
#ifdef cl_khr_subgroups
#pragma OPENCL EXTENSION cl_khr_subgroups : enable
#elif defined(cl_intel_subgroups)
#pragma OPENCL EXTENSION cl_intel_subgroups : enable
#endif

#ifdef cl_intel_required_subgroup_size
#define RAG_WARP __attribute__((intel_reqd_sub_group_size(32)))
#else
#define RAG_WARP
#endif

#define RAG_DIM 1024u

static inline float rag_bf16(ushort h)
{
	return as_float((uint)h << 16);
}

RAG_WARP
__kernel void rag_sim(const __global ushort *q,
		      const __global ushort *vecs,
		      const __global uint *ids,
		      float qn,
		      __global float *out)
{
	uint lane = get_sub_group_local_id();
	uint id = ids[get_group_id(0)];
	const __global ushort *v = vecs + id * RAG_DIM;
	float dot = 0.f;
	float vv = 0.f;
	uint i;

	for (i = lane; i < RAG_DIM; i += 32u) {
		float qf = rag_bf16(q[i]);
		float vf = rag_bf16(v[i]);
		dot += qf * vf;
		vv += vf * vf;
	}
	dot = sub_group_reduce_add(dot);
	vv = sub_group_reduce_add(vv);
	if (lane == 0) {
		float den = sqrt(qn * vv);
		out[get_group_id(0)] = den > 0.f ? dot / den : 0.f;
	}
}
