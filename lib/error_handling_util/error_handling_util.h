#ifndef ERROR_HANDLING_UTIL_H
#define ERROR_HANDLING_UTIL_H

// Returns from the encompassing context with the err if err != ESP_OK, and allows for cleanup
#define RETURN_IF_ERROR(err, tag, text, cleanup) \
    do { \
        esp_err_t code = (err); \
        if (code != ESP_OK) { \
            ESP_LOGE(tag, "%s", text); \
            cleanup; \
            return code; \
        } \
    } while (0)

#define ENSURE_OK_OR_ALREADY_INITIALIZED(err) \
    ((err) == ESP_ERR_INVALID_STATE ? ESP_OK : (err))

#endif