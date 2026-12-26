#define _POSIX_C_SOURCE 200809L
#include "../src/storage.h"

#include <assert.h>
#include <sqlite3.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static sqlite3 *open_db(const char *path)
{
    sqlite3 *db = NULL;
    assert(sqlite3_open_v2(path, &db, SQLITE_OPEN_READWRITE, NULL) == SQLITE_OK);
    return db;
}

static sqlite3_stmt *query(sqlite3 *db, const char *sql)
{
    sqlite3_stmt *stmt = NULL;
    assert(sqlite3_prepare_v2(db, sql, -1, &stmt, NULL) == SQLITE_OK);
    return stmt;
}

static int scalar(sqlite3 *db, const char *sql)
{
    sqlite3_stmt *stmt = query(db, sql);
    assert(sqlite3_step(stmt) == SQLITE_ROW);
    int value = sqlite3_column_int(stmt, 0);
    assert(sqlite3_step(stmt) == SQLITE_DONE);
    assert(sqlite3_finalize(stmt) == SQLITE_OK);
    return value;
}

static void check_uuid(const unsigned char *uuid)
{
    assert(uuid && strlen((const char *)uuid) == 36);
    for (size_t i = 0; i < 36; ++i) {
        if (i == 8 || i == 13 || i == 18 || i == 23)
            assert(uuid[i] == '-');
        else
            assert((uuid[i] >= '0' && uuid[i] <= '9') ||
                   (uuid[i] >= 'a' && uuid[i] <= 'f'));
    }
    assert(uuid[14] == '4');
    assert(strchr("89ab", uuid[19]) != NULL);
}

static void check_rows(
    sqlite3 *db,
    const char *first_uuid,
    const char *second_uuid,
    int expect_fifth)
{
    sqlite3_stmt *stmt = query(
        db,
        "SELECT id, uuid, channel_code, rolling_id, label FROM devices ORDER BY id");
    assert(sqlite3_step(stmt) == SQLITE_ROW);
    assert(sqlite3_column_int(stmt, 0) == 1);
    check_uuid(sqlite3_column_text(stmt, 1));
    assert(strcmp((const char *)sqlite3_column_text(stmt, 1), first_uuid) == 0);
    assert(sqlite3_column_int(stmt, 2) == 2 && sqlite3_column_int(stmt, 3) == 0x6e);
    assert(sqlite3_column_type(stmt, 4) == SQLITE_NULL);
    assert(sqlite3_step(stmt) == SQLITE_ROW);
    assert(sqlite3_column_int(stmt, 0) == 2);
    check_uuid(sqlite3_column_text(stmt, 1));
    assert(strcmp((const char *)sqlite3_column_text(stmt, 1), second_uuid) == 0);
    assert(strcmp(first_uuid, second_uuid) != 0);
    assert(sqlite3_column_int(stmt, 2) == 1 && sqlite3_column_int(stmt, 3) == 0x73);
    assert(sqlite3_step(stmt) == SQLITE_DONE);
    assert(sqlite3_finalize(stmt) == SQLITE_OK);

    stmt = query(db, "SELECT id, device_id, timestamp_ms, temperature_tenths, "
                     "humidity_percent, lowbattery, raw_flags, payload_hex "
                     "FROM readings ORDER BY id");
    assert(sqlite3_step(stmt) == SQLITE_ROW);
    assert(sqlite3_column_int(stmt, 0) == 1 && sqlite3_column_int(stmt, 1) == 1);
    assert(sqlite3_column_int64(stmt, 2) == 1700000000000LL);
    assert(sqlite3_column_int(stmt, 3) == 268 && sqlite3_column_int(stmt, 4) == 46);
    assert(sqlite3_column_int(stmt, 5) == 1 && sqlite3_column_int(stmt, 6) == 10);
    assert(strcmp((const char *)sqlite3_column_text(stmt, 7), "F8242E60862064A75") == 0);
    assert(sqlite3_step(stmt) == SQLITE_ROW);
    assert(sqlite3_column_int(stmt, 0) == 2 && sqlite3_column_int(stmt, 1) == 1);
    assert(sqlite3_column_int64(stmt, 2) == 1700000031000LL);
    assert(sqlite3_column_int(stmt, 3) == -53 && sqlite3_column_int(stmt, 4) == 74);
    assert(sqlite3_column_int(stmt, 5) == 0 && sqlite3_column_int(stmt, 6) == 4);
    assert(strcmp((const char *)sqlite3_column_text(stmt, 7), "F8242E60862064A75") == 0);
    assert(sqlite3_step(stmt) == SQLITE_ROW);
    assert(sqlite3_column_int(stmt, 0) == 3 && sqlite3_column_int(stmt, 1) == 2);
    assert(sqlite3_column_int(stmt, 6) == 15);
    if (expect_fifth) {
        assert(sqlite3_step(stmt) == SQLITE_ROW);
        assert(sqlite3_column_int(stmt, 0) == 5 && sqlite3_column_int(stmt, 1) == 1);
        assert(sqlite3_column_int64(stmt, 2) == 1700000093000LL);
    }
    assert(sqlite3_step(stmt) == SQLITE_DONE);
    assert(sqlite3_finalize(stmt) == SQLITE_OK);
}

int main(void)
{
    char path[] = "/tmp/weather-storage-XXXXXX";
    int fd = mkstemp(path);
    assert(fd >= 0);
    assert(close(fd) == 0);

    /* A file used as a parent is guaranteed not to be a database directory. */
    char bad_path[sizeof(path) + 8];
    assert(snprintf(bad_path, sizeof(bad_path), "%s/missing", path) > 0);
    assert(storage_open(bad_path) == NULL);
    assert(storage_open(NULL) == NULL);
    assert(storage_open("") == NULL);
    assert(strcmp(storage_error(NULL), "storage is NULL") == 0);

    storage_t *storage = storage_open(path);
    assert(storage);
    assert(storage_save_reading(storage, NULL, 0, false) == -1);
    assert(strlen(storage_error(storage)) > 0);

    oregon_v3_packet_t packet = {
        .type = 0xf824,
        .channel_code = 2,
        .rolling_id = 0x6e,
        .flags = 10,
        .temperature_tenths = 268,
        .humidity_percent = 46,
        .nibbles = {15, 8, 2, 4, 2, 14, 6, 0, 8, 6, 2, 0, 6, 4, 10, 7, 5}
    };
    assert(storage_save_reading(storage, &packet, 1700000000000ULL, true) == 0);
    packet.temperature_tenths = -53;
    packet.humidity_percent = 74;
    packet.flags = 4;
    assert(storage_save_reading(storage, &packet, 1700000031000ULL, false) == 0);

    packet.channel_code = 1;
    packet.rolling_id = 0x73;
    packet.flags = 15;
    packet.humidity_percent = 101; /* CHECK must roll back a new device too. */
    assert(storage_save_reading(storage, &packet, 1700000032000ULL, true) == -1);
    assert(strstr(storage_error(storage), "insert reading"));
    packet.humidity_percent = 45;
    assert(storage_save_reading(storage, &packet, 1700000032000ULL, true) == 0);
    assert(storage_error(storage)[0] == '\0');
    storage_close(storage);

    sqlite3 *db = open_db(path);
    assert(scalar(db, "SELECT count(*) FROM devices") == 2);
    assert(scalar(db, "SELECT count(*) FROM readings") == 3);
    sqlite3_stmt *stmt = query(db, "PRAGMA journal_mode");
    assert(sqlite3_step(stmt) == SQLITE_ROW);
    assert(strcmp((const char *)sqlite3_column_text(stmt, 0), "wal") == 0);
    assert(sqlite3_finalize(stmt) == SQLITE_OK);
    stmt = query(db, "SELECT uuid FROM devices ORDER BY id");
    assert(sqlite3_step(stmt) == SQLITE_ROW);
    char first_uuid[37];
    snprintf(
        first_uuid,
        sizeof(first_uuid),
        "%s",
        (const char *)sqlite3_column_text(stmt, 0));
    assert(sqlite3_step(stmt) == SQLITE_ROW);
    char second_uuid[37];
    snprintf(
        second_uuid,
        sizeof(second_uuid),
        "%s",
        (const char *)sqlite3_column_text(stmt, 0));
    assert(sqlite3_finalize(stmt) == SQLITE_OK);
    check_rows(db, first_uuid, second_uuid, 0);
    assert(sqlite3_close(db) == SQLITE_OK);

    storage = storage_open(path);
    assert(storage);
    packet.channel_code = 2;
    packet.rolling_id = 0x6e;
    assert(storage_save_reading(storage, &packet, 1700000062000ULL, false) == 0);
    storage_close(storage);
    db = open_db(path);
    assert(scalar(db, "SELECT count(*) FROM devices") == 2);
    assert(scalar(db, "SELECT count(*) FROM readings") == 4);
    assert(sqlite3_exec(db, "DELETE FROM readings WHERE id=4", NULL, NULL, NULL) == SQLITE_OK);
    assert(sqlite3_close(db) == SQLITE_OK);

    storage = storage_open(path);
    assert(storage);
    assert(storage_save_reading(storage, &packet, 1700000093000ULL, false) == 0);
    storage_close(storage);
    db = open_db(path);
    assert(scalar(db, "SELECT max(id) FROM readings") == 5);
    check_rows(db, first_uuid, second_uuid, 1); /* First three rows and UUIDs unchanged. */
    assert(sqlite3_close(db) == SQLITE_OK);

    char wal_path[sizeof(path) + 5], shm_path[sizeof(path) + 5];
    assert(snprintf(wal_path, sizeof(wal_path), "%s-wal", path) > 0);
    assert(snprintf(shm_path, sizeof(shm_path), "%s-shm", path) > 0);
    assert(unlink(path) == 0);
    /* SQLite normally removes these on last close; these names belong to this temp DB. */
    if (unlink(wal_path) != 0)
        assert(access(wal_path, F_OK) != 0);
    if (unlink(shm_path) != 0)
        assert(access(shm_path, F_OK) != 0);
    puts("storage tests passed");
    return 0;
}
