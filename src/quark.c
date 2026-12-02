/* Тот же кварк, что в R3-lib: ноль — отсутствие, первый живой номер — 1. */
/*! Quarks - сопоставление имен и уникальных идентификаторов с использованием хеш таблицы 
    \see https://ldhulipala.github.io/readings/split_ordered_lists.pdf

    Ноль — отсутствие кварка. Первый живой номер — 1.
 */

#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <glib.h>
#include "atomic.h"
#include "thread.h"

#define QUARK_UNDEF 0
#define Nbucket 256
#define QUARK_BLOCK_SIZE 4096
#define CHAIN_BLOCK_SIZE 512
typedef struct _QTable QTable_t;
struct _QTable {
    volatile uint32_t unique_id; // число элементов 
	uint32_t bucket[Nbucket];
	struct _QChain {
        uint32_t offs;
        uint32_t next;
    } *chain;
	uint32_t n_chain;   // длинный список например 1024-256
	char* 	 dynstr;	// словарь
	uint32_t dynstr_size;	// размер словаря в байтах
    uint32_t dynstr_offs;   // смещение записи в словарь
};
static uint64_t fnv_hash(const uint8_t * data, size_t len) {
    const uint64_t fnv_prime = 0x100000001b3ULL;
    uint64_t hash = 0xcbf29ce484222325ULL;

    for (size_t i = 0; i < len; ++i) {
        hash ^= data[i];
        hash *= fnv_prime;
    }
    return hash;
}
uint64_t CRC64XZ_Lookup4[] = {
// CRC-64/ZFS xorout= 0
// CRC-64/XZ  xorout=~0
// POLY=0xC96C5795D7870F42
    0x0000000000000000, 0x7D9BA13851336649, 0xFB374270A266CC92, 0x86ACE348F355AADB,
    0x64B62BCAEBC387A1, 0x192D8AF2BAF0E1E8, 0x9F8169BA49A54B33, 0xE21AC88218962D7A,
    0xC96C5795D7870F42, 0xB4F7F6AD86B4690B, 0x325B15E575E1C3D0, 0x4FC0B4DD24D2A599,
    0xADDA7C5F3C4488E3, 0xD041DD676D77EEAA, 0x56ED3E2F9E224471, 0x2B769F17CF112238,
};
#define ZFS_CRC64_POLY  UINT64_C(0xC96C5795D7870F42)
#define CRC64_XZ_CHECK UINT64_C(0x995DC9BBDF1939FA) // только с отрицанием
uint64_t zvol_name_hash(const char *name)
{
	uint64_t crc = -1ULL;
//	ASSERT(zfs_crc64_table[128] == ZFS_CRC64_POLY);
	for (const uint8_t *p = (const uint8_t *)name; *p != 0; p++){
#if 1
        crc^= (*p);
        crc = (crc >> 4) ^ CRC64XZ_Lookup4[crc & 0xF ];
        crc = (crc >> 4) ^ CRC64XZ_Lookup4[crc & 0xF ];
#else
		crc = (crc >> 8) ^ zfs_crc64_table[(crc ^ (*p)) & 0xFF];
#endif
    }
	return (crc);
}
static uint32_t dtree_hash(const char* name, int len){
	uint32_t hash = 0;
	do {
		hash = ((hash<<6) | (hash>>26)) ^ (uint8_t)name[0];// ROR(hash, 26)
		name++;
	} while (name[0]!='\0' && --len);
#ifndef __REV
	return (hash);
#else 
	return __REV(hash);
#endif
}
unsigned g_str_hash (const void* v){
  uint32_t h = 5381;
  const signed char *p;
  for (p = v; *p != '\0'; p++)
    h = (h << 5) + h + *p;// h = h * 33 + (unsigned char)*name++;
  return h;
}
unsigned g_direct_hash(const void* v){
    return (uintptr_t)v;
}
// хотим перейти на строки определенной длины, длину хранить в начале строки
#if 1
static inline uint8_t _strlen(const uint8_t* pdu){ return pdu[-1]; }
#else
static inline unsigned _strlen(const uint8_t* pdu){ return __builtin_strlen(pdu); }
#endif

static QTable_t ht_quarks = {.unique_id=1, .n_chain=1, .bucket = {[0 ... Nbucket-1] = QUARK_UNDEF}};
/*! \brief Увеличить максимальное число имен.
 * Растит один поток: тот, чей id равен n_chain. Остальные ждут.
 * unique_id и n_chain стартуют с 1, чтобы 0 остался UNDEF и первый insert не ждал вечно.
 */
static void _quark_chain_resize(GQuark id) {
    QTable_t* ht = &ht_quarks;
    uint32_t  n_chain = atomic_load(&ht->n_chain);
    if (id == n_chain) {
        n_chain = (n_chain + CHAIN_BLOCK_SIZE)&~(CHAIN_BLOCK_SIZE-1);
        ht->chain = (struct _QChain*) realloc(ht->chain, n_chain*sizeof(struct _QChain));
        atomic_store(&ht->n_chain, n_chain);
    } else
    while (id > n_chain) {
        thrd_yield();
        n_chain = atomic_load(&ht->n_chain);
    }

}
/*! \brief Увеличить размер буфера строк  */
static void _quark_dynstr_resize(size_t offset, size_t offs) {
    QTable_t* ht = &ht_quarks;
    size_t dynstr_size = atomic_load(&ht->dynstr_size);
    if (offs <= dynstr_size) {
        dynstr_size = (dynstr_size + QUARK_BLOCK_SIZE)&~(QUARK_BLOCK_SIZE-1);
        ht->dynstr = (char *) realloc(ht->dynstr, dynstr_size);
        atomic_store(&ht->dynstr_size, dynstr_size);
    } else 
    while (offs > dynstr_size) {// ожидать разрешения коллизии
        thrd_yield();
        dynstr_size = atomic_load(&ht->dynstr_size);
    }
}

const char* g_quark_to_string(GQuark y){
    QTable_t * ht = &ht_quarks;
    return ht->dynstr + ht->chain[y].offs;
}
/*! \brief Найти строку в словаре 
	\param cname строка - текстовый идентификатор
	\return индекс строки или QUARK_UNDEF
 */
static GQuark g_quark_try_hash(uint32_t key, const char* str, size_t len){
    QTable_t* ht = &ht_quarks;
	uint32_t y = ht->bucket[key % Nbucket];
	while (y!=QUARK_UNDEF) {
        const char* s = g_quark_to_string(y);
		if (_strlen(s) == (uint8_t)len && __builtin_memcmp(g_quark_to_string(y), str, len)==0) 
			return y;
		y = ht->chain[y].next;
	}
	return QUARK_UNDEF;
}
GQuark g_quark_try_string_len(const char* str, size_t len){
	uint32_t key = fnv_hash(str, len);
    return g_quark_try_hash(key, str, len);
}
GQuark g_quark_try_string(const char* str){
	size_t len = __builtin_strlen(str);
    return g_quark_try_string_len(str, len);
}

/*! \brief Добавить строку в словарь
	\param cname строка - текстовый идентификатор
	\return индекс добавленной строки
 */
static GQuark g_quark_insert_len(uint32_t key, const char *cname, size_t len) {
    QTable_t* ht = &ht_quarks;
	uint32_t y = atomic_fetch_add(&ht->unique_id,1);
    if (ht->n_chain <= y){// увеличить число кварков
        _quark_chain_resize(y);
        //printf("resize = %d\n", ht->n_chain);
    }

    size_t offs = atomic_fetch_add(&ht->dynstr_offs, len+2);
    if (ht->dynstr_size < offs+len+2){ // увеличить размер буфера имен
        _quark_dynstr_resize(offs+len+2, offs);
        //printf("dynstr = %d\n", ht->dynstr_size);
    }

    ht->dynstr[offs++] = (char)len;
    __builtin_memcpy(ht->dynstr + offs, cname, len);
	ht->dynstr[offs + len] = '\0';
    ht->chain[y].offs = offs;
// атомарное добавление в список
    volatile int* ptr = (volatile int*)&ht->bucket[key % Nbucket];
	do {
		ht->chain[y].next = atomic_int_get(ptr);
		atomic_mb(); 
	} while (!atomic_int_compare_and_exchange(ptr, ht->chain[y].next, y));
	return y;
}
static inline GQuark g_quark_insert(const char *cname) {
	size_t len = __builtin_strlen(cname);
    uint32_t key = fnv_hash(cname, len);
	return g_quark_insert_len(key, cname, len);
}
GQuark g_quark_from_static_string(const char* str){
    GQuark id = g_quark_try_string(str);
    if (id == QUARK_UNDEF)
        id = g_quark_insert(str);
    return id;    
}
// Строки если не статические дописываются в специальный буфер строк
GQuark g_quark_from_string_len(const char* str, size_t len){
    uint32_t key = fnv_hash(str, len);
    GQuark id = g_quark_try_hash(key, str, len);
    if (id == QUARK_UNDEF)
        id = g_quark_insert_len(key, str, len);
    return id;
}
GQuark g_quark_from_string(const char* str){
    size_t len = __builtin_strlen(str);
    return g_quark_from_string_len(str, len);
}
const char* g_intern_static_string(const char *string){
    GQuark id = g_quark_from_static_string (string);
    return g_quark_to_string(id);
}
const char* g_intern_string(const char *string){
    GQuark id = g_quark_from_string (string);
    return g_quark_to_string(id);
}
#ifdef TEST_QUARK
// $ gcc -DTEST_QUARK -o test r3_quark.c -I./
/* Перечисление используемых идентификаторов имен для разбора JSON */
#define JSON_NS ID(machine), ID(power),ID(type),ID(id),ID(i2c_addr),ID(version),ID(tpl),\
	ID(sensor),ID(iic),ID(index),ID(x),ID(y),ID(gpio),ID(pic),ID(psu),\
    ID(fan),ID(position),ID(direction),ID(ctrlboardsensor),ID(eeprom),\
    ID(chain),ID(chain_num),ID(chain_row),ID(chain_column),ID(chain_domain_num),ID(chain_asic_num),\
    ID(asic),ID(asic_id),ID(asic_addr),ID(asic_core_num)
	
/*! \brief заполнить таблицу идентификаторов
	Идентификаторы формируются статически по списку используемых JSON_NS
 */
#define ID(id) #id // GCC Stringification
static const char* json_names[]={JSON_NS};// символьные имена идентификаторов
#undef ID
#define ID(id) JSON_ID_##id
enum {	JSON_NS, JSON_ID_COUNT };// перечисление идентификаторов для локального использования
static GQuark json_ids[]={JSON_NS};// карта преобразования локального идентификатора в кварк
static void json_namespace(){
	for(int i=0; i< JSON_ID_COUNT; i++)	
        json_ids[i] = g_quark_from_static_string(json_names[i]);
}
#undef  ID
#define ID(id) json_ids[JSON_ID_##id]

int main (int argc, char*argv[]){
    json_namespace();

    printf("n_chain =%d\n", ht_quarks.n_chain);
    printf("test OK\n");
    for (int i=1; i<ht_quarks.unique_id; i++ ){
        const char* cname = g_quark_to_string(i);
        if (cname) 
            printf("quark(%d) =`%s`(%d)\n", i, cname, g_quark_from_string(cname));
    }
    return 0;
}
#endif