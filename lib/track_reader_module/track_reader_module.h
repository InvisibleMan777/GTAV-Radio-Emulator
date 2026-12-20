#ifndef TRACK_READER_MODULE_H
#define TRACK_READER_MODULE_H

#include <stddef.h>
#include <stdint.h>

#include <driver/gpio.h>
#include <esp_err.h>

typedef struct {
    gpio_num_t cs;
    gpio_num_t sck;
    gpio_num_t mosi;
    gpio_num_t miso;
} track_reader_io_config_t;

typedef struct track *track_handle_t;

typedef struct track_reader_context *track_reader_handle_t;

esp_err_t construct_track_reader(track_reader_io_config_t io_config, track_reader_handle_t *reader_handle);

esp_err_t destruct_track_reader_module(track_reader_handle_t reader_handle);

esp_err_t construct_track(track_reader_handle_t reader_handle, const char *folder_name, track_handle_t *track_handle);

esp_err_t destruct_track(track_handle_t track_handle);

esp_err_t open_track_stream(track_handle_t track_handle);

esp_err_t close_track_stream(track_handle_t track_handle);

// Returns the WAV audio-data size, excluding the RIFF/WAVE header.
esp_err_t get_track_size(track_handle_t track_handle, uint32_t *track_size);

// starting_byte is relative to the WAV data chunk; bytes beyond it are zero-filled.
esp_err_t load_track_part(track_handle_t track_handle, uint32_t starting_byte, void *buffer, size_t size);

#endif