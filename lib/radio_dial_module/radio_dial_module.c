#include <driver/gpio.h>
#include <freertos/FreeRTOS.h>
#include <esp_check.h>
#include <nvs.h>
#include <nvs_flash.h>
#include <esp_timer.h>
#include <string.h>

#include "error_handling_util.h"
#include "radio_dial_module.h"

#define TAG "RADIO_DIAL"
#define DIAL_POSITION_KEY_SIZE 16
#define ROTARY_DEBOUNCE_US 100000
#define BUTTON_DEBOUNCE_US 30000

typedef struct radio_dial_context {
    radio_dial_io_config_t io_config;
    QueueHandle_t event_queue;
    uint8_t position;
    nvs_handle_t position_nvs;
    char position_key[DIAL_POSITION_KEY_SIZE];
    int64_t last_rotary_interrupt_us;
    int64_t last_button_interrupt_us;
} radio_dial_context_t;

// ISR Turning of the dial, queues the direction for task-context processing.
static void IRAM_ATTR radio_dial_position_isr(void *arg) {
    BaseType_t higher_priority_task_woken = pdFALSE;
    radio_dial_context_t *context = arg;

    int64_t now_us = esp_timer_get_time();
    if (now_us - context->last_rotary_interrupt_us < ROTARY_DEBOUNCE_US) {
        return;
    }
    context->last_rotary_interrupt_us = now_us;

    radio_dial_event_t event = {
        .type = RADIO_DIAL_EVENT_POSITION_CHANGE,
        .value = gpio_get_level(context->io_config.s2) ? 1 : 0,
    };
    xQueueSendFromISR(context->event_queue, &event, &higher_priority_task_woken);

    portYIELD_FROM_ISR(higher_priority_task_woken);
}

// ISR Pressing of the dial, puts press-event in queue
static void IRAM_ATTR radio_dial_button_isr(void *arg) {
    BaseType_t higher_priority_task_woken = pdFALSE;
    radio_dial_context_t *context = arg;

    int64_t now_us = esp_timer_get_time();
    if (now_us - context->last_button_interrupt_us < BUTTON_DEBOUNCE_US) {
        return;
    }
    context->last_button_interrupt_us = now_us;

    radio_dial_event_t event = {
        .type = RADIO_DIAL_EVENT_PRESS,
        .value = 0,
    };
    xQueueSendFromISR(context->event_queue, &event, &higher_priority_task_woken);

    portYIELD_FROM_ISR(higher_priority_task_woken);
}

// Configure IO pins and Interups
static esp_err_t init_io(radio_dial_context_t *context) {
    // Config pins
    gpio_config_t io_config = {
        .pin_bit_mask = (1ULL << context->io_config.s1) | (1ULL << context->io_config.s2) | (1ULL << context->io_config.key),
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_ENABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    RETURN_IF_ERROR(gpio_config(&io_config), TAG, "configure GPIO inputs failed", {});

    esp_err_t isr_service_err = gpio_install_isr_service(0);
    RETURN_IF_ERROR(ENSURE_OK_OR_ALREADY_INITIALIZED(isr_service_err), TAG, "failed to enable GPIO interrupts", {});

    // Add interups
    RETURN_IF_ERROR(gpio_isr_handler_add(context->io_config.s1, radio_dial_position_isr, context), TAG, "register S1 ISR failed", {});
    RETURN_IF_ERROR(gpio_isr_handler_add(context->io_config.key, radio_dial_button_isr, context), TAG, "register key ISR failed", {
        gpio_isr_handler_remove(context->io_config.s1);
    });

    // Configure interups
    RETURN_IF_ERROR(gpio_set_intr_type(context->io_config.s1, GPIO_INTR_POSEDGE), TAG, "configure interrupt for S1 failed", {
        gpio_isr_handler_remove(context->io_config.s1);
        gpio_isr_handler_remove(context->io_config.key);
    });
    RETURN_IF_ERROR(gpio_set_intr_type(context->io_config.key, GPIO_INTR_NEGEDGE), TAG, "configure interrupt for key failed", {
        gpio_isr_handler_remove(context->io_config.s1);
        gpio_isr_handler_remove(context->io_config.key);
    });

    ESP_LOGI(TAG, "io initialized");
    return ESP_OK;
}

esp_err_t load_radio_dial_position(const char *position_key, uint8_t *position) {
    RETURN_IF_ERROR(
        position_key == NULL || position_key[0] == '\0' || strnlen(position_key, DIAL_POSITION_KEY_SIZE) >= DIAL_POSITION_KEY_SIZE || position == NULL
            ? ESP_ERR_INVALID_ARG
            : ESP_OK,
        TAG,
        "invalid position arguments",
        {}
    );

    esp_err_t init_err = nvs_flash_init();
    RETURN_IF_ERROR(ENSURE_OK_OR_ALREADY_INITIALIZED(init_err), TAG, "failed to initialize NVS", {});

    nvs_handle_t position_nvs;
        esp_err_t err = nvs_open("radio_dial", NVS_READWRITE, &position_nvs);
    RETURN_IF_ERROR(err, TAG, "failed to open dial position in NVS", {});

    err = nvs_get_u8(position_nvs, position_key, position);
    nvs_close(position_nvs);
    if (err == ESP_ERR_NVS_NOT_FOUND) {
        *position = 0;
        return ESP_OK;
    }
    RETURN_IF_ERROR(err, TAG, "failed to read dial position from NVS", {});

    if (*position >= RADIO_DIAL_POSITION_COUNT) {
        *position = 0;
    }
    return ESP_OK;
}

esp_err_t contruct_radio_dial(
    radio_dial_io_config_t io_config,
    const char *position_key,
    radio_dial_handle_t *handle
) {
    RETURN_IF_ERROR(
        handle == NULL || position_key == NULL || position_key[0] == '\0' || strnlen(position_key, DIAL_POSITION_KEY_SIZE) >= DIAL_POSITION_KEY_SIZE
            ? ESP_ERR_INVALID_ARG
            : ESP_OK,
        TAG,
        "invalid construction arguments",
        {}
    );
    *handle = NULL;

    // Create context
    radio_dial_context_t *context = malloc(sizeof(radio_dial_context_t));
    RETURN_IF_ERROR(context == NULL ? ESP_ERR_NO_MEM : ESP_OK, TAG, "memory allocation failed", {});

    // Init event queue
    QueueHandle_t event_queue = xQueueCreate(10, sizeof(radio_dial_event_t));
    RETURN_IF_ERROR(event_queue == NULL ? ESP_ERR_NO_MEM : ESP_OK, TAG, "queue initalisation failed", {
        free(context);
    });

    // Init context
    context->io_config = io_config;
    context->event_queue = event_queue;
    context->last_rotary_interrupt_us = 0;
    context->last_button_interrupt_us = 0;
    memcpy(context->position_key, position_key, strlen(position_key) + 1);
    esp_err_t err = load_radio_dial_position(context->position_key, &context->position);
    RETURN_IF_ERROR(err, TAG, "failed to load dial position", {
        vQueueDelete(event_queue);
        free(context);
    });

    err = nvs_open("radio_dial", NVS_READWRITE, &context->position_nvs);
    RETURN_IF_ERROR(err, TAG, "failed to open dial position in NVS", {
        vQueueDelete(event_queue);
        free(context);
    });

    err = nvs_set_u8(context->position_nvs, context->position_key, context->position);
    RETURN_IF_ERROR(err, TAG, "failed to initialize dial position in NVS", {
        nvs_close(context->position_nvs);
        vQueueDelete(event_queue);
        free(context);
    });
    err = nvs_commit(context->position_nvs);
    RETURN_IF_ERROR(err, TAG, "failed to commit initial dial position", {
        nvs_close(context->position_nvs);
        vQueueDelete(event_queue);
        free(context);
    });

    // Init IO
    RETURN_IF_ERROR(init_io(context), TAG, "init IO failed", {
        vQueueDelete(event_queue);
        nvs_close(context->position_nvs);
        free(context);
    });

    // Encompas context in handle
    *handle = (radio_dial_handle_t) context;

    ESP_LOGI(TAG, "constructed");
    return ESP_OK;
}

esp_err_t rec_from_radio_dial_queue(radio_dial_handle_t handle, radio_dial_event_t *buffer) {
    // Check arguments
    RETURN_IF_ERROR(handle == NULL ? ESP_ERR_INVALID_ARG : ESP_OK, TAG, "handle is NULL", {});

    // Expose context
    radio_dial_context_t *context = handle;

    // Receive from queue
    BaseType_t err = xQueueReceive(context->event_queue, buffer, portMAX_DELAY);
    RETURN_IF_ERROR(err != pdTRUE ? ESP_ERR_TIMEOUT : ESP_OK, TAG, "timeout fetchin fetching from queue", {});

    if (buffer->type == RADIO_DIAL_EVENT_POSITION_CHANGE) {
        context->position = (context->position + (buffer->value ? 1 : RADIO_DIAL_POSITION_COUNT - 1)) % RADIO_DIAL_POSITION_COUNT;
        ESP_LOGI(TAG, "dial position changed to %u", context->position);
        buffer->value = context->position;
        esp_err_t save_err = nvs_set_u8(context->position_nvs, context->position_key, context->position);
        if (save_err == ESP_OK) {
            save_err = nvs_commit(context->position_nvs);
        }
        if (save_err != ESP_OK) {
            ESP_LOGE(TAG, "failed to save dial position to NVS: %s", esp_err_to_name(save_err));
        }
    }

    return ESP_OK;
}

esp_err_t get_radio_dial_position(radio_dial_handle_t handle, uint8_t *position) {
    RETURN_IF_ERROR(handle == NULL || position == NULL ? ESP_ERR_INVALID_ARG : ESP_OK, TAG, "invalid position arguments", {});
    *position = handle->position;
    return ESP_OK;
}

esp_err_t destruct_radio_dial(radio_dial_handle_t handle) {
    // Check arguments
    RETURN_IF_ERROR(handle == NULL ? ESP_ERR_INVALID_ARG : ESP_OK, TAG, "handle is NULL", {});

    // Expose context
    radio_dial_context_t *context = handle;

    // Free ISR handlers
    RETURN_IF_ERROR(gpio_isr_handler_remove(context->io_config.s1), TAG, "failed to remove s1 isr handler", {});
    RETURN_IF_ERROR(gpio_isr_handler_remove(context->io_config.key), TAG, "failed to remove key isr handler", {});

    // Free content
    vQueueDelete(context->event_queue);
    nvs_close(context->position_nvs);
    free(context);

    ESP_LOGI(TAG, "destructed");
    return ESP_OK;
}
