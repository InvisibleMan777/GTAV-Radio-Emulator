#ifndef RADIO_DIAL_H
#define RADIO_DIAL_H

#include <driver/gpio.h>
#include <freertos/FreeRTOS.h>
#include <freertos/queue.h>

typedef enum radio_dial_event_type_t {
    POSITION_CHANGE,
    BUTTON_PRESS
} radio_dial_event_type_t;

typedef struct radio_dial_event_t {
    radio_dial_event_type_t type;
    uint8_t value;
} radio_dial_event_t;

typedef struct radio_dial_config_t {
    gpio_num_t s1;
    gpio_num_t s2;
    gpio_num_t key;
    QueueHandle_t event_queue;
} radio_dial_config_t;

// Also starts the radio dial
esp_err_t init_radio_dial(radio_dial_config_t *config);
// Pause the radio dial task, use `start_radio_dial()` to start again
esp_err_t stop_radio_dial();
// Is already executed by `init_radio_dial`, use when `stop_radio_dial` is used
esp_err_t start_radio_dial();

#endif