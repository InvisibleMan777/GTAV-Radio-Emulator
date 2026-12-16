#include <esp_log.h>
#include <stdlib.h>
#include "radio_dial_module.h"
#include "speaker_module.h"
#include "track_reader_module.h"
#include "env.h"

#define RADIO_DIAL_S1 ENV_RADIO_DIAL_S1
#define RADIO_DIAL_S2 ENV_RADIO_DIAL_S2
#define RADIO_DIAL_KEY ENV_RADIO_DIAL_KEY

RTC_NOINIT_ATTR uint8_t dial_position;

void app_main() {
    // radio_dial_io_config_t dial_io = {
    //     .s1 = RADIO_DIAL_S1,
    //     .s2 = RADIO_DIAL_S2,
    //     .key = RADIO_DIAL_KEY,
    // };
    // radio_dial_handle_t dial_handle;
    // ESP_ERROR_CHECK(contruct_radio_dial(dial_io, 0, &dial_handle));

    speaker_io_config_t speaker_io = {
        .bclk = 14,
        .data_out = 15,
        .ws = 13,
    };
    speaker_handle_t speaker_handle;
    ESP_ERROR_CHECK(construct_speaker(speaker_io, 256 * sizeof(uint16_t), 2, 10, &speaker_handle));

    track_reader_io_config_t reader_io = {
        .cs = 7,
        .miso = 1,

        .mosi = 5,
        .sck = 2,
    };
    track_reader_handle_t reader_handle;
    ESP_ERROR_CHECK(construct_track_reader_module(reader_io, &reader_handle));

    track_handle_t non_stop_pop_track;
    ESP_ERROR_CHECK(construct_track(reader_handle, "Non-Stop Pop FM", &non_stop_pop_track));

    uint8_t *content_buffer = malloc(256 * sizeof(uint16_t));
    ESP_ERROR_CHECK(content_buffer == NULL ? ESP_ERR_NO_MEM : ESP_OK);
    speaker_buffer_handle_t speaker_buffer;

    uint32_t current_byte = 0;
    uint32_t last_byte;
    ESP_ERROR_CHECK(get_track_size(non_stop_pop_track, &last_byte));

    while (current_byte < last_byte) {
        ESP_ERROR_CHECK(rec_from_free_buffer_queue(speaker_handle, &speaker_buffer));

        ESP_ERROR_CHECK(load_track_part(non_stop_pop_track, current_byte, content_buffer, 256 * sizeof(uint16_t)));

        ESP_ERROR_CHECK(load_speaker_buffer(speaker_handle, speaker_buffer, content_buffer, 256 * sizeof(uint16_t)));

        current_byte += (256 * sizeof(uint16_t));
    }

    ESP_LOGI("MAIN", "DONE");
}
