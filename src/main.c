#include <esp_log.h>
#include "radio_dial.h"

radio_dial_config_t radio_dial_config = {
    .s1 = 1,
    .s2 = 2,
    .key = 3,
};

void app_main() {
    radio_dial_config.event_queue = xQueueCreate(10, sizeof(radio_dial_event_t));

    ESP_ERROR_CHECK(init_radio_dial(&radio_dial_config));
    ESP_LOGI("MAIN", "DONE");
}
