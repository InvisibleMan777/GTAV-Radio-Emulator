#include <stdint.h>
#include <stdlib.h>

#include <esp_log.h>

#include "error_handling_util.h"
#include "track_cursor_util.h"

#define TAG "TRACK_CURSOR"
#define INITIAL_CAPACITY 8

typedef struct {
    track_handle_t track;
    track_cursor_t cursor;
} track_cursor_entry_t;

struct track_cursor_map {
    track_cursor_entry_t *entries;
    size_t count;
    size_t capacity;
};

static size_t hash_track_handle(track_handle_t track) {
    uintptr_t value = (uintptr_t)track;
    value ^= value >> 4;
    value *= (uintptr_t)0x9E3779B1u;
    value ^= value >> 16;
    return (size_t)value;
}

static void insert_entry(track_cursor_entry_t *entries, size_t capacity, track_cursor_entry_t entry) {
    size_t index = hash_track_handle(entry.track) & (capacity - 1);
    while (entries[index].track != NULL) {
        index = (index + 1) & (capacity - 1);
    }
    entries[index] = entry;
}

static esp_err_t grow_map(track_cursor_map_handle_t map) {
    size_t new_capacity = map->capacity == 0 ? INITIAL_CAPACITY : map->capacity * 2;
    if (new_capacity < map->capacity || new_capacity > SIZE_MAX / sizeof(*map->entries)) {
        return ESP_ERR_NO_MEM;
    }

    track_cursor_entry_t *entries = calloc(new_capacity, sizeof(*entries));
    if (entries == NULL) {
        return ESP_ERR_NO_MEM;
    }
    for (size_t i = 0; i < map->capacity; i++) {
        if (map->entries[i].track != NULL) {
            insert_entry(entries, new_capacity, map->entries[i]);
        }
    }

    free(map->entries);
    map->entries = entries;
    map->capacity = new_capacity;
    return ESP_OK;
}

esp_err_t create_track_cursor_map(track_cursor_map_handle_t *map) {
    RETURN_IF_ERROR(map == NULL ? ESP_ERR_INVALID_ARG : ESP_OK, TAG, "map output is NULL", {});
    *map = calloc(1, sizeof(**map));
    RETURN_IF_ERROR(*map == NULL ? ESP_ERR_NO_MEM : ESP_OK, TAG, "map allocation failed", {});
    return ESP_OK;
}

esp_err_t get_track_cursor(track_cursor_map_handle_t map, track_handle_t track, track_cursor_t **cursor) {
    RETURN_IF_ERROR(map == NULL || track == NULL || cursor == NULL ? ESP_ERR_INVALID_ARG : ESP_OK, TAG, "invalid lookup arguments", {});

    if (map->capacity != 0) {
        size_t index = hash_track_handle(track) & (map->capacity - 1);
        for (size_t probe = 0; probe < map->capacity; probe++) {
            track_cursor_entry_t *entry = &map->entries[index];
            if (entry->track == track) {
                *cursor = &entry->cursor;
                return ESP_OK;
            }
            if (entry->track == NULL) {
                break;
            }
            index = (index + 1) & (map->capacity - 1);
        }
    }

    uint32_t size_bytes;
    esp_err_t err = get_track_size(track, &size_bytes);
    RETURN_IF_ERROR(err, TAG, "failed to get track size", {});
    RETURN_IF_ERROR(size_bytes == 0 ? ESP_ERR_INVALID_SIZE : ESP_OK, TAG, "track is empty", {});

    if (map->capacity == 0 || map->count >= map->capacity - map->capacity / 4) {
        err = grow_map(map);
        RETURN_IF_ERROR(err, TAG, "failed to grow cursor map", {});
    }

    track_cursor_entry_t new_entry = {
        .track = track,
        .cursor = {
            .size_bytes = size_bytes,
            .current_byte = 0,
        },
    };
    insert_entry(map->entries, map->capacity, new_entry);
    map->count++;

    size_t index = hash_track_handle(track) & (map->capacity - 1);
    while (map->entries[index].track != track) {
        index = (index + 1) & (map->capacity - 1);
    }
    *cursor = &map->entries[index].cursor;
    return ESP_OK;
}

void destroy_track_cursor_map(track_cursor_map_handle_t map) {
    if (map != NULL) {
        free(map->entries);
        free(map);
    }
}
