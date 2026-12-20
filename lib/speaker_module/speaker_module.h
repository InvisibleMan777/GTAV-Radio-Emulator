#ifndef SPEAKER_MODULE_H
#define SPEAKER_MODULE_H

#include <stddef.h>
#include <stdint.h>

#include <esp_err.h>
#include <driver/gpio.h>

typedef struct {
    gpio_num_t bclk;
    gpio_num_t ws;
    gpio_num_t data_out;
} speaker_io_config_t;

typedef struct speaker_context *speaker_handle_t;

typedef struct speaker_buffer *speaker_buffer_handle_t;

// I2S standard output for 48 kHz, 16-bit mono PCM audio.
// volume_percent is from 0 (mute) to 100 (full scale).
esp_err_t construct_speaker(speaker_io_config_t io_config, size_t max_buffer_size, uint8_t buffer_amount, uint8_t volume_percent, speaker_handle_t *speaker_handle);

// Wait for an available buffer, then submit it with load_speaker_buffer.
esp_err_t rec_from_free_speaker_buffer_queue(speaker_handle_t speaker_handle, speaker_buffer_handle_t *speaker_buffer_handle_t);

// Copy and queue audio for playback; the buffer is returned to the free queue after transmission.
esp_err_t load_into_speaker_playback_queue(speaker_handle_t speaker_handle, speaker_buffer_handle_t buffer_handle, const uint8_t *content, size_t content_size);

esp_err_t destruct_speaker(speaker_handle_t speaker_handle);

#endif