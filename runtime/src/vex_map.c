
/* VEX Runtime — Open-addressed hash map */

#include "../include/vex_rt.h"

#include <stdint.h>
#include <stddef.h>
#include <string.h>

#define MAP_INITIAL_CAPACITY 16u
#define MAP_ALIGNMENT 8u
#define ENTRY_EMPTY 0
#define ENTRY_FULL  1
#define ENTRY_DEAD  2

typedef struct {
    void *key;
    void *value;
    uint64_t hash;
    uint8_t state;
} VexMapEntry;

struct VexHashMap_ {
    VexMapEntry *entries;
    size_t capacity;
    size_t length;
    size_t key_size;
    size_t value_size;
    uint64_t (*hasher)(const void *);
    bool (*equals)(const void *, const void *);
};

static size_t map_checked_mul(size_t a, size_t b)
{
    if (a != 0 && b > SIZE_MAX / a)
        vex_panic_overflow(__FILE__, __LINE__);
    return a * b;
}

static size_t map_checked_add(size_t a, size_t b)
{
    if (b > SIZE_MAX - a)
        vex_panic_overflow(__FILE__, __LINE__);
    return a + b;
}

static uint64_t map_string_hash(const void *key)
{
    const VexStr *s = (const VexStr *)key;

    if (!s || (s->len != 0 && !s->ptr))
        vex_panic_null(__FILE__, __LINE__);

    uint64_t hash = UINT64_C(14695981039346656037);

    for (size_t i = 0; i < s->len; ++i) {
        hash ^= (uint8_t)s->ptr[i];
        hash *= UINT64_C(1099511628211);
    }

    return hash;
}

static bool map_string_equals(const void *a, const void *b)
{
    if (!a || !b)
        vex_panic_null(__FILE__, __LINE__);

    return vex_str_eq(*(const VexStr *)a, *(const VexStr *)b);
}

static void map_validate(const VexHashMap *map)
{
    if (!map)
        vex_panic_null(__FILE__, __LINE__);

    if (map->capacity == 0 || !map->entries ||
        map->length > map->capacity)
        vex_panic("corrupt hash map state",
                  sizeof("corrupt hash map state") - 1,
                  __FILE__, __LINE__);
}

static VexMapEntry *map_find_insert_slot(
    VexHashMap *map,
    const void *key,
    uint64_t hash
)
{
    size_t index = (size_t)(hash % map->capacity);
    VexMapEntry *first_dead = NULL;

    for (size_t probe = 0; probe < map->capacity; ++probe) {
        VexMapEntry *entry = &map->entries[index];

        if (entry->state == ENTRY_EMPTY)
            return first_dead ? first_dead : entry;

        if (entry->state == ENTRY_DEAD) {
            if (!first_dead)
                first_dead = entry;
        } else if (entry->hash == hash &&
                   map->equals(entry->key, key)) {
            return entry;
        }

        index = (index + 1) % map->capacity;
    }

    return first_dead;
}

static VexMapEntry *map_find_existing(
    const VexHashMap *map,
    const void *key,
    uint64_t hash
)
{
    size_t index = (size_t)(hash % map->capacity);

    for (size_t probe = 0; probe < map->capacity; ++probe) {
        VexMapEntry *entry = &map->entries[index];

        if (entry->state == ENTRY_EMPTY)
            return NULL;

        if (entry->state == ENTRY_FULL &&
            entry->hash == hash &&
            map->equals(entry->key, key))
            return entry;

        index = (index + 1) % map->capacity;
    }

    return NULL;
}

static VexMapEntry *map_allocate_entries(
    size_t capacity,
    size_t key_size,
    size_t value_size
)
{
    size_t bytes = map_checked_mul(capacity, sizeof(VexMapEntry));

    VexMapEntry *entries = (VexMapEntry *)vex_alloc_zeroed(
        bytes, MAP_ALIGNMENT
    );

    for (size_t i = 0; i < capacity; ++i) {
        entries[i].key = vex_alloc(key_size, MAP_ALIGNMENT);
        entries[i].value = vex_alloc(value_size, MAP_ALIGNMENT);
    }

    return entries;
}

static void map_release_entries(
    VexMapEntry *entries,
    size_t capacity,
    size_t key_size,
    size_t value_size
)
{
    if (!entries)
        return;

    for (size_t i = 0; i < capacity; ++i) {
        vex_free(entries[i].key, key_size, MAP_ALIGNMENT);
        vex_free(entries[i].value, value_size, MAP_ALIGNMENT);
    }

    vex_free(
        entries,
        map_checked_mul(capacity, sizeof(VexMapEntry)),
        MAP_ALIGNMENT
    );
}

static void map_rehash(VexHashMap *map, size_t new_capacity)
{
    VexMapEntry *old_entries = map->entries;
    size_t old_capacity = map->capacity;

    VexMapEntry *new_entries = map_allocate_entries(
        new_capacity, map->key_size, map->value_size
    );

    map->entries = new_entries;
    map->capacity = new_capacity;
    map->length = 0;

    for (size_t i = 0; i < old_capacity; ++i) {
        VexMapEntry *old = &old_entries[i];

        if (old->state != ENTRY_FULL)
            continue;

        VexMapEntry *slot = map_find_insert_slot(
            map, old->key, old->hash
        );

        if (!slot)
            vex_unreachable(__FILE__, __LINE__);

        memcpy(slot->key, old->key, map->key_size);
        memcpy(slot->value, old->value, map->value_size);

        slot->hash = old->hash;
        slot->state = ENTRY_FULL;
        ++map->length;
    }

    map_release_entries(
        old_entries, old_capacity, map->key_size, map->value_size
    );
}

VexHashMap *vex_map_new(
    size_t key_size,
    size_t value_size,
    uint64_t (*hasher)(const void *),
    bool (*equals)(const void *, const void *)
)
{
    if (key_size == 0 || value_size == 0)
        vex_panic("zero-sized hash map key or value",
                  sizeof("zero-sized hash map key or value") - 1,
                  __FILE__, __LINE__);

    if ((!hasher || !equals) && key_size != sizeof(VexStr))
        vex_panic("default hash map callbacks require VexStr keys",
                  sizeof("default hash map callbacks require VexStr keys") - 1,
                  __FILE__, __LINE__);

    VexHashMap *map = (VexHashMap *)vex_alloc_zeroed(
        sizeof(*map), MAP_ALIGNMENT
    );

    map->key_size = key_size;
    map->value_size = value_size;
    map->hasher = hasher ? hasher : map_string_hash;
    map->equals = equals ? equals : map_string_equals;
    map->capacity = MAP_INITIAL_CAPACITY;
    map->entries = map_allocate_entries(
        map->capacity, key_size, value_size
    );

    return map;
}

void vex_map_insert(VexHashMap *map, const void *key, const void *value)
{
    map_validate(map);

    if (!key || !value)
        vex_panic_null(__FILE__, __LINE__);

    /* Copy arguments before any possible rehash. */
    void *key_copy = vex_alloc(map->key_size, MAP_ALIGNMENT);
    void *value_copy = vex_alloc(map->value_size, MAP_ALIGNMENT);

    memcpy(key_copy, key, map->key_size);
    memcpy(value_copy, value, map->value_size);

    uint64_t hash = map->hasher(key_copy);

    VexMapEntry *existing = map_find_existing(map, key_copy, hash);

    if (existing) {
        memcpy(existing->value, value_copy, map->value_size);
        vex_free(key_copy, map->key_size, MAP_ALIGNMENT);
        vex_free(value_copy, map->value_size, MAP_ALIGNMENT);
        return;
    }

    /* Keep the table at or below 70% live occupancy. */
    if (map->length >= map->capacity - (map->capacity * 3 / 10)) {
        if (map->capacity > SIZE_MAX / 2)
            vex_panic_overflow(__FILE__, __LINE__);

        map_rehash(map, map->capacity * 2);
    }

    VexMapEntry *slot = map_find_insert_slot(map, key_copy, hash);

    if (!slot)
        vex_unreachable(__FILE__, __LINE__);

    memcpy(slot->key, key_copy, map->key_size);
    memcpy(slot->value, value_copy, map->value_size);

    slot->hash = hash;
    slot->state = ENTRY_FULL;
    ++map->length;

    vex_free(key_copy, map->key_size, MAP_ALIGNMENT);
    vex_free(value_copy, map->value_size, MAP_ALIGNMENT);
}

void *vex_map_get(const VexHashMap *map, const void *key)
{
    map_validate(map);

    if (!key)
        vex_panic_null(__FILE__, __LINE__);

    uint64_t hash = map->hasher(key);
    VexMapEntry *entry = map_find_existing(map, key, hash);

    return entry ? entry->value : NULL;
}

bool vex_map_remove(VexHashMap *map, const void *key)
{
    map_validate(map);

    if (!key)
        vex_panic_null(__FILE__, __LINE__);

    uint64_t hash = map->hasher(key);
    VexMapEntry *entry = map_find_existing(map, key, hash);

    if (!entry)
        return false;

    entry->state = ENTRY_DEAD;
    --map->length;

    return true;
}

size_t vex_map_len(const VexHashMap *map)
{
    map_validate(map);
    return map->length;
}

void vex_map_free(VexHashMap *map)
{
    if (!map)
        return;

    map_validate(map);

    map_release_entries(
        map->entries, map->capacity, map->key_size, map->value_size
    );

    vex_free(map, sizeof(*map), MAP_ALIGNMENT);
}
