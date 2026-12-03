#include <driver/gpio.h>
#include <freertos/FreeRTOS.h>
#include <esp_check.h>

#include "error_handling_util.h"
#include "radio_dial.h"

#define TAG "RADIO_DIAL"

// ISR Turning of the dial, puts the new position in the queue
static void IRAM_ATTR radio_dial_position_isr(void *arg) {
    static uint8_t position = 0; // position of the dial (0-18) - staticly defined so that it holds it value between ISR calls
    BaseType_t higher_priority_task_woken = pdFALSE;
    radio_dial_config_t *config = arg;

    position = (position + (gpio_get_level(config->s2) ? 1 : 18)) % 19;
    radio_dial_event_t event = {
        .type = POSITION_CHANGE,
        .value = position,
    };
    xQueueSendFromISR(config->event_queue, &event, &higher_priority_task_woken);

    portYIELD_FROM_ISR(higher_priority_task_woken);
}

// ISR Pressing of the dial, puts press-event in queue
static void IRAM_ATTR radio_dial_button_isr(void *arg) {
    BaseType_t higher_priority_task_woken = pdFALSE;
    radio_dial_config_t *config = arg;

    radio_dial_event_t event = {
        .type = BUTTON_PRESS,
        .value = 0,
    };
    xQueueSendFromISR(config->event_queue, &event, &higher_priority_task_woken);

    portYIELD_FROM_ISR(higher_priority_task_woken);
}

// Configure IO pins and Interups
static esp_err_t init_io(radio_dial_config_t *config) {
    // Config pins
    gpio_config_t io_config = {
        .pin_bit_mask = (1ULL << config->s1) | (1ULL << config->s2) | (1ULL << config->key),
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
    RETURN_IF_ERROR(gpio_isr_handler_add(config->s1, radio_dial_position_isr, config), TAG, "register S1 ISR failed", {});
    RETURN_IF_ERROR(gpio_isr_handler_add(config->key, radio_dial_button_isr, config), TAG, "register key ISR failed", {
        gpio_isr_handler_remove(config->s1);
    });

    // Configure interups
    RETURN_IF_ERROR(gpio_set_intr_type(config->s1, GPIO_INTR_POSEDGE), TAG, "configure interrupt for S1 failed", {
        gpio_isr_handler_remove(config->s1);
        gpio_isr_handler_remove(config->key);
    });
    RETURN_IF_ERROR(gpio_set_intr_type(config->key, GPIO_INTR_NEGEDGE), TAG, "configure interrupt for key failed", {
        gpio_isr_handler_remove(config->s1);
        gpio_isr_handler_remove(config->key);
    });

    ESP_LOGI(TAG, "io initialized");
    return ESP_OK;
}

esp_err_t init_radio_dial(radio_dial_config_t *config) {
    // Check arguments
    RETURN_IF_ERROR(config->event_queue == NULL ? ESP_ERR_INVALID_ARG : ESP_OK, TAG, "event_queue is NULL", {});

    // Init IO
    RETURN_IF_ERROR(init_io(config), TAG, "init IO failed", {});

    ESP_LOGI(TAG, "running");
    return ESP_OK;
}
