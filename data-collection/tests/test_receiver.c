#define main receiver_entry
#include "../src/receiver.c"
#undef main

#include <assert.h>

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
        on_edge(&wave->captured, &edge, false);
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
    on_edge(&wave.captured, &end, false);
    assert(oregon_v3_decode(wave.captured.pulses, wave.captured.count, &packet, 1) == 1);
    assert(packet.rolling_id == 0x6E);
    assert(packet.temperature_tenths == 268);
    assert(packet.humidity_percent == 46);
    puts("GPIO edge-to-pulse test passed");
    return 0;
}
