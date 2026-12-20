#ifndef TRACK_CURSOR_UTIL_H
#define TRACK_CURSOR_UTIL_H

#include <stdint.h>
#include <esp_err.h>

#include "track_reader_module.h"

typedef struct {
    uint32_t size_bytes;
    uint32_t current_byte;
} track_cursor_t;

typedef struct track_cursor_map *track_cursor_map_handle_t;

esp_err_t create_track_cursor_map(track_cursor_map_handle_t *map);

esp_err_t get_track_cursor(track_cursor_map_handle_t map, track_handle_t track, track_cursor_t **cursor);

void destroy_track_cursor_map(track_cursor_map_handle_t map);

#endif
