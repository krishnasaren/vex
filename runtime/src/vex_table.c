/* VEX Runtime — hash table behind [K:V] maps and {}T sets.
 *
 * Open addressing with linear probing and backward-shift deletion (no tombstones).  Keys and
 * values are stored inline as raw bytes; the compiler supplies the hash / equality functions for
 * the key type and is responsible for destroying keys and values (this file never looks inside
 * them).  A table with val_size == 0 is a set.
 */

#include "../include/vex_rt.h"

#include <string.h>

typedef uint64_t (*VexHashFn)(const void*);
typedef bool     (*VexEqFn)(const void*, const void*);

typedef struct VexTable {
    uint8_t*  ctrl;       /* 0 = empty, 1 = full */
    uint64_t* hashes;
    char*     keys;
    char*     vals;
    size_t    cap;        /* power of two */
    size_t    len;
    size_t    key_size;
    size_t    val_size;
    VexHashFn hash;
    VexEqFn   eq;
} VexTable;

/* ── hash / equality for the key kinds the compiler supports ──────────────────── */

static inline uint64_t mix64(uint64_t x)
{
    x ^= x >> 30; x *= 0xbf58476d1ce4e5b9ULL;
    x ^= x >> 27; x *= 0x94d049bb133111ebULL;
    x ^= x >> 31;
    return x;
}

uint64_t vex_hash_u8(const void* k)  { return mix64(*(const uint8_t*)k); }
uint64_t vex_hash_u16(const void* k) { return mix64(*(const uint16_t*)k); }
uint64_t vex_hash_u32(const void* k) { return mix64(*(const uint32_t*)k); }
uint64_t vex_hash_u64(const void* k) { return mix64(*(const uint64_t*)k); }
bool vex_eq_u8(const void* a, const void* b)  { return *(const uint8_t*)a  == *(const uint8_t*)b; }
bool vex_eq_u16(const void* a, const void* b) { return *(const uint16_t*)a == *(const uint16_t*)b; }
bool vex_eq_u32(const void* a, const void* b) { return *(const uint32_t*)a == *(const uint32_t*)b; }
bool vex_eq_u64(const void* a, const void* b) { return *(const uint64_t*)a == *(const uint64_t*)b; }

uint64_t vex_hash_str(const void* k)
{
    const VexStr* s = (const VexStr*)k;
    uint64_t h = 14695981039346656037ULL;
    for (size_t i = 0; i < s->len; ++i) { h ^= (uint8_t)s->ptr[i]; h *= 1099511628211ULL; }
    return mix64(h);
}

bool vex_eq_str(const void* a, const void* b)
{
    const VexStr* x = (const VexStr*)a;
    const VexStr* y = (const VexStr*)b;
    return x->len == y->len && (x->len == 0 || memcmp(x->ptr, y->ptr, x->len) == 0);
}

/* ── table ────────────────────────────────────────────────────────────────────── */

#define TABLE_MIN_CAP 8u

static void table_alloc_arrays(VexTable* t, size_t cap)
{
    t->cap = cap;
    t->ctrl   = (uint8_t*)vex_alloc_zeroed(cap, 1);
    t->hashes = (uint64_t*)vex_alloc(cap * sizeof(uint64_t), 8);
    t->keys   = (char*)vex_alloc(cap * t->key_size, 8);
    t->vals   = t->val_size ? (char*)vex_alloc(cap * t->val_size, 8) : NULL;
}

static void table_free_arrays(VexTable* t)
{
    vex_free(t->ctrl, t->cap, 1);
    vex_free(t->hashes, t->cap * sizeof(uint64_t), 8);
    vex_free(t->keys, t->cap * t->key_size, 8);
    if (t->vals) vex_free(t->vals, t->cap * t->val_size, 8);
}

VexTable* vex_table_new(size_t key_size, size_t val_size, VexHashFn hash, VexEqFn eq)
{
    VexTable* t = (VexTable*)vex_alloc_zeroed(sizeof(VexTable), 8);
    t->key_size = key_size;
    t->val_size = val_size;
    t->hash = hash;
    t->eq = eq;
    table_alloc_arrays(t, TABLE_MIN_CAP);
    return t;
}

size_t vex_table_len(const VexTable* t) { return t ? t->len : 0; }

/* Index of the slot holding `key`, or SIZE_MAX. */
static size_t table_probe(const VexTable* t, const void* key, uint64_t h)
{
    size_t mask = t->cap - 1;
    for (size_t i = (size_t)h & mask;; i = (i + 1) & mask) {
        if (!t->ctrl[i]) return SIZE_MAX;
        if (t->hashes[i] == h && t->eq(t->keys + i * t->key_size, key)) return i;
    }
}

/* Finds `key`.  Returns the value pointer (or the key pointer for sets), NULL if absent;
 * `*key_out` receives the stored key. */
void* vex_table_find(const VexTable* t, const void* key, void** key_out)
{
    if (!t || t->len == 0) return NULL;
    size_t i = table_probe(t, key, t->hash(key));
    if (i == SIZE_MAX) return NULL;
    if (key_out) *key_out = t->keys + i * t->key_size;
    return t->val_size ? (void*)(t->vals + i * t->val_size) : (void*)(t->keys + i * t->key_size);
}

static void table_grow(VexTable* t)
{
    VexTable old = *t;
    table_alloc_arrays(t, old.cap * 2);
    size_t mask = t->cap - 1;
    for (size_t i = 0; i < old.cap; ++i) {
        if (!old.ctrl[i]) continue;
        size_t j = (size_t)old.hashes[i] & mask;
        while (t->ctrl[j]) j = (j + 1) & mask;
        t->ctrl[j] = 1;
        t->hashes[j] = old.hashes[i];
        memcpy(t->keys + j * t->key_size, old.keys + i * old.key_size, t->key_size);
        if (t->val_size) memcpy(t->vals + j * t->val_size, old.vals + i * old.val_size, t->val_size);
    }
    table_free_arrays(&old);
}

/* Finds or creates the entry for `key`.  Returns 1 if it was created (the caller must then
 * write the key and value bytes into the returned slots), 0 if it already existed (the caller
 * decides what to do with the old contents).  Slot pointers stay valid until the next mutation. */
int vex_table_upsert(VexTable* t, const void* key, void** key_slot, void** val_slot)
{
    uint64_t h = t->hash(key);
    size_t i = t->len ? table_probe(t, key, h) : SIZE_MAX;
    if (i != SIZE_MAX) {
        *key_slot = t->keys + i * t->key_size;
        *val_slot = t->val_size ? (void*)(t->vals + i * t->val_size) : NULL;
        return 0;
    }
    if ((t->len + 1) * 10 > t->cap * 7) table_grow(t);
    size_t mask = t->cap - 1;
    i = (size_t)h & mask;
    while (t->ctrl[i]) i = (i + 1) & mask;
    t->ctrl[i] = 1;
    t->hashes[i] = h;
    ++t->len;
    *key_slot = t->keys + i * t->key_size;
    *val_slot = t->val_size ? (void*)(t->vals + i * t->val_size) : NULL;
    return 1;
}

/* Removes `key`, copying the removed key / value bytes out (either may be NULL). */
bool vex_table_remove(VexTable* t, const void* key, void* key_out, void* val_out)
{
    if (!t || t->len == 0) return false;
    size_t i = table_probe(t, key, t->hash(key));
    if (i == SIZE_MAX) return false;
    if (key_out) memcpy(key_out, t->keys + i * t->key_size, t->key_size);
    if (val_out && t->val_size) memcpy(val_out, t->vals + i * t->val_size, t->val_size);

    size_t mask = t->cap - 1;
    size_t hole = i;
    for (size_t j = (i + 1) & mask; t->ctrl[j]; j = (j + 1) & mask) {
        size_t ideal = (size_t)t->hashes[j] & mask;
        /* can the entry at j move into the hole without leaving its probe sequence? */
        if (((j - ideal) & mask) >= ((j - hole) & mask)) {
            t->hashes[hole] = t->hashes[j];
            memcpy(t->keys + hole * t->key_size, t->keys + j * t->key_size, t->key_size);
            if (t->val_size) memcpy(t->vals + hole * t->val_size, t->vals + j * t->val_size, t->val_size);
            hole = j;
        }
    }
    t->ctrl[hole] = 0;
    --t->len;
    return true;
}

/* Iteration: start with *cursor = 0; returns false when exhausted. */
bool vex_table_next(const VexTable* t, size_t* cursor, void** key, void** val)
{
    if (!t) return false;
    while (*cursor < t->cap) {
        size_t i = (*cursor)++;
        if (!t->ctrl[i]) continue;
        *key = t->keys + i * t->key_size;
        *val = t->val_size ? (void*)(t->vals + i * t->val_size) : NULL;
        return true;
    }
    return false;
}

/* Forgets every entry without touching their contents (the caller destroyed them). */
void vex_table_reset(VexTable* t)
{
    if (!t) return;
    memset(t->ctrl, 0, t->cap);
    t->len = 0;
}

void vex_table_free(VexTable* t)
{
    if (!t) return;
    table_free_arrays(t);
    vex_free(t, sizeof(VexTable), 8);
}
