#define main receiver_entry
#include "../src/receiver.c"
#undef main

#include <assert.h>
#include <sqlite3.h>

static struct dedup_state dedup;

struct waveform {
    struct capture captured;
    uint64_t time_ns;
    unsigned level;
    bool started;
};

static void half_bit(struct waveform *wave, unsigned level)
{
    if (!wave->started || wave->level != level) {
        struct gpio_v2_line_event edge = {
            .timestamp_ns = wave->time_ns,
            .id = level ? GPIO_V2_LINE_EVENT_RISING_EDGE : GPIO_V2_LINE_EVENT_FALLING_EDGE,
        };
        assert(on_edge(&wave->captured, &edge, false, NULL, &dedup) == 0);
        wave->started = true;
        wave->level = level;
    }
    wave->time_ns += 488000;
}

static void bit(struct waveform *wave, unsigned value)
{
    half_bit(wave, value);
    half_bit(wave, !value);
}

int main(void)
{
    static const uint8_t nibbles[17] = {
        0xF, 8, 2, 4, 2, 0xE, 6, 0, 8, 6, 2, 0, 6, 4, 0xA, 7, 5
    };
    struct waveform wave = {.time_ns = 1000000000ULL};
    FILE *readings = tmpfile();
    assert(readings);
    dedup.output = readings;
    char database_path[] = "/tmp/weather-receiver-XXXXXX";
    int fd = mkstemp(database_path);
    assert(fd >= 0);
    assert(close(fd) == 0);
    dedup.storage = storage_open(database_path);
    assert(dedup.storage);
    oregon_v3_packet_t packet;
    for (unsigned i = 0; i < 24; ++i) bit(&wave, 1);
    for (unsigned i = 0; i < 4; ++i) bit(&wave, i & 1);
    for (unsigned i = 0; i < 17; ++i)
        for (unsigned j = 0; j < 4; ++j) bit(&wave, (nibbles[i] >> j) & 1);
    // Supply the edge after the final half-bit; the receiver sees its duration.
    struct gpio_v2_line_event end = {
        .timestamp_ns = wave.time_ns,
        .id = wave.level ? GPIO_V2_LINE_EVENT_FALLING_EDGE : GPIO_V2_LINE_EVENT_RISING_EDGE,
    };
    assert(on_edge(&wave.captured, &end, false, NULL, &dedup) == 0);
    uint64_t offset_us;
    assert(oregon_v3_decode_timed(
        wave.captured.pulses,
        wave.captured.count,
        &packet,
        &offset_us,
        1) == 1);
    assert(offset_us == 3500u);
    assert(packet_timestamp_ms(
        &wave.captured,
        offset_us,
        1700000000200000000ULL,
        1200000000ULL) == 1700000000000ULL);
    assert(packet.rolling_id == 0x6E);
    assert(packet.temperature_tenths == 268);
    assert(packet.humidity_percent == 46);
    FILE *log = tmpfile();
    assert(log);
    assert(show_capture(&wave.captured, false, log, &dedup) == 0);
    rewind(log);
    char line[256];
    assert(fgets(line, sizeof(line), log));
    assert(strstr(line, "channel_code=2 rolling_id=0x6E"));
    assert(strstr(line, "nibbles=F8242E60862064A75"));
    assert(!strstr(line, "lowbattery=")); // Diagnostic log retains the raw flags.
    fclose(log);
    packet.flags = 0x0;
    assert(low_battery(&packet));
    packet.flags = 0x4;
    assert(!low_battery(&packet));
    packet.flags = 0x8;
    assert(low_battery(&packet));
    packet.flags = 0xC;
    assert(!low_battery(&packet));
    packet.flags = 0x0;

    size_t key = (2u << 8) | 0x6Eu;
    assert(dedup.pending[key].active);
    assert(dedup.pending[key].first_ns == 1000000000ULL);
    uint64_t first_ms = dedup.pending[key].timestamp_ms;
    // Two repeats, even if their type changes, leave one pending reading.
    packet.type = 0xFA24;
    assert(accept_packet(&dedup, &packet, 1112000000ULL, first_ms + 112) == 0);
    assert(accept_packet(&dedup, &packet, 1225000000ULL, first_ms + 225) == 0);
    assert(dedup.pending[key].first_ns == 1000000000ULL);
    assert(flush_expired(&dedup, 1999000000ULL) == 0);
    assert(ftell(readings) == 0);
    assert(flush_expired(&dedup, 2000000000ULL) == 0);
    assert(!dedup.pending[key].active);
    rewind(readings);
    assert(fgets(line, sizeof(line), readings));
    assert(strstr(line, "reading timestamp_ms="));
    assert(strstr(line, "type=0xF824"));
    assert(strstr(line, "flags=0x0 lowbattery=1"));
    assert(fgets(line, sizeof(line), readings) == NULL);

    // An unchanged reading 31 seconds later is a new transmission.
    assert(fseek(readings, 0, SEEK_END) == 0);
    assert(accept_packet(&dedup, &packet, 32000000000ULL, first_ms + 31000) == 0);
    assert(flush_expired(&dedup, 33000000000ULL) == 0);
    rewind(readings);
    assert(fgets(line, sizeof(line), readings));
    assert(fgets(line, sizeof(line), readings));
    assert(strstr(line, "type=0xFA24"));
    assert(fgets(line, sizeof(line), readings) == NULL);

    // Different sensor keys keep independent windows even when events interleave.
    assert(fseek(readings, 0, SEEK_END) == 0);
    packet.channel_code = 1;
    packet.rolling_id = 0x73;
    packet.flags = 0x4;
    assert(accept_packet(&dedup, &packet, 40000000000ULL, first_ms + 39000) == 0);
    packet.channel_code = 2;
    packet.rolling_id = 0x6E;
    packet.flags = 0x8;
    assert(accept_packet(&dedup, &packet, 40500000000ULL, first_ms + 39500) == 0);
    assert(flush_expired(&dedup, 41000000000ULL) == 0);
    assert(!dedup.pending[(1u << 8) | 0x73u].active);
    assert(dedup.pending[key].active);
    assert(flush_expired(&dedup, 41500000000ULL) == 0);
    assert(!dedup.pending[key].active);
    rewind(readings);
    assert(fgets(line, sizeof(line), readings));
    assert(fgets(line, sizeof(line), readings));
    assert(fgets(line, sizeof(line), readings));
    assert(strstr(line, "channel_code=1 rolling_id=0x73"));
    assert(strstr(line, "flags=0x4 lowbattery=0"));
    assert(fgets(line, sizeof(line), readings));
    assert(strstr(line, "channel_code=2 rolling_id=0x6E"));
    assert(strstr(line, "flags=0x8 lowbattery=1"));

    FILE *warnings = tmpfile();
    assert(warnings);
    assert(fflush(stdout) == 0);
    int saved_stdout = dup(STDOUT_FILENO);
    assert(saved_stdout >= 0);
    assert(dup2(fileno(warnings), STDOUT_FILENO) >= 0);
    struct capture dropped = {.active = true, .last_ns = 100, .last_level = 1};
    struct gpio_v2_line_event out_of_order = {
        .timestamp_ns = 100, .id = GPIO_V2_LINE_EVENT_FALLING_EDGE,
    };
    assert(on_edge(&dropped, &out_of_order, false, NULL, &dedup) == 0);
    assert(fflush(stdout) == 0);
    assert(dup2(saved_stdout, STDOUT_FILENO) >= 0);
    assert(close(saved_stdout) == 0);
    rewind(warnings);
    assert(fgets(line, sizeof(line), warnings));
    assert(strstr(line, "Out-of-order GPIO edge; dropping partial capture"));
    fclose(warnings);

    storage_close(dedup.storage);
    sqlite3 *db = NULL;
    assert(sqlite3_open_v2(database_path, &db, SQLITE_OPEN_READONLY, NULL) == SQLITE_OK);
    sqlite3_stmt *stmt = NULL;
    assert(sqlite3_prepare_v2(
        db,
        "SELECT COUNT(*), SUM(lowbattery) FROM readings",
        -1,
        &stmt,
        NULL) == SQLITE_OK);
    assert(sqlite3_step(stmt) == SQLITE_ROW);
    assert(sqlite3_column_int(stmt, 0) == 4); // Three repeats produced one row.
    assert(sqlite3_column_int(stmt, 1) == 3);
    assert(sqlite3_finalize(stmt) == SQLITE_OK);
    assert(sqlite3_close(db) == SQLITE_OK);
    assert(unlink(database_path) == 0);
    fclose(readings);
    puts("GPIO edge-to-pulse test passed");
    return 0;
}
