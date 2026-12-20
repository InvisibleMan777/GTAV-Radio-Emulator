#include <errno.h>
#include <fcntl.h>
#include <unistd.h>
#include <limits.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <driver/sdspi_host.h>
#include <driver/spi_master.h>
#include <esp_log.h>
#include <freertos/FreeRTOS.h>
#include <freertos/semphr.h>
#include <freertos/task.h>
#include <esp_vfs_fat.h>
#include <sdmmc_cmd.h>

#include "error_handling_util.h"
#include "track_reader_module.h"

#define TAG "TRACK_READER"
#define TRACK_READER_MOUNT_POINT "/sdcard"
#define TRACK_FOLDER_NAME_MAX 49
#define TRACK_FILE_PATH_MAX 80

typedef struct track_reader_context track_reader_context_t;
typedef struct track track_t;

struct track_reader_context {
    sdmmc_card_t *card;
    spi_host_device_t spi_host;
    track_reader_io_config_t io_config;
    SemaphoreHandle_t io_mutex;
    size_t open_tracks;
    bool bus_initialized;
    bool card_mounted;
};

struct track {
    track_reader_handle_t reader_handle;
    FILE *file;
    char file_path[TRACK_FILE_PATH_MAX];
    uint32_t data_offset;
    uint32_t size;
};

static esp_err_t mount_reader(track_reader_context_t *reader) {
    sdmmc_host_t host = SDSPI_HOST_DEFAULT();
    host.max_freq_khz = 5000;

    spi_bus_config_t bus_config = {
        .mosi_io_num = reader->io_config.mosi,
        .miso_io_num = reader->io_config.miso,
        .sclk_io_num = reader->io_config.sck,
        .quadwp_io_num = -1,
        .quadhd_io_num = -1,
        .max_transfer_sz = 4000,
    };
    esp_err_t err = spi_bus_initialize(reader->spi_host, &bus_config, SDSPI_DEFAULT_DMA);
    RETURN_IF_ERROR(err, TAG, "failed to initialize SPI bus", {});
    reader->bus_initialized = true;

    sdspi_device_config_t slot_config = SDSPI_DEVICE_CONFIG_DEFAULT();
    slot_config.host_id = reader->spi_host;
    slot_config.gpio_cs = reader->io_config.cs;

    esp_vfs_fat_mount_config_t mount_config = {
        .format_if_mount_failed = false,
        .max_files = 5,
        .allocation_unit_size = 16 * 1024,
    };
    err = esp_vfs_fat_sdspi_mount(
        TRACK_READER_MOUNT_POINT,
        &host,
        &slot_config,
        &mount_config,
        &reader->card
    );
    RETURN_IF_ERROR(err, TAG, "failed to mount microSD card", {
        esp_err_t free_err = spi_bus_free(reader->spi_host);
        if (free_err == ESP_OK) reader->bus_initialized = false;
        else ESP_LOGE(TAG, "failed to free SPI bus after mount failure: %s", esp_err_to_name(free_err));
    });

    reader->card_mounted = true;
    ESP_LOGI(TAG, "microSD card mounted at %s", TRACK_READER_MOUNT_POINT);
    return ESP_OK;
}

static esp_err_t unmount_reader(track_reader_context_t *reader) {
    if (reader->card_mounted) {
        esp_err_t err = esp_vfs_fat_sdcard_unmount(TRACK_READER_MOUNT_POINT, reader->card);
        RETURN_IF_ERROR(err, TAG, "failed to unmount microSD card", {});
        reader->card = NULL;
        reader->card_mounted = false;
    }

    if (reader->bus_initialized) {
        esp_err_t err = spi_bus_free(reader->spi_host);
        RETURN_IF_ERROR(err, TAG, "failed to free SPI bus", {});
        reader->bus_initialized = false;
    }
    return ESP_OK;
}

static esp_err_t reset_reader(track_reader_context_t *reader) {
    esp_err_t err = unmount_reader(reader);
    RETURN_IF_ERROR(err, TAG, "failed to unmount reader before reset", {});

    vTaskDelay(pdMS_TO_TICKS(100));
    return mount_reader(reader);
}

static void release_context(track_reader_context_t *context) {
    if (context == NULL) {
        return;
    }
    if (context->card_mounted) {
        esp_err_t err = esp_vfs_fat_sdcard_unmount(TRACK_READER_MOUNT_POINT, context->card);
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "failed to unmount microSD card during cleanup: %s", esp_err_to_name(err));
        }
    }
    if (context->bus_initialized) {
        esp_err_t err = spi_bus_free(context->spi_host);
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "failed to free SPI bus during cleanup: %s", esp_err_to_name(err));
        }
    }
    if (context->io_mutex != NULL) {
        vSemaphoreDelete(context->io_mutex);
    }
    free(context);
}

static bool is_valid_folder_name(const char *folder_name) {
    if (folder_name == NULL || folder_name[0] == '\0') {
        return false;
    }
    if (strcmp(folder_name, ".") == 0 || strcmp(folder_name, "..") == 0) {
        return false;
    }

    for (size_t i = 0; i <= TRACK_FOLDER_NAME_MAX; i++) {
        char character = folder_name[i];
        if (character == '\0') {
            return true;
        }
        if (i == TRACK_FOLDER_NAME_MAX || character == '/' || character == '\\') {
            return false;
        }
    }

    return false;
}

static uint32_t read_little_endian_u32(const uint8_t *bytes) {
    return (uint32_t)bytes[0] |
        (uint32_t)bytes[1] << 8 |
        (uint32_t)bytes[2] << 16 |
        (uint32_t)bytes[3] << 24;
}

static esp_err_t find_wav_data_chunk(FILE *file, uint32_t file_size, uint32_t *data_offset, uint32_t *data_size) {
    uint8_t header[12];
    RETURN_IF_ERROR(file_size < sizeof(header) ? ESP_ERR_INVALID_SIZE : ESP_OK, TAG, "WAV file is too small", {});
    RETURN_IF_ERROR(fseek(file, 0, SEEK_SET) != 0 ? ESP_FAIL : ESP_OK, TAG, "failed to seek to WAV header", {});
    RETURN_IF_ERROR(fread(header, 1, sizeof(header), file) != sizeof(header) ? ESP_FAIL : ESP_OK, TAG, "failed to read WAV header", {});
    RETURN_IF_ERROR(memcmp(header, "RIFF", 4) != 0 || memcmp(header + 8, "WAVE", 4) != 0 ? ESP_ERR_INVALID_RESPONSE : ESP_OK, TAG, "file is not RIFF/WAVE", {});

    uint64_t riff_end = (uint64_t)read_little_endian_u32(header + 4) + 8;
    RETURN_IF_ERROR(riff_end < sizeof(header) || riff_end > file_size ? ESP_ERR_INVALID_SIZE : ESP_OK, TAG, "invalid RIFF size", {});

    uint64_t chunk_header_offset = sizeof(header);
    while (chunk_header_offset + 8 <= riff_end) {
        uint8_t chunk_header[8];
        RETURN_IF_ERROR(chunk_header_offset > LONG_MAX ? ESP_ERR_INVALID_SIZE : ESP_OK, TAG, "WAV chunk offset is too large", {});
        RETURN_IF_ERROR(fseek(file, (long)chunk_header_offset, SEEK_SET) != 0 ? ESP_FAIL : ESP_OK, TAG, "failed to seek to WAV chunk", {});
        RETURN_IF_ERROR(fread(chunk_header, 1, sizeof(chunk_header), file) != sizeof(chunk_header) ? ESP_FAIL : ESP_OK, TAG, "failed to read WAV chunk header", {});

        uint32_t chunk_size = read_little_endian_u32(chunk_header + 4);
        uint64_t chunk_data_offset = chunk_header_offset + sizeof(chunk_header);
        uint64_t next_chunk_offset = chunk_data_offset + chunk_size + (chunk_size & 1);
        RETURN_IF_ERROR(next_chunk_offset > riff_end ? ESP_ERR_INVALID_SIZE : ESP_OK, TAG, "invalid WAV chunk size", {});

        if (memcmp(chunk_header, "data", 4) == 0) {
            *data_offset = (uint32_t)chunk_data_offset;
            *data_size = chunk_size;
            return ESP_OK;
        }
        chunk_header_offset = next_chunk_offset;
    }

    return ESP_ERR_NOT_FOUND;
}

esp_err_t construct_track_reader(
    track_reader_io_config_t io_config,
    track_reader_handle_t *reader_handle
) {
    RETURN_IF_ERROR(
        reader_handle == NULL || io_config.cs < 0 || io_config.sck < 0 || io_config.mosi < 0 || io_config.miso < 0 ||
            io_config.cs == io_config.sck || io_config.cs == io_config.mosi || io_config.cs == io_config.miso ||
            io_config.sck == io_config.mosi || io_config.sck == io_config.miso || io_config.mosi == io_config.miso
            ? ESP_ERR_INVALID_ARG
            : ESP_OK,
        TAG,
        "invalid construction arguments",
        {}
    );
    *reader_handle = NULL;

    track_reader_context_t *reader = calloc(1, sizeof(*reader));
    RETURN_IF_ERROR(reader == NULL ? ESP_ERR_NO_MEM : ESP_OK, TAG, "memory allocation failed", {});

    reader->io_mutex = xSemaphoreCreateMutex();
    RETURN_IF_ERROR(reader->io_mutex == NULL ? ESP_ERR_NO_MEM : ESP_OK, TAG, "reader mutex creation failed", { release_context(reader); });

    reader->io_config = io_config;
    sdmmc_host_t host = SDSPI_HOST_DEFAULT();
    reader->spi_host = host.slot;
    esp_err_t err = mount_reader(reader);
    RETURN_IF_ERROR(err, TAG, "failed to mount microSD card", { release_context(reader); });

    *reader_handle = (track_reader_handle_t)reader;
    ESP_LOGI(TAG, "constructed");
    return ESP_OK;
}

esp_err_t destruct_track_reader_module(track_reader_handle_t reader_handle) {
    track_reader_context_t *context = (track_reader_context_t *)reader_handle;
    RETURN_IF_ERROR(reader_handle == NULL ? ESP_ERR_INVALID_ARG : ESP_OK, TAG, "handle is NULL", {});
    RETURN_IF_ERROR(context->open_tracks != 0 ? ESP_ERR_INVALID_STATE : ESP_OK, TAG, "tracks are still open", {});

    RETURN_IF_ERROR(xSemaphoreTake(context->io_mutex, portMAX_DELAY) != pdTRUE ? ESP_ERR_TIMEOUT : ESP_OK, TAG, "failed to acquire reader mutex", {});
    esp_err_t err = unmount_reader(context);
    xSemaphoreGive(context->io_mutex);
    RETURN_IF_ERROR(err, TAG, "failed to unmount microSD card", {});
    vSemaphoreDelete(context->io_mutex);
    free(context);

    ESP_LOGI(TAG, "destructed");
    return ESP_OK;
}

esp_err_t construct_track(
    track_reader_handle_t reader_handle,
    const char *folder_name,
    track_handle_t *track_handle
) {
    RETURN_IF_ERROR(
        reader_handle == NULL || track_handle == NULL || !is_valid_folder_name(folder_name)
            ? ESP_ERR_INVALID_ARG
            : ESP_OK,
        TAG,
        "invalid track arguments",
        {}
    );
    *track_handle = NULL;

    char file_path[TRACK_FILE_PATH_MAX];
    int path_length = snprintf(file_path, sizeof(file_path), "%s/%s/track.wav", TRACK_READER_MOUNT_POINT, folder_name);
    RETURN_IF_ERROR(path_length < 0 || (size_t)path_length >= sizeof(file_path) ? ESP_ERR_INVALID_SIZE : ESP_OK, TAG, "track path is too long", {});

    RETURN_IF_ERROR(xSemaphoreTake(reader_handle->io_mutex, portMAX_DELAY) != pdTRUE ? ESP_ERR_TIMEOUT : ESP_OK, TAG, "failed to acquire reader mutex", {});
    if (!reader_handle->card_mounted) {
        esp_err_t mount_err = mount_reader(reader_handle);
        RETURN_IF_ERROR(mount_err, TAG, "failed to mount reader before track construction", { xSemaphoreGive(reader_handle->io_mutex); });
    }

    FILE *file = NULL;
    int open_errno = 0;
    for (uint8_t attempt = 0; attempt < 3; attempt++) {
        errno = 0;
        file = fopen(file_path, "rb");
        if (file != NULL) {
            break;
        }

        open_errno = errno;
        if (open_errno == ENOENT || open_errno == ENOTDIR) {
            break;
        }

        ESP_LOGW(TAG, "track open failed for %s (attempt %u): errno=%d (%s)", file_path, attempt + 1, open_errno, strerror(open_errno));
        if (attempt < 2) {
            esp_err_t reset_err = reset_reader(reader_handle);
            RETURN_IF_ERROR(reset_err, TAG, "failed to reset reader after track open error", { xSemaphoreGive(reader_handle->io_mutex); });
            vTaskDelay(pdMS_TO_TICKS(100));
        }
    }
    if (file == NULL) {
        esp_err_t open_err = open_errno == ENOENT || open_errno == ENOTDIR ? ESP_ERR_NOT_FOUND : ESP_FAIL;
        ESP_LOGE(TAG, "failed to open track file %s: errno=%d (%s)", file_path, open_errno, strerror(open_errno));
        RETURN_IF_ERROR(open_err, TAG, "failed to open track file", { xSemaphoreGive(reader_handle->io_mutex); });
    }

    RETURN_IF_ERROR(fseek(file, 0, SEEK_END) != 0 ? ESP_FAIL : ESP_OK, TAG, "failed to seek to end of track", { fclose(file); xSemaphoreGive(reader_handle->io_mutex); });
    long file_size = ftell(file);
    RETURN_IF_ERROR(
        file_size < 0 || (uint64_t)file_size > UINT32_MAX
            ? ESP_ERR_INVALID_SIZE
            : fseek(file, 0, SEEK_SET) != 0
                ? ESP_FAIL
                : ESP_OK,
        TAG,
        "failed to determine track size",
        { fclose(file); xSemaphoreGive(reader_handle->io_mutex); }
    );

    uint32_t data_offset;
    uint32_t data_size;
    esp_err_t err = find_wav_data_chunk(file, (uint32_t)file_size, &data_offset, &data_size);
    RETURN_IF_ERROR(err, TAG, "failed to locate WAV data chunk", { fclose(file); xSemaphoreGive(reader_handle->io_mutex); });
    err = fclose(file) == 0 ? ESP_OK : ESP_FAIL;
    RETURN_IF_ERROR(err, TAG, "failed to close track after reading metadata", { xSemaphoreGive(reader_handle->io_mutex); });

    track_t *track = calloc(1, sizeof(*track));
    RETURN_IF_ERROR(track == NULL ? ESP_ERR_NO_MEM : ESP_OK, TAG, "memory allocation failed", { xSemaphoreGive(reader_handle->io_mutex); });

    track->reader_handle = reader_handle;
    memcpy(track->file_path, file_path, (size_t)path_length + 1);
    track->data_offset = data_offset;

    uint64_t physical_data_remaining = (uint64_t)file_size > data_offset
        ? (uint64_t)file_size - data_offset
        : 0;
    uint64_t usable_data_size = data_size < physical_data_remaining
        ? data_size
        : physical_data_remaining;
    track->size = usable_data_size > UINT32_MAX ? UINT32_MAX : (uint32_t)usable_data_size;

    ESP_LOGI(
        TAG,
        "WAV file_size=%ld data_offset=%u chunk_size=%u usable_size=%u",
        file_size,
        data_offset,
        data_size,
        track->size
    );
    reader_handle->open_tracks++;
    *track_handle = (track_handle_t)track;
    ESP_LOGI(TAG, "constructed track from %s", file_path);
    xSemaphoreGive(reader_handle->io_mutex);
    return ESP_OK;
}

esp_err_t destruct_track(track_handle_t track_handle) {
    RETURN_IF_ERROR(track_handle == NULL ? ESP_ERR_INVALID_ARG : ESP_OK, TAG, "handle is NULL", {});

    track_reader_context_t *reader = (track_reader_context_t *)track_handle->reader_handle;
    RETURN_IF_ERROR(xSemaphoreTake(reader->io_mutex, portMAX_DELAY) != pdTRUE ? ESP_ERR_TIMEOUT : ESP_OK, TAG, "failed to acquire reader mutex", {});
    esp_err_t err = ESP_OK;
    if (track_handle->file != NULL) {
        err = fclose(track_handle->file) == 0 ? ESP_OK : ESP_FAIL;
        track_handle->file = NULL;
    }
    reader->open_tracks--;
    xSemaphoreGive(reader->io_mutex);
    free(track_handle);
    RETURN_IF_ERROR(err, TAG, "failed to close track stream", {});

    ESP_LOGI(TAG, "destructed track");
    return ESP_OK;
}

esp_err_t open_track_stream(track_handle_t track_handle) {
    RETURN_IF_ERROR(track_handle == NULL ? ESP_ERR_INVALID_ARG : ESP_OK, TAG, "handle is NULL", {});

    track_reader_context_t *reader = (track_reader_context_t *)track_handle->reader_handle;
    RETURN_IF_ERROR(xSemaphoreTake(reader->io_mutex, portMAX_DELAY) != pdTRUE ? ESP_ERR_TIMEOUT : ESP_OK, TAG, "failed to acquire reader mutex", {});
    if (track_handle->file == NULL) {
        track_handle->file = fopen(track_handle->file_path, "rb");
    }
    esp_err_t err = track_handle->file == NULL ? ESP_FAIL : ESP_OK;
    xSemaphoreGive(reader->io_mutex);
    RETURN_IF_ERROR(err, TAG, "failed to open track stream", {});
    return ESP_OK;
}

esp_err_t close_track_stream(track_handle_t track_handle) {
    RETURN_IF_ERROR(track_handle == NULL ? ESP_ERR_INVALID_ARG : ESP_OK, TAG, "handle is NULL", {});

    track_reader_context_t *reader = (track_reader_context_t *)track_handle->reader_handle;
    RETURN_IF_ERROR(xSemaphoreTake(reader->io_mutex, portMAX_DELAY) != pdTRUE ? ESP_ERR_TIMEOUT : ESP_OK, TAG, "failed to acquire reader mutex", {});
    esp_err_t err = ESP_OK;
    if (track_handle->file != NULL) {
        err = fclose(track_handle->file) == 0 ? ESP_OK : ESP_FAIL;
        track_handle->file = NULL;
    }
    xSemaphoreGive(reader->io_mutex);
    RETURN_IF_ERROR(err, TAG, "failed to close track stream", {});
    return ESP_OK;
}

esp_err_t get_track_size(track_handle_t track_handle, uint32_t *track_size) {
    RETURN_IF_ERROR(track_handle == NULL || track_size == NULL ? ESP_ERR_INVALID_ARG : ESP_OK, TAG, "invalid size arguments", {});

    *track_size = track_handle->size;
    return ESP_OK;
}

esp_err_t load_track_part(track_handle_t track_handle, uint32_t starting_byte, void *buffer, size_t size) {
    RETURN_IF_ERROR(track_handle == NULL || (buffer == NULL && size != 0) ? ESP_ERR_INVALID_ARG : ESP_OK, TAG, "invalid read arguments", {});
    if (size == 0) {
        return ESP_OK;
    }

    memset(buffer, 0, size);

    if (starting_byte >= track_handle->size) {
        return ESP_OK;
    }

    size_t bytes_to_read = track_handle->size - starting_byte;
    if (bytes_to_read > size) {
        bytes_to_read = size;
    }

    uint64_t file_offset = (uint64_t)track_handle->data_offset + starting_byte;
    RETURN_IF_ERROR(file_offset > (uint64_t)LONG_MAX ? ESP_ERR_INVALID_SIZE : ESP_OK, TAG, "track offset is too large", {});

    track_reader_context_t *reader = (track_reader_context_t *)track_handle->reader_handle;
    RETURN_IF_ERROR(xSemaphoreTake(reader->io_mutex, portMAX_DELAY) != pdTRUE ? ESP_ERR_TIMEOUT : ESP_OK, TAG, "failed to acquire reader mutex", {});
    if (track_handle->file == NULL) {
        track_handle->file = fopen(track_handle->file_path, "rb");
    }
    FILE *file = track_handle->file;
    if (file == NULL) {
        ESP_LOGE(TAG, "failed to open track file %s: errno=%d (%s)", track_handle->file_path, errno, strerror(errno));
        esp_err_t reset_err = reset_reader(reader);
        RETURN_IF_ERROR(reset_err, TAG, "failed to reset reader after open error", { xSemaphoreGive(reader->io_mutex); });
        RETURN_IF_ERROR(ESP_FAIL, TAG, "failed to open track file", { xSemaphoreGive(reader->io_mutex); });
    }

    bool seek_succeeded = false;
    for (uint8_t attempt = 0; attempt < 3; attempt++) {
        errno = 0;
        off_t new_position = lseek(fileno(file), (off_t)file_offset, SEEK_SET);
        if (new_position >= 0) {
            seek_succeeded = true;
            break;
        }
        if (attempt < 2) {
            vTaskDelay(pdMS_TO_TICKS(10));
        }
    }
    if (!seek_succeeded) {
        ESP_LOGE(
            TAG,
            "failed to seek in track: file_offset=%llu starting_byte=%u data_offset=%u data_size=%u errno=%d (%s)",
            (unsigned long long)file_offset,
            starting_byte,
            track_handle->data_offset,
            track_handle->size,
            errno,
            strerror(errno)
        );
        fclose(file);
        track_handle->file = NULL;
        esp_err_t reset_err = reset_reader(reader);
        RETURN_IF_ERROR(reset_err, TAG, "failed to reset reader after seek error", { xSemaphoreGive(reader->io_mutex); });
        RETURN_IF_ERROR(ESP_FAIL, TAG, "failed to seek in track", { xSemaphoreGive(reader->io_mutex); });
    }

    size_t bytes_read = 0;
    for (uint8_t attempt = 0; attempt < 3; attempt++) {
        bytes_read = fread(buffer, 1, bytes_to_read, file);
        if (bytes_read == bytes_to_read) {
            xSemaphoreGive(reader->io_mutex);
            return ESP_OK;
        }
        clearerr(file);
        if (attempt < 2) {
            vTaskDelay(pdMS_TO_TICKS(10));
            lseek(fileno(file), (off_t)file_offset, SEEK_SET);
        }
    }

    ESP_LOGE(TAG, "failed to read track bytes: expected=%u read=%u", (unsigned)bytes_to_read, (unsigned)bytes_read);
    fclose(file);
    track_handle->file = NULL;
    esp_err_t reset_err = reset_reader(reader);
    RETURN_IF_ERROR(reset_err, TAG, "failed to reset reader after read error", { xSemaphoreGive(reader->io_mutex); });
    RETURN_IF_ERROR(ESP_FAIL, TAG, "failed to read track bytes", { xSemaphoreGive(reader->io_mutex); });
    return ESP_FAIL;
}