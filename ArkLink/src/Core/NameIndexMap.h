#ifndef ARK_LINK_NAME_INDEX_MAP_H
#define ARK_LINK_NAME_INDEX_MAP_H

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

/* Names are borrowed. The symbol array remains in input order, so rehashing
 * never changes ELF indices, relocation targets, or the winning definition. */
typedef struct {
    const char* name;
    uint32_t hash;
    uint32_t index;
} NameIndexEntry;

typedef struct {
    NameIndexEntry* entries;
    size_t count;
    size_t capacity;
} NameIndexMap;

static inline void nim_free(NameIndexMap* map) {
    free(map->entries);
    memset(map, 0, sizeof(*map));
}

static inline uint32_t nim_hash(const char* name) {
    uint32_t hash = 2166136261u;
    while (*name) {
        hash = (hash ^ (unsigned char)*name++) * 16777619u;
    }
    return hash;
}

static inline NameIndexEntry* nim_slot(const NameIndexMap* map, const char* name, uint32_t hash) {
    size_t mask = map->capacity - 1;
    size_t slot = hash & mask;
    while (map->entries[slot].name) {
        NameIndexEntry* entry = &map->entries[slot];
        if (hash == entry->hash && strcmp(entry->name, name) == 0) {
            break;
        }
        slot = (slot + 1) & mask;
    }
    return &map->entries[slot];
}

static inline int nim_lookup(const NameIndexMap* map, const char* name, uint32_t* out_idx) {
    if (!map->capacity || !name) {
        return 0;
    }
    const NameIndexEntry* entry = nim_slot(map, name, nim_hash(name));
    if (!entry->name) {
        return 0;
    }
    if (out_idx) {
        *out_idx = entry->index;
    }
    return 1;
}

static inline int nim_add(NameIndexMap* map, const char* name, uint32_t index) {
    if (!name) {
        return 0;
    }
    if (map->count >= map->capacity - map->capacity / 4) {
        if (map->capacity > SIZE_MAX / 2 / sizeof(NameIndexEntry)) {
            return 0;
        }
        size_t capacity = map->capacity ? map->capacity * 2 : 16;
        NameIndexEntry* entries = (NameIndexEntry*)calloc(capacity, sizeof(*entries));
        if (!entries) {
            return 0;
        }
        NameIndexMap old = *map;
        map->entries = entries;
        map->capacity = capacity;
        for (size_t i = 0; i < old.capacity; i++) {
            NameIndexEntry* entry = &old.entries[i];
            if (entry->name) {
                *nim_slot(map, entry->name, entry->hash) = *entry;
            }
        }
        free(old.entries);
    }
    uint32_t hash = nim_hash(name);
    NameIndexEntry* entry = nim_slot(map, name, hash);
    if (!entry->name) {
        entry->name = name;
        entry->hash = hash;
        entry->index = index;
        map->count++;
    }
    return 1;
}

#endif
