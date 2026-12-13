#define _POSIX_C_SOURCE 200809L

#include <errno.h>
#include <fcntl.h>
#include <inttypes.h>
#include <limits.h>
#include <linux/gpio.h>
#include <linux/spi/spidev.h>
#include <poll.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <time.h>
#include <unistd.h>

#include "oregon_v3.h"
#include "storage.h"

#define RADIO_XOSC_HZ 26000000U
#define RADIO_CENTER_HZ 433920000U
#define CAPTURE_PULSES 2048U
#define MAX_PACKETS 8U
#define SENSOR_KEYS 4096U
#define GROUP_WINDOW_NS 1000000000ULL
#define BATTERY_OK_BIT 0x04U
#define IDLE_NS 10000000ULL
#define END_PULSE_US 1000U

struct capture {
    oregon_v3_pulse_t pulses[CAPTURE_PULSES];
    size_t count;
    uint64_t last_ns;
    uint64_t start_ns;
    unsigned last_level;
    bool active;
};

struct pending_reading {
    oregon_v3_packet_t packet;
    uint64_t first_ns;
    uint64_t timestamp_ms;
    bool active;
};

struct dedup_state {
    struct pending_reading pending[SENSOR_KEYS];
    FILE *output;
    storage_t *storage;
};

static int spi_transfer(
    int fd,
    const uint8_t *tx,
    uint8_t *rx,
    size_t length)
{
    struct spi_ioc_transfer transfer = {
        .tx_buf = (uintptr_t)tx,
        .rx_buf = (uintptr_t)rx,
        .len = (uint32_t)length,
        .speed_hz = 1000000,
        .bits_per_word = 8,
    };

    if (ioctl(fd, SPI_IOC_MESSAGE(1), &transfer) < 0) {
        perror("CC1101 SPI transfer");
        return -1;
    }

    return 0;
}

static int write_register(int fd, uint8_t address, uint8_t value)
{
    uint8_t tx[2] = {address, value}, rx[2] = {0};
    return spi_transfer(fd, tx, rx, sizeof(tx));
}

static int read_status(int fd, uint8_t address, uint8_t *value)
{
    uint8_t tx[2] = {(uint8_t)(0xC0 | address), 0}, rx[2] = {0};
    if (spi_transfer(fd, tx, rx, sizeof(tx)) < 0) return -1;
    *value = rx[1];
    return 0;
}

static int strobe(int fd, uint8_t command)
{
    uint8_t rx = 0;
    return spi_transfer(fd, &command, &rx, 1);
}

static int open_radio(const char *path)
{
    int fd = open(path, O_RDWR | O_CLOEXEC);
    uint8_t mode = SPI_MODE_0, bits = 8;
    uint32_t speed = 1000000;

    if (fd < 0) {
        perror(path);
        return -1;
    }

    if (ioctl(fd, SPI_IOC_WR_MODE, &mode) < 0 ||
        ioctl(fd, SPI_IOC_WR_BITS_PER_WORD, &bits) < 0 ||
        ioctl(fd, SPI_IOC_WR_MAX_SPEED_HZ, &speed) < 0)
    {
        perror("configure SPI");
        close(fd);
        return -1;
    }

    return fd;
}

static int configure_radio(int fd)
{
    const uint32_t freq = ((uint64_t)RADIO_CENTER_HZ * 65536U + RADIO_XOSC_HZ / 2U) / RADIO_XOSC_HZ;
    const uint8_t settings[][2] = {
        {0x0A, 0x00}, {0x0C, 0x00},
        {0x0D, (uint8_t)(freq >> 16)}, {0x0E, (uint8_t)(freq >> 8)}, {0x0F, (uint8_t)freq},
        {0x10, 0x47}, {0x11, 0x83}, {0x18, 0x14}, {0x08, 0x30},
        {0x02, 0x0D}, {0x12, 0x30},
    };

    uint8_t part, version;
    struct timespec delay = {.tv_nsec = 20000000};
    nanosleep(&delay, NULL);

    if (strobe(fd, 0x36) < 0) return -1; // SIDLE before changing frequency

    for (size_t i = 0; i < sizeof(settings) / sizeof(settings[0]); ++i)
        if (write_register(fd, settings[i][0], settings[i][1]) < 0) return -1;

    if (read_status(fd, 0x30, &part) < 0 || read_status(fd, 0x31, &version) < 0) return -1;
    fprintf(
        stderr,
        "CC1101 PARTNUM=0x%02X VERSION=0x%02X; 433.92 MHz, 26 MHz crystal\n",
        part,
        version);

    if ((part == 0xff && version == 0xff) || (part == 0 && version == 0)) {
        fprintf(stderr, "Radio identification looks invalid; check wiring and power\n");
        return -1;
    }

    return 0;
}

static int request_edges(const char *path, unsigned offset)
{
    struct gpio_v2_line_request req = {0};
    struct gpiochip_info info = {0};
    int chip = open(path, O_RDONLY | O_CLOEXEC);
    if (chip < 0) {
        perror(path);
        return -1;
    }

    if (ioctl(chip, GPIO_GET_CHIPINFO_IOCTL, &info) < 0) {
        perror("GPIO chip info");
        close(chip);
        return -1;
    }

    if (offset >= info.lines) {
        fprintf(stderr, "GPIO offset %u is outside %s\n", offset, path);
        close(chip);
        return -1;
    }

    req.offsets[0] = offset;
    req.num_lines = 1;
    req.event_buffer_size = 4096;
    req.config.flags = GPIO_V2_LINE_FLAG_INPUT | GPIO_V2_LINE_FLAG_EDGE_RISING |
                       GPIO_V2_LINE_FLAG_EDGE_FALLING | GPIO_V2_LINE_FLAG_BIAS_DISABLED;
    snprintf(req.consumer, sizeof(req.consumer), "weather-receiver");

    if (ioctl(chip, GPIO_V2_GET_LINE_IOCTL, &req) < 0) {
        perror("request GDO0 edges");
        close(chip);
        return -1;
    }

    close(chip);
    return req.fd;
}

static bool low_battery(const oregon_v3_packet_t *packet)
{
    // TODO: Verify this provisional interpretation against battery warnings;
    // previous captures have shown 0x4 and 0xC with both warning and OK.
    return (packet->flags & BATTERY_OK_BIT) == 0;
}

static int print_packet(
    FILE *stream,
    const char *kind,
    const oregon_v3_packet_t *p,
    uint64_t timestamp_ms,
    bool include_battery)
{
    if (fprintf(
            stream,
            "%s timestamp_ms=%" PRIu64 " type=0x%04X channel_code=%u rolling_id=0x%02X "
            "temperature_tenths=%d humidity_percent=%u flags=0x%X",
            kind,
            timestamp_ms,
            p->type,
            p->channel_code,
            p->rolling_id,
            p->temperature_tenths,
            p->humidity_percent,
            p->flags) < 0) return -1;
    if (include_battery &&
        fprintf(stream, " lowbattery=%u", low_battery(p) ? 1u : 0u) < 0) return -1;
    if (fputs(" nibbles=", stream) == EOF) return -1;
    for (size_t i = 0; i < sizeof(p->nibbles); ++i)
        if (fputc("0123456789ABCDEF"[p->nibbles[i]], stream) == EOF) return -1;
    return fputc('\n', stream) == EOF ? -1 : 0;
}

static int emit_reading(struct dedup_state *state, struct pending_reading *reading)
{
    if (state->storage && storage_save_reading(
            state->storage,
            &reading->packet,
            reading->timestamp_ms,
            low_battery(&reading->packet)) < 0) {
        fprintf(stderr, "save reading: %s\n", storage_error(state->storage));
        return -1;
    }
    if (print_packet(
            state->output,
            "reading",
            &reading->packet,
            reading->timestamp_ms,
            true) < 0) {
        perror("write deduplicated reading");
        return -1;
    }
    reading->active = false;
    return 0;
}

static int accept_packet(
    struct dedup_state *state,
    const oregon_v3_packet_t *packet,
    uint64_t burst_ns,
    uint64_t timestamp_ms)
{
    size_t key = ((size_t)packet->channel_code << 8) | packet->rolling_id;
    struct pending_reading *reading = &state->pending[key];
    if (reading->active) {
        if (burst_ns >= reading->first_ns &&
            burst_ns - reading->first_ns < GROUP_WINDOW_NS) return 0;
        if (emit_reading(state, reading) < 0) return -1;
    }
    *reading = (struct pending_reading){
        .packet = *packet,
        .first_ns = burst_ns,
        .timestamp_ms = timestamp_ms,
        .active = true,
    };
    return 0;
}

static int flush_expired(struct dedup_state *state, uint64_t now_ns)
{
    for (size_t i = 0; i < SENSOR_KEYS; ++i) {
        struct pending_reading *reading = &state->pending[i];
        if (reading->active && now_ns >= reading->first_ns &&
            now_ns - reading->first_ns >= GROUP_WINDOW_NS &&
            emit_reading(state, reading) < 0) return -1;
    }
    return 0;
}

static uint64_t packet_timestamp_ms(
    const struct capture *capture,
    uint64_t offset_us,
    uint64_t wall_ns,
    uint64_t mono_ns)
{
    uint64_t burst_ns = capture->start_ns + offset_us * 1000ULL;
    uint64_t age_ns = mono_ns >= burst_ns ? mono_ns - burst_ns : 0;
    return wall_ns >= age_ns ? (wall_ns - age_ns) / 1000000ULL : 0;
}

static int show_capture(
    struct capture *capture,
    bool raw,
    FILE *packet_log,
    struct dedup_state *dedup)
{
    if (!capture->count) return 0;
    if (raw) {
        printf("capture pulses=%zu", capture->count);
        for (size_t i = 0; i < capture->count; ++i)
            printf(
                " %u:%" PRIu32,
                capture->pulses[i].level,
                capture->pulses[i].duration_us);
        putchar('\n');
    }

    oregon_v3_packet_t packets[MAX_PACKETS];
    uint64_t offsets_us[MAX_PACKETS];
    size_t count = oregon_v3_decode_timed(
        capture->pulses,
        capture->count,
        packets,
        offsets_us,
        MAX_PACKETS);
    if (count) {
        struct timespec wall, mono;
        if (clock_gettime(CLOCK_REALTIME, &wall) < 0 ||
            clock_gettime(CLOCK_MONOTONIC, &mono) < 0) {
            perror("timestamp decoded packets");
            return -1;
        }
        uint64_t wall_ns = (uint64_t)wall.tv_sec * 1000000000ULL + wall.tv_nsec;
        uint64_t mono_ns = (uint64_t)mono.tv_sec * 1000000000ULL + mono.tv_nsec;
        for (size_t i = 0; i < count; ++i) {
            uint64_t timestamp_ms = packet_timestamp_ms(
                capture,
                offsets_us[i],
                wall_ns,
                mono_ns);
            if (packet_log && print_packet(
                    packet_log,
                    "OS v3",
                    &packets[i],
                    timestamp_ms,
                    false) < 0) {
                perror("write decoded packet");
                return -1;
            }
            uint64_t burst_ns = capture->start_ns + offsets_us[i] * 1000ULL;
            if (accept_packet(dedup, &packets[i], burst_ns, timestamp_ms) < 0) return -1;
        }
        if (packet_log && fflush(packet_log) == EOF) {
            perror("flush packet log");
            return -1;
        }
    }
    capture->count = 0;
    return 0;
}

static void append_pulse(struct capture *capture, uint64_t duration_ns)
{
    uint64_t us = (duration_ns + 500) / 1000;
    if (us == 0 || us > UINT32_MAX) return;
    capture->pulses[capture->count++] = (oregon_v3_pulse_t){(uint32_t)us, (uint8_t)capture->last_level};
}

static int finish_capture(
    struct capture *capture,
    bool raw,
    FILE *packet_log,
    struct dedup_state *dedup)
{
    // GDO0 can stay at its final level indefinitely. Cap this unbounded
    // interval so the decoder can still sample the last Manchester half-bit.
    if (capture->active && capture->count < CAPTURE_PULSES) {
        uint64_t now;
        struct timespec ts;

        if (clock_gettime(CLOCK_MONOTONIC, &ts) == 0) {
            now = (uint64_t)ts.tv_sec * 1000000000ULL + ts.tv_nsec;

            if (now > capture->last_ns) {
                uint64_t us = (now - capture->last_ns) / 1000;

                if (us > END_PULSE_US) {
                    us = END_PULSE_US;
                }
                append_pulse(capture, us * 1000);
            }
        }
    }
    if (show_capture(capture, raw, packet_log, dedup) < 0) return -1;
    capture->active = false;
    return 0;
}

static int on_edge(
    struct capture *capture,
    const struct gpio_v2_line_event *event,
    bool raw,
    FILE *packet_log,
    struct dedup_state *dedup)
{
    unsigned level = event->id == GPIO_V2_LINE_EVENT_RISING_EDGE ? 1U : 0U;
    uint64_t time = event->timestamp_ns;

    if (capture->active && time > capture->last_ns && level != capture->last_level) {
        uint64_t interval = time - capture->last_ns;
        if (interval >= IDLE_NS || capture->count == CAPTURE_PULSES) {
            // A long idle interval separates bursts. The decoder expects a
            // 2.8-4.2 ms low preamble gap, even if the actual idle is longer.
            if (capture->count == CAPTURE_PULSES) {
                fprintf(stderr, "Pulse buffer full; capture may be truncated\n");
            }
            if (finish_capture(capture, raw, packet_log, dedup) < 0) return -1;
        } else {
            append_pulse(capture, interval);
        }
    } else if (capture->active) {
        fprintf(stderr, "Out-of-order GPIO edge; dropping partial capture\n");
        capture->active = false;
        capture->count = 0;
    }
    if (!capture->active) {
        capture->count = 0;
        capture->start_ns = time;
        if (level) {
            capture->pulses[capture->count++] = (oregon_v3_pulse_t){3500, 0};
            // Normalized low gap precedes the first rising edge.
            capture->start_ns = time >= 3500000ULL ? time - 3500000ULL : 0;
        }
    }
    capture->active = true;
    capture->last_ns = time;
    capture->last_level = level;
    return 0;
}

static int run_receiver(
    int gpio_fd,
    bool raw,
    FILE *packet_log,
    storage_t *storage)
{
    struct capture capture = {0};
    static struct dedup_state dedup = {0};
    dedup.output = stdout;
    dedup.storage = storage;
    uint32_t last_seqno = 0;

    for (;;) {
        struct timespec now;
        if (clock_gettime(CLOCK_MONOTONIC, &now) < 0) {
            perror("check pending readings");
            return -1;
        }
        uint64_t now_ns = (uint64_t)now.tv_sec * 1000000000ULL + now.tv_nsec;
        if (flush_expired(&dedup, now_ns) < 0) return -1;
        struct pollfd pfd = {.fd = gpio_fd, .events = POLLIN};
        int ready = poll(&pfd, 1, 10);

        if (ready < 0) {
            if (errno == EINTR) continue;
            perror("poll GDO0");
            return -1;
        }

        if (ready == 0) {
            if (capture.active && finish_capture(&capture, raw, packet_log, &dedup) < 0) return -1;
            continue;
        }
        if (!(pfd.revents & POLLIN)) {
            fprintf(stderr, "GPIO edge stream closed or failed\n");
            return -1;
        }

        struct gpio_v2_line_event events[128];
        ssize_t bytes = read(gpio_fd, events, sizeof(events));
        if (bytes < 0) {
            if (errno == EINTR) continue;
            perror("read GDO0 edges");
            return -1;
        }

        if (bytes == 0 || bytes % sizeof(events[0]) != 0) {
            fprintf(stderr, "Invalid GPIO edge read\n");
            return -1;
        }

        for (size_t i = 0; i < (size_t)bytes / sizeof(events[0]); ++i) {
            if (last_seqno && events[i].seqno != last_seqno + 1) {
                fprintf(
                    stderr,
                    "Lost GPIO edges (%u -> %u); dropping partial capture\n",
                    last_seqno,
                    events[i].seqno);
                capture.active = false;
                capture.count = 0;
            }
            last_seqno = events[i].seqno;
            if (on_edge(&capture, &events[i], raw, packet_log, &dedup) < 0) return -1;
        }
    }
}

static void usage(FILE *stream, const char *name)
{
    fprintf(stream,
            "Usage: %s [OPTIONS]\n"
            "Receive Oregon v3 sensor transmissions from a CC1101 and save readings to SQLite.\n"
            "\n"
            "Options:\n"
            "  --spi PATH         SPI device (default: /dev/spidev0.0)\n"
            "  --gpiochip PATH    GPIO chip (default: /dev/gpiochip0)\n"
            "  --gdo OFFSET       GDO0 line offset (default: 25)\n"
            "  --database PATH    SQLite database (default: ./collector.sqlite3)\n"
            "  --packet-log PATH  Append checksum-valid bursts before deduplication\n"
            "  --raw              Print captured pulse durations for debugging\n"
            "  --help             Show this help and exit\n"
            "\n"
            "Readings are printed after they are saved. Use an absolute database path\n"
            "in a writable directory when running as a service.\n",
            name);
}

int main(int argc, char **argv)
{
    const char *spi_path = "/dev/spidev0.0", *gpio_path = "/dev/gpiochip0";
    const char *packet_log_path = NULL;
    const char *database_path = "collector.sqlite3";
    unsigned offset = 25;
    bool raw = false;

    for (int i = 1; i < argc; ++i) {
        if (!strcmp(argv[i], "--raw")) {
            raw = true;
        } else if (!strcmp(argv[i], "--help")) {
            usage(stdout, argv[0]);
            return 0;
        } else if (!strcmp(argv[i], "--spi") && i + 1 < argc) {
            spi_path = argv[++i];
        } else if (!strcmp(argv[i], "--gpiochip") && i + 1 < argc) {
            gpio_path = argv[++i];
        } else if (!strcmp(argv[i], "--packet-log") && i + 1 < argc) {
            packet_log_path = argv[++i];
        } else if (!strcmp(argv[i], "--database") && i + 1 < argc) {
            database_path = argv[++i];
        } else if (!strcmp(argv[i], "--gdo") && i + 1 < argc) {
            char *end;
            errno = 0;
            unsigned long number = strtoul(argv[++i], &end, 10);
            if (errno || *end || number > UINT_MAX) {
                usage(stderr, argv[0]);
                return 2;
            }
            offset = (unsigned)number;
        } else {
            usage(stderr, argv[0]);
            return 2;
        }
    }

    setvbuf(stdout, NULL, _IOLBF, 0);

    int radio = open_radio(spi_path);
    if (radio < 0) return 1;
    if (configure_radio(radio) < 0) {
        close(radio);
        return 1;
    }

    int gpio = request_edges(gpio_path, offset);
    if (gpio < 0) {
        close(radio);
        return 1;
    }

    // SRX
    if (strobe(radio, 0x34) < 0) {
        close(gpio);
        close(radio);
        return 1;
    }
    struct timespec delay = {.tv_nsec = 5000000};
    nanosleep(&delay, NULL);

    uint8_t state;
    if (read_status(radio, 0x35, &state) < 0) {
        close(gpio);
        close(radio);
        return 1;
    }
    fprintf(
        stderr,
        "CC1101 MARCSTATE=0x%02X (%s); listening on %s line %u\n",
        state & 0x1f,
        (state & 0x1f) == 0x0d ? "RX" : "not RX",
        gpio_path,
        offset);
    FILE *packet_log = packet_log_path ? fopen(packet_log_path, "a") : NULL;
    if (packet_log_path && !packet_log) {
        perror(packet_log_path);
        close(gpio);
        close(radio);
        return 1;
    }
    storage_t *storage = storage_open(database_path);
    if (!storage) {
        if (packet_log) {
            fclose(packet_log);
        }
        close(gpio);
        close(radio);
        return 1;
    }
    fprintf(stderr, "Saving readings to %s\n", database_path);
    int result = run_receiver(gpio, raw, packet_log, storage);

    storage_close(storage);
    if (packet_log && fclose(packet_log) == EOF) {
        perror("close packet log");
        result = -1;
    }
    close(gpio);
    close(radio);
    return result < 0 ? 1 : 0;
}
