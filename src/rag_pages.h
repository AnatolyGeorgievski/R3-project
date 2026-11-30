#pragma once
#include <stdint.h>

typedef struct rag_store rag_store;

int rag_store_open(rag_store **out);
int rag_page_put(rag_store *s, uint32_t bucket, uint32_t id);
uint32_t rag_page_base(const rag_store *s, uint32_t bucket);
uint32_t rag_page_len(const rag_store *s, uint32_t bucket);
uint8_t rag_page_exp(const rag_store *s, uint32_t bucket);
uint32_t rag_page_id(const rag_store *s, uint32_t bucket, uint32_t i);
