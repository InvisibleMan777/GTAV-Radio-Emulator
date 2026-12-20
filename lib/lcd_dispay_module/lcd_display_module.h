#ifndef LCD_DISPLAY_MODULE_H
#define LCD_DISPLAY_MODULE_H

#include <esp_err.h>

typedef struct {
    
} lcd_display_io_config_t;

typedef struct lcd_display_context *lcd_display_handle_t;

esp_err_t construct_lcd_display(lcd_display_io_config_t io_config, lcd_display_handle_t *handle);

esp_err_t lcd_display_text(lcd_display_handle_t handle, char text[50]);

#endif