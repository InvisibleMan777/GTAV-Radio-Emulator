#include <esp_log.h>
#include "radio_dial.h"

void app_main() {
    radio_dial_io_config_t dial_io = {
        .s1 = 1,
        .s2 = 2,
        .key = 3,
    };
    radio_dial_handle_t dial_handle;

    ESP_ERROR_CHECK(contruct_radio_dial(dial_io, &dial_handle));

    radio_dial_event_t dial_event;
    ESP_ERROR_CHECK(rec_from_radio_dial_queue(dial_handle, &dial_event));

    ESP_LOGI("MAIN", "DONE");
}
