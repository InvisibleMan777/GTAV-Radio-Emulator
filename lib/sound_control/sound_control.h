#ifndef SOUND_CONTROL_H
#define SOUND_CONTROL_H

#include <stddef.h>
#include <esp_err.h>

#include "station_control.h"
#include "speaker_module.h"

typedef struct sound_control_context *sound_control_handle_t;

esp_err_t construct_sound_control(
    station_control_handle_t station_control, 
    speaker_handle_t speaker,
    size_t buffer_size,
    sound_control_handle_t *handle
);

esp_err_t destruct_sound_control(sound_control_handle_t handle);

#endif