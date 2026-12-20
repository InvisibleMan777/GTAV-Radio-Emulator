#include <string.h>
#include <stdlib.h>

#include <esp_log.h>
#include <freertos/FreeRTOS.h>
#include <freertos/semphr.h>
#include <freertos/task.h>

#include "error_handling_util.h"
#include "station_control.h"

#define TAG "STATION_CONTROL"

struct station_control_context {
    radio_dial_handle_t radio_dial;
    lcd_display_handle_t lcd_display;
    track_reader_handle_t track_reader;
    char track_file_names[STATION_TRACK_COUNT][STATION_TRACK_NAME_LENGTH];
    track_handle_t tracks[STATION_TRACK_COUNT];
    QueueHandle_t message_box;
    SemaphoreHandle_t tracks_mutex;
    TaskHandle_t task;
    uint8_t current_position;
};

static void station_control_task(void *arg) {
    station_control_handle_t handle = arg;
    radio_dial_event_t event;

    while (true) {
        esp_err_t err = rec_from_radio_dial_queue(handle->radio_dial, &event);
        if (err != ESP_OK) {
            ESP_LOGW(TAG, "failed to receive radio dial event: %s", esp_err_to_name(err));
            continue;
        }
        if (event.type == RADIO_DIAL_EVENT_POSITION_CHANGE && event.value < STATION_DIAL_POSITION_COUNT) {
            if (event.value == handle->current_position) {
                continue;
            }
            if (xSemaphoreTake(handle->tracks_mutex, portMAX_DELAY) != pdTRUE) {
                continue;
            }

            track_handle_t selected_track = NULL;
            if (event.value > 0) {
                size_t track_index = event.value - 1;
                selected_track = handle->tracks[track_index];
                if (selected_track == NULL) {
                    ESP_LOGW(TAG, "track %s is unavailable", handle->track_file_names[track_index]);
                }
            }
            if (xQueueOverwrite(handle->message_box, &selected_track) != pdPASS) {
                xSemaphoreGive(handle->tracks_mutex);
                ESP_LOGW(TAG, "failed to update messagebox");
                continue;
            }

            handle->current_position = event.value;
            if (event.value == 0) {
                ESP_LOGI(TAG, "dial switched to position 0 (off)");
            } else if (selected_track != NULL) {
                ESP_LOGI(TAG, "dial switched to position %u: %s", event.value, handle->track_file_names[event.value - 1]);
            } else {
                ESP_LOGW(TAG, "dial switched to position %u: %s (track unavailable)", event.value, handle->track_file_names[event.value - 1]);
            }
            xSemaphoreGive(handle->tracks_mutex);
        }
    }
}

esp_err_t construct_station_control(
    radio_dial_handle_t radio_dial,
    lcd_display_handle_t lcd_display,
    track_reader_handle_t track_reader,
    station_control_handle_t *handle,
    char track_file_names[STATION_TRACK_COUNT][STATION_TRACK_NAME_LENGTH]
) {
    RETURN_IF_ERROR(handle == NULL || track_reader == NULL || track_file_names == NULL ? ESP_ERR_INVALID_ARG : ESP_OK, TAG, "invalid construction arguments", {});
    *handle = NULL;

    uint8_t initial_position = 0;
    if (radio_dial != NULL) {
        esp_err_t position_err = get_radio_dial_position(radio_dial, &initial_position);
        RETURN_IF_ERROR(position_err, TAG, "failed to get initial dial position", {});
    }

    for (size_t i = 0; i < STATION_TRACK_COUNT; i++) {
        if (track_file_names[i][0] == '\0' ||
            memchr(track_file_names[i], '\0', STATION_TRACK_NAME_LENGTH) == NULL) {
            return ESP_ERR_INVALID_ARG;
        }
    }

    station_control_handle_t context = calloc(1, sizeof(*context));
    RETURN_IF_ERROR(context == NULL ? ESP_ERR_NO_MEM : ESP_OK, TAG, "memory allocation failed", {});

    context->radio_dial = radio_dial;
    context->lcd_display = lcd_display;
    context->track_reader = track_reader;
    context->current_position = initial_position;
    memcpy(context->track_file_names, track_file_names, sizeof(context->track_file_names));
    context->message_box = xQueueCreate(1, sizeof(track_handle_t));
    context->tracks_mutex = xSemaphoreCreateMutex();
    RETURN_IF_ERROR(context->message_box == NULL || context->tracks_mutex == NULL ? ESP_ERR_NO_MEM : ESP_OK, TAG, "station resources creation failed", {
        if (context->message_box != NULL) vQueueDelete(context->message_box);
        if (context->tracks_mutex != NULL) vSemaphoreDelete(context->tracks_mutex);
        free(context);
    });

    esp_err_t err;
    for (size_t i = 0; i < STATION_TRACK_COUNT; i++) {
        do {
            err = construct_track(track_reader, context->track_file_names[i], &context->tracks[i]);
            if (err == ESP_FAIL || err == ESP_ERR_TIMEOUT || err == ESP_ERR_INVALID_STATE) {
                ESP_LOGW(TAG, "temporary storage error initializing %s; retrying", context->track_file_names[i]);
                vTaskDelay(pdMS_TO_TICKS(500));
            }
        } while (err == ESP_FAIL || err == ESP_ERR_TIMEOUT || err == ESP_ERR_INVALID_STATE);

        if (err != ESP_OK) {
            if (i == 0) {
                RETURN_IF_ERROR(err, TAG, "failed to initialize required first track", {
                    vQueueDelete(context->message_box);
                    vSemaphoreDelete(context->tracks_mutex);
                    free(context);
                });
            }
            ESP_LOGW(TAG, "failed to initialize track %s: %s", context->track_file_names[i], esp_err_to_name(err));
        }
    }
    track_handle_t initial_track = initial_position == 0 ? NULL : context->tracks[initial_position - 1];
    if (initial_position == 0) {
        ESP_LOGI(TAG, "startup dial position is 0; station is off");
    } else if (initial_track != NULL) {
        ESP_LOGI(TAG, "startup dial position %u selects %s", initial_position, context->track_file_names[initial_position - 1]);
    }
    if (initial_position > 0 && initial_track == NULL) {
        ESP_LOGW(TAG, "saved dial position %u selects an unavailable track", initial_position);
    }
    err = xQueueOverwrite(context->message_box, &initial_track) == pdPASS ? ESP_OK : ESP_FAIL;
    RETURN_IF_ERROR(err, TAG, "failed to initialize station messagebox", {
        for (size_t i = 0; i < STATION_TRACK_COUNT; i++) {
            if (context->tracks[i] != NULL) destruct_track(context->tracks[i]);
        }
        vQueueDelete(context->message_box);
        vSemaphoreDelete(context->tracks_mutex);
        free(context);
    });

    if (radio_dial != NULL) {
        BaseType_t task_created = xTaskCreate(station_control_task, "station_control", 3072, context, 5, &context->task);
        err = task_created == pdPASS ? ESP_OK : ESP_ERR_NO_MEM;
        RETURN_IF_ERROR(err, TAG, "failed to create station task", {
            for (size_t i = 0; i < STATION_TRACK_COUNT; i++) {
                if (context->tracks[i] != NULL) destruct_track(context->tracks[i]);
            }
            vQueueDelete(context->message_box);
            vSemaphoreDelete(context->tracks_mutex);
            free(context);
        });
    }

    *handle = context;
    ESP_LOGI(TAG, "constructed with %d tracks", STATION_TRACK_COUNT);
    return ESP_OK;
}

esp_err_t rec_from_current_station_message_box(station_control_handle_t handle, track_handle_t *track) {
    RETURN_IF_ERROR(handle == NULL || track == NULL ? ESP_ERR_INVALID_ARG : ESP_OK, TAG, "invalid messagebox arguments", {});

    BaseType_t received = xQueuePeek(handle->message_box, track, portMAX_DELAY);
    RETURN_IF_ERROR(received == pdTRUE ? ESP_OK : ESP_ERR_TIMEOUT, TAG, "failed to peek station messagebox", {});
    return ESP_OK;
}

esp_err_t destruct_station_control(station_control_handle_t handle) {
    RETURN_IF_ERROR(handle == NULL ? ESP_ERR_INVALID_ARG : ESP_OK, TAG, "handle is NULL", {});

    RETURN_IF_ERROR(xSemaphoreTake(handle->tracks_mutex, portMAX_DELAY) == pdTRUE ? ESP_OK : ESP_ERR_TIMEOUT, TAG, "failed to acquire tracks mutex", {});
    if (handle->task != NULL) {
        vTaskDelete(handle->task);
    }

    esp_err_t result = ESP_OK;
    for (size_t i = 0; i < STATION_TRACK_COUNT; i++) {
        if (handle->tracks[i] != NULL) {
            esp_err_t err = destruct_track(handle->tracks[i]);
            if (result == ESP_OK && err != ESP_OK) {
                result = err;
            }
        }
    }

    vQueueDelete(handle->message_box);
    xSemaphoreGive(handle->tracks_mutex);
    vSemaphoreDelete(handle->tracks_mutex);
    free(handle);
    return result;
}
