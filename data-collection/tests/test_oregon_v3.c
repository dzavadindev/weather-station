#include "../src/oregon_v3.h"

#include <assert.h>
#include <stdio.h>
#include <string.h>

#define MAX_PULSES 2048u

typedef struct {
    oregon_v3_pulse_t pulses[MAX_PULSES];
    size_t count;
} waveform_t;

static void add(
    waveform_t *wave,
    unsigned level,
    uint32_t duration,
    int split)
{
    assert(wave->count + (split ? 2u : 1u) <= MAX_PULSES);
    if (split) {
        wave->pulses[wave->count++] = (oregon_v3_pulse_t){duration / 2u, (uint8_t)level};
        duration -= duration / 2u;
    }
    wave->pulses[wave->count++] = (oregon_v3_pulse_t){duration, (uint8_t)level};
}

static void bit(waveform_t *wave, unsigned value, int split)
{
    add(wave, value, 488u, split);
    add(wave, !value, 488u, split);
}

static void frame(waveform_t *wave, const uint8_t n[17], int split)
{
    unsigned i, j;
    add(wave, 0, 3500u, split);
    for (i = 0; i < 24u; ++i)
        bit(wave, 1, split);
    for (i = 0; i < 4u; ++i)
        bit(wave, i & 1u, split);
    for (i = 0; i < 17u; ++i) {
        for (j = 0; j < 4u; ++j)
            bit(wave, (n[i] >> j) & 1u, split);
    }
}

static void checksum(uint8_t n[17])
{
    unsigned i, sum = 0;
    for (i = 0; i < 15u; ++i)
        sum += n[i];
    n[15] = (uint8_t)(sum & 15u);
    n[16] = (uint8_t)((sum >> 4) & 15u);
}

static void synthetic_tests(void)
{
    static const uint8_t example[17] = {
        0xF, 8, 2, 4, 2, 0xE, 6, 0, 8, 6, 2, 0, 6, 4, 0xA, 7, 5
    };
    uint8_t n[17];
    waveform_t wave = {0};
    oregon_v3_packet_t out[4];
    uint64_t offsets_us[4];
    size_t i, frame_end;

    frame(&wave, example, 1); /* Split every half-bit into adjacent equal-level entries. */
    frame_end = wave.count;
    for (i = 0; i < 16u; ++i)
        bit(&wave, (0xDEADu >> i) & 1u, 1);
    assert(oregon_v3_decode(wave.pulses, wave.count, out, 4) == 1);
    assert(out[0].type == 0xF824 && out[0].channel_code == 2);
    assert(out[0].rolling_id == 0x6E && out[0].flags == 0);
    assert(out[0].temperature_tenths == 268 && out[0].humidity_percent == 46);
    assert(memcmp(out[0].nibbles, example, sizeof(example)) == 0);
    assert(oregon_v3_decode(wave.pulses, wave.count, out, 0) == 0);
    assert(oregon_v3_decode(NULL, wave.count, out, 4) == 0);
    assert(oregon_v3_decode(wave.pulses, wave.count, NULL, 4) == 0);
    for (i = 0; i < frame_end; ++i)
        assert(oregon_v3_decode(wave.pulses, i, out, 4) == 0);

    wave = (waveform_t){0};
    frame(&wave, example, 0);
    frame(&wave, example, 0);
    assert(oregon_v3_decode(wave.pulses, wave.count, out, 1) == 1);
    assert(oregon_v3_decode(wave.pulses, wave.count, out, 4) == 2);
    assert(oregon_v3_decode_timed(wave.pulses, wave.count, out, offsets_us, 4) == 2);
    assert(offsets_us[0] == 3500u);
    assert(offsets_us[1] == 3500u + 96u * 976u + 3500u);
    assert(oregon_v3_decode_timed(wave.pulses, wave.count, out, NULL, 4) == 0);
    wave.pulses[1].duration_us = 200;
    assert(oregon_v3_decode(wave.pulses, wave.count, out, 4) == 1);

    memcpy(n, example, sizeof(n));
    n[11] = 8;
    n[0] = 0xF;
    n[1] = 0xA;
    checksum(n);
    wave = (waveform_t){0};
    frame(&wave, n, 0);
    assert(oregon_v3_decode(wave.pulses, wave.count, out, 4) == 1);
    assert(out[0].type == 0xFA24 && out[0].temperature_tenths == -268);

    memcpy(n, example, sizeof(n));
    n[8] = 9; /* Wrong checksum. */
    wave = (waveform_t){0};
    frame(&wave, n, 0);
    assert(oregon_v3_decode(wave.pulses, wave.count, out, 4) == 0);
    memcpy(n, example, sizeof(n));
    n[0] = 0xE;
    checksum(n);
    wave = (waveform_t){0};
    frame(&wave, n, 0);
    assert(oregon_v3_decode(wave.pulses, wave.count, out, 4) == 0);
    memcpy(n, example, sizeof(n));
    n[8] = 0xA;
    checksum(n);
    wave = (waveform_t){0};
    frame(&wave, n, 0);
    assert(oregon_v3_decode(wave.pulses, wave.count, out, 4) == 0);
    memcpy(n, example, sizeof(n));
    n[13] = 0xA;
    checksum(n);
    wave = (waveform_t){0};
    frame(&wave, n, 0);
    assert(oregon_v3_decode(wave.pulses, wave.count, out, 4) == 0);
    memcpy(n, example, sizeof(n));
    n[13] = 9;
    n[12] = 9;
    checksum(n);
    wave = (waveform_t){0};
    frame(&wave, n, 0);
    assert(oregon_v3_decode(wave.pulses, wave.count, out, 4) == 1);
    n[13] = 9;
    n[12] = 9;
    n[10] = 8;
    checksum(n);
    wave = (waveform_t){0};
    frame(&wave, n, 0);
    assert(oregon_v3_decode(wave.pulses, wave.count, out, 4) == 0);

    wave = (waveform_t){0};
    frame(&wave, example, 0);
    wave.pulses[0].duration_us = 2700;
    assert(oregon_v3_decode(wave.pulses, wave.count, out, 4) == 0);
    wave.pulses[0].duration_us = 3500;
    wave.pulses[1].duration_us = 200;
    assert(oregon_v3_decode(wave.pulses, wave.count, out, 4) == 0);
    wave.pulses[1].duration_us = 488;
    wave.pulses[49].level = 1; /* Break the first sync bit. */
    assert(oregon_v3_decode(wave.pulses, wave.count, out, 4) == 0);
    wave.pulses[49].level = 0;
    wave.pulses[70].duration_us = 100;
    assert(oregon_v3_decode(wave.pulses, wave.count, out, 4) == 0);
}

/* The capture log is optional: run from data-collection/ to exercise it. */
static void capture_tests(void)
{
    static const int expected_temp[4] = {268, 53, 249, 267};
    static const unsigned expected_humidity[4] = {46, 74, 45, 46};
    static const unsigned expected_id[4] = {0x6E, 0x64, 0x73, 0x6E};
    static const unsigned expected_channel[4] = {2, 0, 1, 2};
    FILE *log = fopen("captures.log", "r");
    waveform_t wave = {0};
    oregon_v3_packet_t out[8];
    char line[256];
    unsigned capture = 0, frame, level, prior_level = 0;
    unsigned long time, prior_time = 0, ignored;
    size_t j;
    int started = 0;
    if (!log) {
        puts("capture log absent; skipped optional real-capture tests");
        return;
    }
    while (fgets(line, sizeof(line), log)) {
        if (sscanf(line, "CAPTURE,%u,", &frame) == 1) {
            if (capture) {
                assert(capture <= 4);
                assert(oregon_v3_decode(wave.pulses, wave.count, out, 8) == 3);
                for (j = 0; j < 3; ++j) {
                    assert(out[j].temperature_tenths == expected_temp[capture - 1]);
                    assert(out[j].humidity_percent == expected_humidity[capture - 1]);
                    assert(out[j].rolling_id == expected_id[capture - 1]);
                    assert(out[j].channel_code == expected_channel[capture - 1]);
                    assert(capture == 4 ? (out[j].type == 0xF024 || out[j].type == 0xF224) :
                        (out[j].type == 0xF824 || out[j].type == 0xFA24));
                }
            }
            assert(frame == capture + 1);
            capture = frame;
            wave = (waveform_t){0};
            started = 0;
        } else if (sscanf(
                       line,
                       "START,%u,%lu,%u,%lu",
                       &frame,
                       &time,
                       &level,
                       &ignored) == 4 &&
                   frame == capture) {
            prior_time = time;
            prior_level = level;
            started = 1;
        } else if (sscanf(
                       line,
                       "EDGE,%u,%lu,%u,%lu",
                       &frame,
                       &time,
                       &level,
                       &ignored) == 4 &&
                   started && frame == capture) {
            assert(time > prior_time && time - prior_time == ignored);
            add(&wave, prior_level, (uint32_t)(time - prior_time), 0);
            prior_time = time;
            prior_level = level;
        }
    }
    assert(capture == 4);
    assert(oregon_v3_decode(wave.pulses, wave.count, out, 8) == 3);
    for (j = 0; j < 3; ++j) {
        assert(out[j].temperature_tenths == 267 && out[j].humidity_percent == 46);
        assert(out[j].rolling_id == 0x6E && out[j].channel_code == 2);
        assert(out[j].type == 0xF024 || out[j].type == 0xF224);
    }
    fclose(log);
    puts("4 recorded captures: 3 bursts each verified");
}

int main(void)
{
    synthetic_tests();
    capture_tests();
    puts("oregon_v3 tests passed");
    return 0;
}
