#include "storage.h"

#include <errno.h>
#include <limits.h>
#include <sqlite3.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/random.h>
#include <sys/types.h>

struct storage {
    sqlite3 *db;
    sqlite3_stmt *find_device;
    sqlite3_stmt *insert_device;
    sqlite3_stmt *insert_reading;
    char error[512];
};

static void sql_error(storage_t *storage, const char *operation, int code)
{
    snprintf(
        storage->error,
        sizeof(storage->error),
        "%s: %s (%d)",
        operation,
        sqlite3_errmsg(storage->db),
        code);
}

static int exec_sql(storage_t *storage, const char *sql, const char *operation)
{
    int rc = sqlite3_exec(storage->db, sql, NULL, NULL, NULL);
    if (rc != SQLITE_OK)
        sql_error(storage, operation, rc);
    return rc == SQLITE_OK ? 0 : -1;
}

/* Also reset after errors, so a failed save cannot leave a statement in use. */
static int finish_stmt(
    storage_t *storage,
    sqlite3_stmt *stmt,
    int rc,
    int expected,
    const char *operation)
{
    int result = 0;
    if (rc != expected) {
        sql_error(storage, operation, rc);
        result = -1;
    }
    rc = sqlite3_reset(stmt);
    if (rc != SQLITE_OK && result == 0) {
        sql_error(storage, operation, rc);
        result = -1;
    }
    rc = sqlite3_clear_bindings(stmt);
    if (rc != SQLITE_OK && result == 0) {
        sql_error(storage, operation, rc);
        result = -1;
    }
    return result;
}

static int prepare(storage_t *storage, const char *sql, sqlite3_stmt **stmt)
{
    int rc = sqlite3_prepare_v2(storage->db, sql, -1, stmt, NULL);
    if (rc != SQLITE_OK)
        sql_error(storage, "prepare storage statement", rc);
    return rc == SQLITE_OK ? 0 : -1;
}

static int wal_mode(
    void *result,
    int columns,
    char **values,
    char **names)
{
    (void)names;
    if (columns == 1 && values[0] && strcmp(values[0], "wal") == 0)
        *(int *)result = 1;
    return 0;
}

storage_t *storage_open(const char *path)
{
    if (!path || !path[0]) {
        fprintf(stderr, "storage_open: database path is NULL or empty\n");
        return NULL;
    }
    storage_t *storage = calloc(1, sizeof(*storage));
    if (!storage) {
        fprintf(stderr, "storage_open: out of memory\n");
        return NULL;
    }
    int rc = sqlite3_open(path, &storage->db);
    if (rc != SQLITE_OK) {
        sql_error(storage, "open database", rc);
        goto fail;
    }
    rc = sqlite3_busy_timeout(storage->db, 1000);
    if (rc != SQLITE_OK) {
        sql_error(storage, "set busy timeout", rc);
        goto fail;
    }
    if (exec_sql(storage, "PRAGMA foreign_keys=ON", "enable foreign keys") < 0)
        goto fail;
    if (strcmp(path, ":memory:") != 0 && path[0] != '\0') {
        int wal = 0;
        rc = sqlite3_exec(
            storage->db,
            "PRAGMA journal_mode=WAL",
            wal_mode,
            &wal,
            NULL);
        if (rc != SQLITE_OK) {
            sql_error(storage, "enable WAL", rc);
            goto fail;
        }
        if (!wal) {
            snprintf(
                storage->error,
                sizeof(storage->error),
                "enable WAL: database did not enter WAL mode");
            goto fail;
        }
    }

    if (exec_sql(storage, "PRAGMA synchronous=FULL", "enable full synchronous mode") < 0 ||
        exec_sql(
            storage,
            "CREATE TABLE IF NOT EXISTS devices ("
            "id INTEGER PRIMARY KEY,"
            "uuid TEXT NOT NULL UNIQUE,"
            "channel_code INT NOT NULL,"
            "rolling_id INT NOT NULL,"
            "label TEXT,"
            "UNIQUE(channel_code, rolling_id))",
            "create devices table") < 0 ||
        exec_sql(
            storage,
            "CREATE TABLE IF NOT EXISTS readings ("
            "id INTEGER PRIMARY KEY AUTOINCREMENT,"
            "device_id INTEGER NOT NULL REFERENCES devices(id),"
            "timestamp_ms INTEGER NOT NULL,"
            "temperature_tenths INTEGER NOT NULL,"
            "humidity_percent INTEGER NOT NULL CHECK(humidity_percent BETWEEN 0 AND 100),"
            "lowbattery INTEGER NOT NULL CHECK(lowbattery IN (0, 1)),"
            "raw_flags INTEGER NOT NULL CHECK(raw_flags BETWEEN 0 AND 15),"
            "payload_hex TEXT NOT NULL CHECK(length(payload_hex) = 17 AND "
            "payload_hex NOT GLOB '*[^0-9A-F]*'))",
            "create readings table") < 0 ||
        prepare(
            storage,
            "SELECT id FROM devices WHERE channel_code=? AND rolling_id=?",
            &storage->find_device) < 0 ||
        prepare(
            storage,
            "INSERT INTO devices(uuid, channel_code, rolling_id) VALUES(?, ?, ?)",
            &storage->insert_device) < 0 ||
        prepare(
            storage,
            "INSERT INTO readings(device_id, timestamp_ms, temperature_tenths, "
            "humidity_percent, lowbattery, raw_flags, payload_hex) VALUES(?, ?, ?, ?, ?, ?, ?)",
            &storage->insert_reading) < 0)
        goto fail;
    return storage;

fail:
    fprintf(stderr, "storage_open(%s): %s\n", path, storage->error);
    storage_close(storage);
    return NULL;
}

static int new_uuid(storage_t *storage, char uuid[37])
{
    unsigned char bytes[16];
    size_t read_count = 0;
    while (read_count < sizeof(bytes)) {
        ssize_t n = getrandom(bytes + read_count, sizeof(bytes) - read_count, 0);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) {
            snprintf(
                storage->error,
                sizeof(storage->error),
                "getrandom for UUID: %s",
                n < 0 ? strerror(errno) : "no random bytes returned");
            return -1;
        }
        read_count += (size_t)n;
    }
    bytes[6] = (unsigned char)((bytes[6] & 0x0f) | 0x40);
    bytes[8] = (unsigned char)((bytes[8] & 0x3f) | 0x80);
    snprintf(
        uuid,
        37,
        "%02x%02x%02x%02x-%02x%02x-%02x%02x-%02x%02x-%02x%02x%02x%02x%02x%02x",
        bytes[0],bytes[1],bytes[2],bytes[3],bytes[4],bytes[5],bytes[6],bytes[7],
        bytes[8],bytes[9],bytes[10],bytes[11],bytes[12],bytes[13],bytes[14],bytes[15]);
    return 0;
}

static int device_id(
    storage_t *storage,
    const oregon_v3_packet_t *packet,
    sqlite3_int64 *id)
{
    sqlite3_stmt *stmt = storage->find_device;
    int rc = sqlite3_bind_int(stmt, 1, packet->channel_code);
    if (rc == SQLITE_OK)
        rc = sqlite3_bind_int(stmt, 2, packet->rolling_id);
    if (rc != SQLITE_OK)
        return finish_stmt(storage, stmt, rc, SQLITE_OK, "bind device lookup");
    rc = sqlite3_step(stmt);
    if (rc == SQLITE_ROW)
        *id = sqlite3_column_int64(stmt, 0);
    if (finish_stmt(
            storage,
            stmt,
            rc,
            rc == SQLITE_ROW ? SQLITE_ROW : SQLITE_DONE,
            "find device") < 0)
        return -1;
    if (rc == SQLITE_ROW)
        return 0;

    char uuid[37];
    if (new_uuid(storage, uuid) < 0) return -1;
    stmt = storage->insert_device;
    rc = sqlite3_bind_text(stmt, 1, uuid, -1, SQLITE_TRANSIENT);
    if (rc == SQLITE_OK)
        rc = sqlite3_bind_int(stmt, 2, packet->channel_code);
    if (rc == SQLITE_OK)
        rc = sqlite3_bind_int(stmt, 3, packet->rolling_id);
    if (rc != SQLITE_OK)
        return finish_stmt(storage, stmt, rc, SQLITE_OK, "bind new device");
    rc = sqlite3_step(stmt);
    if (finish_stmt(storage, stmt, rc, SQLITE_DONE, "insert device") < 0)
        return -1;
    *id = sqlite3_last_insert_rowid(storage->db);
    return 0;
}

int storage_save_reading(
    storage_t *storage,
    const oregon_v3_packet_t *packet,
    uint64_t timestamp_ms,
    bool lowbattery)
{
    if (!storage) return -1;
    storage->error[0] = '\0';
    if (!packet || timestamp_ms > INT64_MAX || packet->flags > 15) {
        snprintf(
            storage->error,
            sizeof(storage->error),
            "invalid reading (packet, timestamp or flags)");
        return -1;
    }
    char payload[18];
    static const char hex[] = "0123456789ABCDEF";
    for (size_t i = 0; i < 17; ++i) {
        if (packet->nibbles[i] > 15) {
            snprintf(
                storage->error,
                sizeof(storage->error),
                "invalid payload nibble at index %zu",
                i);
            return -1;
        }
        payload[i] = hex[packet->nibbles[i]];
    }
    payload[17] = '\0';

    if (exec_sql(storage, "BEGIN IMMEDIATE", "begin reading transaction") < 0)
        return -1;
    sqlite3_int64 id = 0;
    if (device_id(storage, packet, &id) < 0)
        goto rollback;

    sqlite3_stmt *stmt = storage->insert_reading;
    int rc = sqlite3_bind_int64(stmt, 1, id);
    if (rc == SQLITE_OK)
        rc = sqlite3_bind_int64(stmt, 2, (sqlite3_int64)timestamp_ms);
    if (rc == SQLITE_OK)
        rc = sqlite3_bind_int(stmt, 3, packet->temperature_tenths);
    if (rc == SQLITE_OK)
        rc = sqlite3_bind_int(stmt, 4, packet->humidity_percent);
    if (rc == SQLITE_OK)
        rc = sqlite3_bind_int(stmt, 5, lowbattery ? 1 : 0);
    if (rc == SQLITE_OK)
        rc = sqlite3_bind_int(stmt, 6, packet->flags);
    if (rc == SQLITE_OK)
        rc = sqlite3_bind_text(stmt, 7, payload, 17, SQLITE_TRANSIENT);
    if (rc != SQLITE_OK) {
        finish_stmt(storage, stmt, rc, SQLITE_OK, "bind reading");
        goto rollback;
    }
    rc = sqlite3_step(stmt);
    if (finish_stmt(storage, stmt, rc, SQLITE_DONE, "insert reading") < 0)
        goto rollback;
    if (exec_sql(storage, "COMMIT", "commit reading transaction") < 0)
        goto rollback;
    return 0;

rollback:
    /* Preserve the original failure while reporting a failed rollback too. */
    rc = sqlite3_exec(storage->db, "ROLLBACK", NULL, NULL, NULL);
    if (rc != SQLITE_OK) {
        size_t used = strlen(storage->error);
        snprintf(
            storage->error + used,
            sizeof(storage->error) - used,
            "; rollback failed: %s (%d)",
            sqlite3_errmsg(storage->db),
            rc);
        fprintf(stderr, "storage: %s\n", storage->error);
    }
    return -1;
}

const char *storage_error(const storage_t *storage)
{
    return storage ? storage->error : "storage is NULL";
}

void storage_close(storage_t *storage)
{
    if (!storage) return;
    sqlite3_finalize(storage->find_device);
    sqlite3_finalize(storage->insert_device);
    sqlite3_finalize(storage->insert_reading);
    if (storage->db) {
        int rc = sqlite3_close(storage->db);
        if (rc != SQLITE_OK)
            fprintf(
                stderr,
                "storage_close: %s (%d)\n",
                sqlite3_errmsg(storage->db),
                rc);
    }
    free(storage);
}
