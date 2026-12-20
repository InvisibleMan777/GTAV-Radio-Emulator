#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include <esp_log.h>
#include <freertos/FreeRTOS.h>
#include <freertos/semphr.h>
#include <freertos/task.h>

#include "error_handling_util.h"
#include "sound_control.h"

#define TAG "SOUND_CONTROL"
#define TRACK_RETRY_DELAY_MS 100

typedef struct sound_control_context {
    station_control_handle_t station_control;
    speaker_handle_t speaker;
    uint8_t *content_buffer;
    SemaphoreHandle_t stopped;
    volatile bool stopping;
    track_handle_t current_track;
    uint32_t current_track_size;
    uint64_t global_chunk;
    size_t buffer_size;
} sound_control_context_t;

static esp_err_t play_next_chunk(sound_control_handle_t context) {
    // Check current track
    track_handle_t track;
    RETURN_IF_ERROR(rec_from_current_station_message_box(context->station_control, &track), TAG, "failed to receive selected track", {});

    // If the track is NULL (no track)
    if (track == NULL) {
        if (context->current_track != NULL) {
            RETURN_IF_ERROR(close_track_stream(context->current_track), TAG, "failed to close track for empty selection", {});
            context->current_track = NULL;
        }

        memset(context->content_buffer, 0, context->buffer_size);

        speaker_buffer_handle_t speaker_buffer;
        RETURN_IF_ERROR(rec_from_free_speaker_buffer_queue(context->speaker, &speaker_buffer), TAG, "failed to get a speaker buffer for silence", {});
        
        RETURN_IF_ERROR(load_into_speaker_playback_queue(context->speaker, speaker_buffer, context->content_buffer, context->buffer_size), TAG, "failed to queue speaker silence", {});
        
        context->global_chunk++;

        return ESP_OK;
    }

    // If the track has switched
    if (track != context->current_track) {
        // close current track
        if (context->current_track != NULL) {
            RETURN_IF_ERROR(close_track_stream(context->current_track), TAG, "failed to close previous track stream", {});
            context->current_track = NULL;
        }

        // prepare next track
        RETURN_IF_ERROR(open_track_stream(track), TAG, "failed to open selected track stream", {});

        context->current_track = track;

        RETURN_IF_ERROR(get_track_size(track, &context->current_track_size), TAG, "failed to get selected track size", {});
        RETURN_IF_ERROR(context->current_track_size == 0 ? ESP_ERR_INVALID_SIZE : ESP_OK, TAG, "selected track is empty", {});
    }

    // Calculate starting byte
    uint32_t starting_byte = (uint32_t)((context->global_chunk * context->buffer_size) % context->current_track_size);

    // Load track_part
    RETURN_IF_ERROR(load_track_part(track, starting_byte, context->content_buffer, context->buffer_size), TAG, "failed to read/load track part", {});

    // receive free speaker buffer to put track_part in
    speaker_buffer_handle_t speaker_buffer;
    RETURN_IF_ERROR(rec_from_free_speaker_buffer_queue(context->speaker, &speaker_buffer), TAG, "failed to get a free speaker buffer", {});

    // Load into speaker playback queue
    RETURN_IF_ERROR(load_into_speaker_playback_queue(context->speaker, speaker_buffer, context->content_buffer, context->buffer_size), TAG, "failed to submit speaker buffer", {});
    
    // Advance by one elapsed audio chunk.
    context->global_chunk++;

    return ESP_OK;
}

static void sound_control_task(void *arg) {
    sound_control_handle_t context = arg;

    while (!context->stopping) {
        esp_err_t err = play_next_chunk(context);

        // if playing failed, log and try again after small delay
        if (err != ESP_OK) {
            ESP_LOGW(TAG, "track playback failed: %s", esp_err_to_name(err));
            vTaskDelay(pdMS_TO_TICKS(500));
        }
    }

    xSemaphoreGive(context->stopped);
    vTaskDelete(NULL);
}

esp_err_t construct_sound_control(
    station_control_handle_t station_control,
    speaker_handle_t speaker,
    size_t buffer_size,
    sound_control_handle_t *handle
) {
    // Check for null pntrs and if buffersize is a multiple of 2 bytes
    RETURN_IF_ERROR(
        station_control == NULL || speaker == NULL || handle == NULL || buffer_size == 0 || buffer_size % sizeof(uint16_t) != 0
            ? ESP_ERR_INVALID_ARG : ESP_OK, TAG,"invalid construction arguments", {}
    );

    // Create context
    sound_control_handle_t context = calloc(1, sizeof(*context));
    RETURN_IF_ERROR(context == NULL ? ESP_ERR_NO_MEM : ESP_OK, TAG, "memory allocation failed", {});

    context->content_buffer = malloc(buffer_size);
    RETURN_IF_ERROR(context->content_buffer == NULL ? ESP_ERR_NO_MEM : ESP_OK, TAG, "buffer allocation failed", { 
        free(context); 
    });
    context->stopped = xSemaphoreCreateBinary();
    RETURN_IF_ERROR(context->stopped == NULL ? ESP_ERR_NO_MEM : ESP_OK, TAG, "stop semaphore creation failed", { 
        free(context->content_buffer); 
        free(context); 
    });

    context->station_control = station_control;
    context->speaker = speaker;
    context->buffer_size = buffer_size;

    // Create Task
    RETURN_IF_ERROR(xTaskCreate(sound_control_task, "sound_control", 4096, context, 5, NULL) != pdPASS ? ESP_ERR_NO_MEM : ESP_OK, TAG, "failed to create sound task", { 
        vSemaphoreDelete(context->stopped); 
        free(context->content_buffer); 
        free(context); 
    });

    *handle = context;
    ESP_LOGI(TAG, "constructed");
    return ESP_OK;
}

esp_err_t destruct_sound_control(sound_control_handle_t handle) {
    RETURN_IF_ERROR(handle == NULL ? ESP_ERR_INVALID_ARG : ESP_OK, TAG, "handle is NULL", {});

    handle->stopping = true;
    RETURN_IF_ERROR(xSemaphoreTake(handle->stopped, portMAX_DELAY) != pdTRUE ? ESP_ERR_TIMEOUT : ESP_OK, TAG, "timed out waiting for sound task", {});

    if (handle->current_track != NULL) {
        RETURN_IF_ERROR(close_track_stream(handle->current_track), TAG, "failed to close active track stream", {
            vSemaphoreDelete(handle->stopped);
            free(handle->content_buffer);
            free(handle);
        });
    }
    vSemaphoreDelete(handle->stopped);
    free(handle->content_buffer);
    free(handle);

    return ESP_OK;
}
