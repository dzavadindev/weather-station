#ifndef UPLOAD_STORAGE_H
#define UPLOAD_STORAGE_H

#include <sqlite3.h>
#include <stddef.h>
#include <stdint.h>

#define UPLOAD_BATCH_SIZE 100

typedef struct {
    sqlite3_int64 id;
    char device_uuid[37];
    sqlite3_int64 timestamp_ms;
    int temperature_tenths;
    int humidity_percent;
    int lowbattery;
    int raw_flags;
    char payload_hex[18];
} upload_reading_t;

typedef struct {
    char uuid[37];
    int channel_code;
    int rolling_id;
    char *label;
} upload_device_t;

typedef struct {
    sqlite3 *db;
    char error[512];
} upload_storage_t;

int upload_storage_open(upload_storage_t *storage, const char *path);
void upload_storage_close(upload_storage_t *storage);
int upload_storage_collector_id(upload_storage_t *storage, char uuid[37]);
int upload_storage_devices(upload_storage_t *storage, upload_device_t **devices, size_t *count);
void upload_storage_free_devices(upload_device_t *devices, size_t count);
/* Returns up to UPLOAD_BATCH_SIZE queued rows in ascending ID order. */
int upload_storage_pending(upload_storage_t *storage, upload_reading_t rows[UPLOAD_BATCH_SIZE], size_t *count);
/* Atomically deletes only the exact rows confirmed by a complete server acknowledgement. */
int upload_storage_purge(upload_storage_t *storage, const upload_reading_t *rows, size_t count);

#endif
