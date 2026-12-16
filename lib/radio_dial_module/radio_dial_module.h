#ifndef RADIO_DIAL_MODULE_H
#define RADIO_DIAL_MODULE_H

#include <driver/gpio.h>
#include <freertos/FreeRTOS.h>

typedef enum {
    // Change of the position of the dial. `value` in `radio_dial_event_t` will be the new absolute position
    RADIO_DIAL_EVENT_POSITION_CHANGE,
    // Press of the dial, no `value`
    RADIO_DIAL_EVENT_PRESS
} radio_dial_event_type_t;

typedef struct {
    radio_dial_event_type_t type;
    uint8_t value;
} radio_dial_event_t;

typedef struct {
    gpio_num_t s1;
    gpio_num_t s2;
    gpio_num_t key;
} radio_dial_io_config_t;

// Handle for a radio_dial instance
typedef struct radio_dial_context *radio_dial_handle_t;

// Create radio_dial
esp_err_t contruct_radio_dial(radio_dial_io_config_t io_config, uint8_t initial_position, radio_dial_handle_t *handle);
// Recieve from the radio_dial queue. Waits indefinelty (PortMAX delay) for an event.
esp_err_t rec_from_radio_dial_queue(radio_dial_handle_t handle, radio_dial_event_t *buffer);
// Free radio_dial
esp_err_t destruct_radio_dial(radio_dial_handle_t handle);

#endif
