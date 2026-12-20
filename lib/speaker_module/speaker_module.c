#include <driver/i2s_std.h>
#include <esp_log.h>
#include <freertos/FreeRTOS.h>
#include <freertos/queue.h>
#include <freertos/semphr.h>
#include <freertos/task.h>

#include "error_handling_util.h"
#include "speaker_module.h"

#define TAG "SPEAKER"
#define SPEAKER_SAMPLE_RATE 48000
#define SPEAKER_BITS_PER_SAMPLE I2S_DATA_BIT_WIDTH_16BIT

typedef struct speaker_module_context speaker_context_t;
typedef struct speaker_module_buffer speaker_buffer_t;

struct speaker_module_context {
    speaker_io_config_t io_config;
    i2s_chan_handle_t tx_channel;
    QueueHandle_t free_buffer_queue;
    QueueHandle_t playback_queue;
    SemaphoreHandle_t task_stopped;
    speaker_buffer_t *buffers;
    size_t max_buffer_size;
    uint8_t buffer_amount;
    uint8_t volume_percent;
    bool channel_enabled;
};

struct speaker_module_buffer {
    speaker_context_t *owner;
    uint8_t *content;
    size_t content_size;
    bool is_free;
};

static void release_context(speaker_context_t *context) {
    if (context == NULL) {
        return;
    }

    if (context->tx_channel != NULL) {
        if (context->channel_enabled) {
            esp_err_t err = i2s_channel_disable(context->tx_channel);
            if (err != ESP_OK) {
                ESP_LOGE(TAG, "failed to disable I2S channel during cleanup: %s", esp_err_to_name(err));
            }
        }
        esp_err_t err = i2s_del_channel(context->tx_channel);
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "failed to delete I2S channel during cleanup: %s", esp_err_to_name(err));
        }
    }
    if (context->task_stopped != NULL) {
        vSemaphoreDelete(context->task_stopped);
    }
    if (context->free_buffer_queue != NULL) {
        vQueueDelete(context->free_buffer_queue);
    }
    if (context->playback_queue != NULL) {
        vQueueDelete(context->playback_queue);
    }
    if (context->buffers != NULL) {
        for (uint8_t i = 0; i < context->buffer_amount; i++) {
            free(context->buffers[i].content);
        }
        free(context->buffers);
    }
    free(context);
}

// Configure I2S output
static esp_err_t init_io(speaker_context_t *context) {
    RETURN_IF_ERROR(context == NULL ? ESP_ERR_INVALID_ARG : ESP_OK, TAG, "context is NULL", {});

    i2s_chan_config_t channel_config = I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_0, I2S_ROLE_MASTER);
    RETURN_IF_ERROR(i2s_new_channel(&channel_config, &context->tx_channel, NULL), TAG, "failed to create I2S channel", {});

    i2s_std_config_t standard_config = {
        .clk_cfg = I2S_STD_CLK_DEFAULT_CONFIG(SPEAKER_SAMPLE_RATE),
        .slot_cfg = I2S_STD_MSB_SLOT_DEFAULT_CONFIG(SPEAKER_BITS_PER_SAMPLE, I2S_SLOT_MODE_MONO),
        .gpio_cfg = {
            .mclk = I2S_GPIO_UNUSED,
            .bclk = context->io_config.bclk,
            .ws = context->io_config.ws,
            .dout = context->io_config.data_out,
            .din = I2S_GPIO_UNUSED,
            .invert_flags = {
                .mclk_inv = false,
                .bclk_inv = false,
                .ws_inv = false,
            },
        },
    };
    RETURN_IF_ERROR(i2s_channel_init_std_mode(context->tx_channel, &standard_config), TAG, "failed to configure I2S channel", {});
    RETURN_IF_ERROR(i2s_channel_enable(context->tx_channel), TAG, "failed to enable I2S channel", {});
    context->channel_enabled = true;

    ESP_LOGI(TAG, "io initialized");
    return ESP_OK;
}

// Play queued buffers and return them to the free-buffer queue
static void speaker_playback_task(void *arg) {
    speaker_context_t *context = arg;
    if (context == NULL) {
        ESP_LOGE(TAG, "playback task context is NULL");
        vTaskDelete(NULL);
        return;
    }

    speaker_buffer_t *buffer;

    while (xQueueReceive(context->playback_queue, &buffer, portMAX_DELAY) == pdTRUE) {
        if (buffer == NULL) {
            break;
        }

        size_t bytes_written_total = 0;
        while (bytes_written_total < buffer->content_size) {
            size_t bytes_written = 0;
            esp_err_t err = i2s_channel_write(
                context->tx_channel,
                buffer->content + bytes_written_total,
                buffer->content_size - bytes_written_total,
                &bytes_written,
                portMAX_DELAY
            );
            if (err != ESP_OK) {
                ESP_LOGE(TAG, "failed to write audio data: %s", esp_err_to_name(err));
                break;
            }
            if (bytes_written == 0) {
                ESP_LOGE(TAG, "I2S write completed without writing data");
                break;
            }
            bytes_written_total += bytes_written;
        }

        buffer->content_size = 0;
        buffer->is_free = true;
        if (xQueueSend(context->free_buffer_queue, &buffer, portMAX_DELAY) != pdTRUE) {
            ESP_LOGE(TAG, "failed to return buffer to free-buffer queue");
        }
    }

    xSemaphoreGive(context->task_stopped);
    vTaskDelete(NULL);
}

esp_err_t construct_speaker(
    speaker_io_config_t io_config,
    size_t max_buffer_size,
    uint8_t buffer_amount,
    uint8_t volume_percent,
    speaker_handle_t *speaker_handle
) {
    // Check arguments
    RETURN_IF_ERROR(
        speaker_handle == NULL || max_buffer_size == 0 || buffer_amount == 0 || volume_percent > 100 || max_buffer_size % sizeof(int16_t) != 0
            ? ESP_ERR_INVALID_ARG
            : ESP_OK,
        TAG,
        "invalid construction arguments",
        {}
    );
    *speaker_handle = NULL;

    // Create context
    speaker_context_t *context = calloc(1, sizeof(speaker_context_t));
    RETURN_IF_ERROR(context == NULL ? ESP_ERR_NO_MEM : ESP_OK, TAG, "memory allocation failed", {});

    // Init context
    context->io_config = io_config;
    context->max_buffer_size = max_buffer_size;
    context->buffer_amount = buffer_amount;
    context->volume_percent = volume_percent;

    // Init buffer queues
    context->free_buffer_queue = xQueueCreate(buffer_amount, sizeof(speaker_buffer_t *));
    context->playback_queue = xQueueCreate(buffer_amount, sizeof(speaker_buffer_t *));
    context->buffers = calloc(buffer_amount, sizeof(speaker_buffer_t));
    RETURN_IF_ERROR(
        context->free_buffer_queue == NULL || context->playback_queue == NULL || context->buffers == NULL
            ? ESP_ERR_NO_MEM
            : ESP_OK,
        TAG,
        "buffer queue initialisation failed",
        { release_context(context); }
    );

    // Allocate and queue speaker buffers
    for (uint8_t i = 0; i < buffer_amount; i++) {
        speaker_buffer_t *buffer = &context->buffers[i];
        buffer->owner = context;
        buffer->content = malloc(max_buffer_size);
        RETURN_IF_ERROR(buffer->content == NULL ? ESP_ERR_NO_MEM : ESP_OK, TAG, "buffer allocation failed", {
            release_context(context);
        });
        if (xQueueSend(context->free_buffer_queue, &buffer, 0) != pdTRUE) {
            ESP_LOGE(TAG, "failed to initialise free-buffer queue");
            release_context(context);
            return ESP_FAIL;
        }
    }

    // Init IO
    RETURN_IF_ERROR(init_io(context), TAG, "I/O initialisation failed", {
        release_context(context);
    });

    // Create playback task
    context->task_stopped = xSemaphoreCreateBinary();
    RETURN_IF_ERROR(context->task_stopped == NULL ? ESP_ERR_NO_MEM : ESP_OK, TAG, "task semaphore initialisation failed", {
        release_context(context);
    });

    BaseType_t task_created = xTaskCreate(speaker_playback_task, "speaker_playback", 4096, context, 5, NULL);
    RETURN_IF_ERROR(task_created != pdPASS ? ESP_ERR_NO_MEM : ESP_OK, TAG, "failed to create playback task", {
        release_context(context);
    });

    // Expose context in handle
    *speaker_handle = (speaker_handle_t)context;
    ESP_LOGI(TAG, "constructed");
    return ESP_OK;
}

esp_err_t rec_from_free_speaker_buffer_queue(
    speaker_handle_t speaker_handle,
    speaker_buffer_handle_t *speaker_buffer_handle
) {
    // Check arguments
    RETURN_IF_ERROR(speaker_handle == NULL || speaker_buffer_handle == NULL ? ESP_ERR_INVALID_ARG : ESP_OK, TAG, "invalid queue arguments", {});

    // Expose context
    speaker_context_t *context = (speaker_context_t *)speaker_handle;

    // Receive from free-buffer queue
    speaker_buffer_t *buffer;
    BaseType_t received = xQueueReceive(context->free_buffer_queue, &buffer, portMAX_DELAY);
    RETURN_IF_ERROR(received != pdTRUE ? ESP_ERR_TIMEOUT : ESP_OK, TAG, "failed to receive free buffer", {});

    RETURN_IF_ERROR(buffer == NULL ? ESP_ERR_INVALID_STATE : ESP_OK, TAG, "free-buffer queue returned NULL", {});
    buffer->is_free = true;
    *speaker_buffer_handle = (speaker_buffer_handle_t)buffer;
    return ESP_OK;
}

esp_err_t load_into_speaker_playback_queue(
    speaker_handle_t speaker_handle,
    speaker_buffer_handle_t buffer_handle,
    const uint8_t *content,
    size_t content_size
) {
    // Check arguments
    RETURN_IF_ERROR(
        speaker_handle == NULL || buffer_handle == NULL || content == NULL || content_size == 0
            ? ESP_ERR_INVALID_ARG
            : ESP_OK,
        TAG,
        "invalid buffer arguments",
        {}
    );

    // Expose context and buffer
    speaker_context_t *context = (speaker_context_t *)speaker_handle;
    speaker_buffer_t *buffer = (speaker_buffer_t *)buffer_handle;
    RETURN_IF_ERROR(
        buffer->owner != context || !buffer->is_free
            ? ESP_ERR_INVALID_ARG
            : content_size > context->max_buffer_size || content_size % sizeof(int16_t) != 0
                ? ESP_ERR_INVALID_SIZE
                : ESP_OK,
        TAG,
        "invalid buffer handle or content size",
        {}
    );

    // Scale signed 16-bit mono PCM samples and queue for playback
    memcpy(buffer->content, content, content_size);
    if (context->volume_percent != 100) {
        for (size_t i = 0; i < content_size; i += sizeof(int16_t)) {
            int16_t sample;
            memcpy(&sample, buffer->content + i, sizeof(sample));
            int32_t scaled = ((int32_t)sample * context->volume_percent) / 100;
            if (scaled > INT16_MAX) {
                scaled = INT16_MAX;
            } else if (scaled < INT16_MIN) {
                scaled = INT16_MIN;
            }
            int16_t output = (int16_t)scaled;
            memcpy(buffer->content + i, &output, sizeof(output));
        }
    }
    buffer->content_size = content_size;
    buffer->is_free = false;
    RETURN_IF_ERROR(xQueueSend(context->playback_queue, &buffer, 0) != pdTRUE ? ESP_ERR_INVALID_STATE : ESP_OK, TAG, "failed to queue buffer for playback", {
        buffer->is_free = true;
    });
    return ESP_OK;
}

esp_err_t destruct_speaker(speaker_handle_t speaker_handle) {
    // Check arguments
    RETURN_IF_ERROR(speaker_handle == NULL ? ESP_ERR_INVALID_ARG : ESP_OK, TAG, "handle is NULL", {});

    // Expose context
    speaker_context_t *context = (speaker_context_t *)speaker_handle;

    // Stop playback task after it finishes queued buffers
    speaker_buffer_t *stop_signal = NULL;
    RETURN_IF_ERROR(xQueueSend(context->playback_queue, &stop_signal, portMAX_DELAY) != pdTRUE ? ESP_FAIL : ESP_OK, TAG, "failed to stop playback task", {});
    RETURN_IF_ERROR(xSemaphoreTake(context->task_stopped, portMAX_DELAY) != pdTRUE ? ESP_ERR_TIMEOUT : ESP_OK, TAG, "timeout waiting for playback task", {});

    // Disable and delete I2S channel
    if (context->channel_enabled) {
        RETURN_IF_ERROR(i2s_channel_disable(context->tx_channel), TAG, "failed to disable I2S channel", {});
        context->channel_enabled = false;
    }

    RETURN_IF_ERROR(i2s_del_channel(context->tx_channel), TAG, "failed to delete I2S channel", {});
    context->tx_channel = NULL;

    // Free context
    release_context(context);

    ESP_LOGI(TAG, "destructed");
    return ESP_OK;
}