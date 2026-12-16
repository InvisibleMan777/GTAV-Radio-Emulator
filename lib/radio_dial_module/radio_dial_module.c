#include <driver/gpio.h>
#include <freertos/FreeRTOS.h>
#include <esp_check.h>

#include "error_handling_util.h"
#include "radio_dial_module.h"

#define TAG "RADIO_DIAL"

typedef struct radio_dial_context {
    radio_dial_io_config_t io_config;
    QueueHandle_t event_queue;
    uint8_t position;
} radio_dial_context_t;

// ISR Turning of the dial, puts the new position in the queue
static void IRAM_ATTR radio_dial_position_isr(void *arg) {
    BaseType_t higher_priority_task_woken = pdFALSE;
    radio_dial_context_t *context = arg;

    // Increment if s2, decrement if not s2, wrap around 0-18
    context->position = (context->position + (gpio_get_level(context->io_config.s2) ? 1 : 18)) % 19;
    radio_dial_event_t event = {
        .type = RADIO_DIAL_EVENT_POSITION_CHANGE,
        .value = context->position,
    };
    xQueueSendFromISR(context->event_queue, &event, &higher_priority_task_woken);

    portYIELD_FROM_ISR(higher_priority_task_woken);
}

// ISR Pressing of the dial, puts press-event in queue
static void IRAM_ATTR radio_dial_button_isr(void *arg) {
    BaseType_t higher_priority_task_woken = pdFALSE;
    radio_dial_context_t *context = arg;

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

    // Asure interupt service is installed
    esp_err_t err = gpio_install_isr_service(0);
    // Invalid state means already installed, so ignore that error
    if (err != ESP_ERR_INVALID_STATE) {
        RETURN_IF_ERROR(err, TAG, "failed to enable interrupts", {});
    }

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

esp_err_t contruct_radio_dial(radio_dial_io_config_t io_config, uint8_t initial_position, radio_dial_handle_t *handle) {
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
    context->position = initial_position % 19;

    // Init IO
    RETURN_IF_ERROR(init_io(context), TAG, "init IO failed", {
        vQueueDelete(event_queue);
        free(context);
    });

    // Encompas context in handle
    if (handle != NULL) {
        *handle = (radio_dial_handle_t) context;
    }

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
    free(context);

    ESP_LOGI(TAG, "destructed");
    return ESP_OK;
}
