#include <esp_log.h>
#include <stdint.h>
#include <freertos/FreeRTOS.h>
#include "radio_dial_module.h"
#include "sound_control.h"
#include "speaker_module.h"
#include "station_control.h"
#include "track_reader_module.h"
#include "env.h"

void app_main() {
    const size_t sound_buffer_size = 256 * sizeof(uint16_t);

    speaker_io_config_t speaker_io = {
        .bclk = ENV_SPEAKER_BCLK,
        .data_out = ENV_SPEAKER_DATA_OUT,
        .ws = ENV_SPEAKER_WS,
    };
    speaker_handle_t speaker_handle;
    ESP_ERROR_CHECK(construct_speaker(speaker_io, sound_buffer_size, 2, 10, &speaker_handle));

    track_reader_io_config_t reader_io = {
        .cs = ENV_TRACK_READER_CS,
        .miso = ENV_TRACK_READER_MISO,
        .mosi = ENV_TRACK_READER_MOSI,
        .sck = ENV_TRACK_READER_SCK,
    };
    track_reader_handle_t reader_handle;
    ESP_ERROR_CHECK(construct_track_reader(reader_io, &reader_handle));

    radio_dial_io_config_t dial_io = {
        .s1 = ENV_RADIO_DIAL_S1,
        .s2 = ENV_RADIO_DIAL_S2,
        .key = ENV_RADIO_DIAL_KEY,
    };
    radio_dial_handle_t dial_handle;
    ESP_ERROR_CHECK(contruct_radio_dial(dial_io, ENV_RADIO_DIAL_POSITION_KEY, &dial_handle));

    char track_file_names[STATION_TRACK_COUNT][STATION_TRACK_NAME_LENGTH] = ENV_TRACK_FOLDER_NAMES;
    station_control_handle_t station_control;
    ESP_ERROR_CHECK(construct_station_control(dial_handle, NULL, reader_handle, &station_control, track_file_names));

    sound_control_handle_t sound_control;
    ESP_ERROR_CHECK(construct_sound_control(station_control, speaker_handle, sound_buffer_size, &sound_control));
}
