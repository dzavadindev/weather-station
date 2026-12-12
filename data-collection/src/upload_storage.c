#define _POSIX_C_SOURCE 200809L
#include "upload_storage.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/random.h>

static int error(upload_storage_t *s, const char *what)
{
    snprintf(s->error, sizeof(s->error), "%s: %s", what, sqlite3_errmsg(s->db));
    return -1;
}

static int exec(upload_storage_t *s, const char *sql)
{
    if (sqlite3_exec(
            s->db,
            sql,
            NULL,
            NULL,
            NULL) != SQLITE_OK) return error(s, sql);
    return 0;
}

static int prepare(upload_storage_t *s, const char *sql, sqlite3_stmt **stmt)
{
    if (sqlite3_prepare_v2(
            s->db,
            sql,
            -1,
            stmt,
            NULL) != SQLITE_OK) return error(s, "prepare upload query");
    return 0;
}

int upload_storage_open(upload_storage_t *s, const char *path)
{
    memset(s, 0, sizeof(*s));
    if (!path || !*path) {
        snprintf(s->error, sizeof(s->error), "DATABASE_PATH is empty");
        return -1;
    }
    if (sqlite3_open_v2(
            path,
            &s->db,
            SQLITE_OPEN_READWRITE,
            NULL) != SQLITE_OK) return error(s, "open existing collector database");
    sqlite3_busy_timeout(s->db, 5000);
    if (exec(s, "PRAGMA foreign_keys=ON") < 0) return -1;
    sqlite3_stmt *stmt = NULL;
    if (prepare(s, "SELECT id, uuid, channel_code, rolling_id, label FROM devices LIMIT 0", &stmt) < 0) return -1;
    sqlite3_finalize(stmt);
    if (prepare(
            s,
            "SELECT id, device_id, timestamp_ms, temperature_tenths, "
            "lowbattery, raw_flags, payload_hex FROM readings LIMIT 0",
            &stmt) < 0) return -1;
    sqlite3_finalize(stmt);
    if (exec(s, "CREATE TABLE IF NOT EXISTS collector_meta (key TEXT PRIMARY KEY, value TEXT NOT NULL)") < 0)
        return -1;

    /* Older versions retained acknowledged readings. Remove only those rows and
       their acknowledgement table atomically; unacknowledged rows stay queued. */
    if (exec(s, "BEGIN IMMEDIATE") < 0) return -1;
    if (prepare(s, "SELECT 1 FROM sqlite_master WHERE type='table' AND name='uploaded_readings'", &stmt) < 0)
        goto migration_rollback;
    int rc = sqlite3_step(stmt);
    sqlite3_finalize(stmt);
    stmt = NULL;
    if (rc == SQLITE_ROW) {
        if (exec(s, "PRAGMA defer_foreign_keys=ON") < 0 ||
            exec(s, "DELETE FROM readings WHERE id IN (SELECT reading_id FROM uploaded_readings)") < 0 ||
            exec(s, "DROP TABLE uploaded_readings") < 0) goto migration_rollback;
    } else if (rc != SQLITE_DONE) {
        error(s, "check legacy acknowledgements");
        goto migration_rollback;
    }
    if (exec(s, "COMMIT") == 0) return 0;
migration_rollback:
    sqlite3_finalize(stmt);
    sqlite3_exec(s->db, "ROLLBACK", NULL, NULL, NULL);
    return -1;
}

void upload_storage_close(upload_storage_t *s)
{
    if (s->db)
        sqlite3_close(s->db);
    s->db = NULL;
}

static int generate_uuid(char uuid[37])
{
    unsigned char b[16];
    size_t off = 0;
    while (off < sizeof(b)) {
        ssize_t n = getrandom(b + off, sizeof(b) - off, 0);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) return -1;
        off += (size_t)n;
    }
    b[6] = (unsigned char)((b[6] & 15) | 0x40);
    b[8] = (unsigned char)((b[8] & 63) | 0x80);
    snprintf(
        uuid,
        37,
        "%02x%02x%02x%02x-%02x%02x-%02x%02x-%02x%02x-%02x%02x%02x%02x%02x%02x",
        b[0],
        b[1],
        b[2],
        b[3],
        b[4],
        b[5],
        b[6],
        b[7],
        b[8],
        b[9],
        b[10],
        b[11],
        b[12],
        b[13],
        b[14],
        b[15]);
    return 0;
}

int upload_storage_collector_id(upload_storage_t *s, char uuid[37])
{
    if (exec(s, "BEGIN IMMEDIATE") < 0) return -1;
    sqlite3_stmt *stmt = NULL;
    int result = -1;
    if (prepare(s, "SELECT value FROM collector_meta WHERE key='collector_id'", &stmt) < 0) goto done;
    int rc = sqlite3_step(stmt);
    if (rc == SQLITE_ROW) {
        const unsigned char *value = sqlite3_column_text(stmt, 0);
        if (!value || strlen((const char *)value) != 36) {
            snprintf(s->error, sizeof(s->error), "invalid stored collector ID");
            goto done;
        }
        memcpy(uuid, value, 37);
    } else if (rc == SQLITE_DONE) {
        if (generate_uuid(uuid) < 0) {
            snprintf(s->error, sizeof(s->error), "getrandom for collector UUID: %s", strerror(errno));
            goto done;
        }
        sqlite3_finalize(stmt);
        stmt = NULL;
        if (prepare(s, "INSERT INTO collector_meta(key,value) VALUES('collector_id',?)", &stmt) < 0) goto done;
        if (sqlite3_bind_text(
                stmt,
                1,
                uuid,
                -1,
                SQLITE_TRANSIENT) != SQLITE_OK ||
            sqlite3_step(stmt) != SQLITE_DONE) {
            error(s, "save collector ID");
            goto done;
        }
    } else {
        error(s, "read collector ID");
        goto done;
    }
    result = 0;
done:
    sqlite3_finalize(stmt);
    if (result == 0 && exec(s, "COMMIT") == 0) return 0;
    sqlite3_exec(s->db, "ROLLBACK", NULL, NULL, NULL);
    return -1;
}

void upload_storage_free_devices(upload_device_t *devices, size_t count)
{
    for (size_t i = 0; i < count; ++i)
        free(devices[i].label);
    free(devices);
}

int upload_storage_devices(upload_storage_t *s, upload_device_t **devices, size_t *count)
{
    *devices = NULL;
    *count = 0;
    sqlite3_stmt *stmt = NULL;
    if (prepare(s, "SELECT uuid, channel_code, rolling_id, label FROM devices ORDER BY id", &stmt) < 0) return -1;
    size_t capacity = 0;
    int rc, result = -1;
    while ((rc = sqlite3_step(stmt)) == SQLITE_ROW) {
        if (*count == capacity) {
            size_t next = capacity ? capacity * 2 : 8;
            upload_device_t *tmp = realloc(*devices, next * sizeof(**devices));
            if (!tmp) {
                snprintf(s->error, sizeof(s->error), "out of memory");
                goto done;
            }
            *devices = tmp;
            capacity = next;
        }
        upload_device_t *d = &(*devices)[*count];
        memset(d, 0, sizeof(*d));
        const unsigned char *uuid = sqlite3_column_text(stmt, 0);
        if (!uuid || strlen((const char *)uuid) != 36) {
            snprintf(s->error, sizeof(s->error), "invalid device UUID in local database");
            goto done;
        }
        memcpy(d->uuid, uuid, 37);
        d->channel_code = sqlite3_column_int(stmt, 1);
        d->rolling_id = sqlite3_column_int(stmt, 2);
        const unsigned char *label = sqlite3_column_text(stmt, 3);
        if (label && !(d->label = strdup((const char *)label))) {
            snprintf(s->error, sizeof(s->error), "out of memory");
            goto done;
        }
        ++*count;
    }
    if (rc != SQLITE_DONE)
        error(s, "list devices");
    else
        result = 0;
done:
    sqlite3_finalize(stmt);
    if (result < 0) {
        upload_storage_free_devices(*devices, *count);
        *devices = NULL;
        *count = 0;
    }
    return result;
}

int upload_storage_pending(upload_storage_t *s, upload_reading_t rows[UPLOAD_BATCH_SIZE], size_t *count)
{
    *count = 0;
    sqlite3_stmt *stmt = NULL;
    if (prepare(
            s,
            "SELECT r.id, d.uuid, r.timestamp_ms, r.temperature_tenths, "
            "r.humidity_percent, r.lowbattery, r.raw_flags, r.payload_hex "
            "FROM readings r JOIN devices d ON d.id=r.device_id "
            "ORDER BY r.id LIMIT 100",
            &stmt) < 0) return -1;
    int rc, result = -1;
    while ((rc = sqlite3_step(stmt)) == SQLITE_ROW) {
        upload_reading_t *r = &rows[(*count)++];
        r->id = sqlite3_column_int64(stmt, 0);
        const unsigned char *uuid = sqlite3_column_text(stmt, 1);
        const unsigned char *payload = sqlite3_column_text(stmt, 7);
        if (!uuid || strlen((const char *)uuid) != 36 || !payload || strlen((const char *)payload) != 17) {
            snprintf(s->error, sizeof(s->error), "invalid reading/device in local database");
            goto done;
        }
        memcpy(r->device_uuid, uuid, 37);
        r->timestamp_ms = sqlite3_column_int64(stmt, 2);
        r->temperature_tenths = sqlite3_column_int(stmt, 3);
        r->humidity_percent = sqlite3_column_int(stmt, 4);
        r->lowbattery = sqlite3_column_int(stmt, 5);
        r->raw_flags = sqlite3_column_int(stmt, 6);
        memcpy(r->payload_hex, payload, 18);
    }
    if (rc != SQLITE_DONE)
        error(s, "list pending readings");
    else
        result = 0;
done:
    sqlite3_finalize(stmt);
    return result;
}

int upload_storage_purge(upload_storage_t *s, const upload_reading_t *rows, size_t count)
{
    if (!count || count > UPLOAD_BATCH_SIZE) {
        snprintf(s->error, sizeof(s->error), "invalid purge batch size");
        return -1;
    }
    if (exec(s, "BEGIN IMMEDIATE") < 0) return -1;
    sqlite3_stmt *stmt = NULL;
    int result = -1;
    if (prepare(
            s,
            "DELETE FROM readings WHERE id=? AND device_id IN "
            "(SELECT id FROM devices WHERE uuid=?) AND timestamp_ms=? AND temperature_tenths=? "
            "AND humidity_percent=? AND lowbattery=? AND raw_flags=? AND payload_hex=?",
            &stmt) < 0) goto done;

    for (size_t i = 0; i < count; ++i) {
        const upload_reading_t *r = &rows[i];
        int rc = sqlite3_bind_int64(stmt, 1, r->id);
        if (rc == SQLITE_OK)
            rc = sqlite3_bind_text(
                stmt,
                2,
                r->device_uuid,
                -1,
                SQLITE_TRANSIENT);
        if (rc == SQLITE_OK)
            rc = sqlite3_bind_int64(stmt, 3, r->timestamp_ms);
        if (rc == SQLITE_OK)
            rc = sqlite3_bind_int(stmt, 4, r->temperature_tenths);
        if (rc == SQLITE_OK)
            rc = sqlite3_bind_int(stmt, 5, r->humidity_percent);
        if (rc == SQLITE_OK)
            rc = sqlite3_bind_int(stmt, 6, r->lowbattery);
        if (rc == SQLITE_OK)
            rc = sqlite3_bind_int(stmt, 7, r->raw_flags);
        if (rc == SQLITE_OK)
            rc = sqlite3_bind_text(
                stmt,
                8,
                r->payload_hex,
                -1,
                SQLITE_TRANSIENT);
        if (rc != SQLITE_OK) {
            error(s, "bind acknowledged reading for purge");
            goto done;
        }
        if (sqlite3_step(stmt) != SQLITE_DONE) {
            error(s, "delete acknowledged reading");
            goto done;
        }
        if (sqlite3_changes(s->db) != 1) {
            snprintf(s->error, sizeof(s->error), "purge failed: acknowledged reading %lld changed or missing", (long long)r->id);
            goto done;
        }
        if (sqlite3_reset(stmt) != SQLITE_OK || sqlite3_clear_bindings(stmt) != SQLITE_OK) {
            error(s, "reset purge statement");
            goto done;
        }
    }
    result = 0;
done:
    sqlite3_finalize(stmt);
    if (result == 0 && exec(s, "COMMIT") == 0) return 0;
    sqlite3_exec(s->db, "ROLLBACK", NULL, NULL, NULL);
    return -1;
}
