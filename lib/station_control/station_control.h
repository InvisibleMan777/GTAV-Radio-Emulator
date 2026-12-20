#ifndef STATION_CONTROL_H
#define STATION_CONTROL_H

#include <stdint.h>
#include <esp_err.h>

#include "radio_dial_module.h"
#include "track_reader_module.h"
#include "lcd_display_module.h"

typedef struct station_control_context *station_control_handle_t;

#define STATION_TRACK_COUNT 19
#define STATION_TRACK_NAME_LENGTH 50
#define STATION_DIAL_POSITION_COUNT (STATION_TRACK_COUNT + 1)

esp_err_t construct_station_control(
    radio_dial_handle_t radio_dial,
    lcd_display_handle_t lcd_display,
    track_reader_handle_t track_reader,
    station_control_handle_t *handle,
    char track_file_names[STATION_TRACK_COUNT][STATION_TRACK_NAME_LENGTH]
);

esp_err_t rec_from_current_station_message_box(station_control_handle_t handle, track_handle_t *track);

esp_err_t destruct_station_control(station_control_handle_t handle);

#endif