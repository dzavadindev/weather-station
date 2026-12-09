#include "oregon_v3.h"

#define PREAMBLE_BITS 24u
#define SYNC_BITS 4u
#define PAYLOAD_NIBBLES 17u
#define TOTAL_BITS (PREAMBLE_BITS + SYNC_BITS + 4u * PAYLOAD_NIBBLES)

typedef struct {
    size_t start, next;
    uint64_t begin, end;
    uint8_t level;
} pulse_run_t;

/* Treat adjacent entries of the same level as one continuous pulse. */
static int read_run(const oregon_v3_pulse_t *pulses, size_t count,
                    size_t start, uint64_t begin, pulse_run_t *run)
{
    size_t i = start;
    uint64_t end = begin;
    uint8_t level;
    if (i >= count || pulses[i].level > 1u) return 0;
    level = pulses[i].level;
    do {
        if (pulses[i].duration_us == 0u || UINT64_MAX - end < pulses[i].duration_us)
            return 0;
        end += pulses[i].duration_us;
        ++i;
        if (i < count && pulses[i].level > 1u) return 0;
    } while (i < count && pulses[i].level == level);
    run->start = start;
    run->next = i;
    run->begin = begin;
    run->end = end;
    run->level = level;
    return 1;
}

static int preceding_gap(const oregon_v3_pulse_t *pulses, size_t i)
{
    uint64_t length = 0;
    while (i > 0 && pulses[i - 1].level == 0u) {
        --i;
        if (pulses[i].duration_us == 0u) return 0;
        length += pulses[i].duration_us;
        if (length > 4200u) return 0;
    }
    return length >= 2800u;
}

static int preamble_period(const oregon_v3_pulse_t *pulses, size_t count,
                           size_t start, uint64_t *span)
{
    pulse_run_t high, low;
    uint64_t t = 0, last_rise = 0;
    size_t i = start;
    unsigned bit;
    for (bit = 0; bit < PREAMBLE_BITS; ++bit) {
        last_rise = t;
        if (!read_run(pulses, count, i, t, &high) || high.level != 1u ||
            high.end - t < 350u || high.end - t > 650u) return 0;
        i = high.next;
        t = high.end;
        if (!read_run(pulses, count, i, t, &low) || low.level != 0u ||
            low.end - t < 350u ||
            low.end - t > (bit == PREAMBLE_BITS - 1u ? 1300u : 650u)) return 0;
        i = low.next;
        t = low.end;
    }
    /* 23 full bit periods between the first and last rising edges. */
    if (last_rise < 23u * 850u || last_rise > 23u * 1100u) return 0;
    *span = last_rise;
    return 1;
}

static uint64_t bit_time(uint64_t span, unsigned bit, unsigned quarter)
{
    return (span * (4u * bit + quarter) + 46u) / 92u;
}

static int near(uint64_t actual, uint64_t expected, uint64_t tolerance)
{
    return actual > expected ? actual - expected <= tolerance :
                               expected - actual <= tolerance;
}

static int sample(const oregon_v3_pulse_t *pulses, size_t count,
                  pulse_run_t *run, uint64_t time)
{
    while (time >= run->end) {
        if (!read_run(pulses, count, run->next, run->end, run)) return 0;
    }
    return run->end - run->begin <= 1500u;
}

static int decode_burst(const oregon_v3_pulse_t *pulses, size_t count,
                        size_t start, uint64_t span, oregon_v3_packet_t *packet,
                        size_t *end_index)
{
    pulse_run_t run, first, previous;
    uint8_t n[PAYLOAD_NIBBLES] = {0};
    unsigned bit;
    unsigned checksum = 0;
    int temperature;
    if (!read_run(pulses, count, start, 0, &run)) return 0;
    previous = run;
    for (bit = 0; bit < TOTAL_BITS; ++bit) {
        unsigned value;
        if (!sample(pulses, count, &run, bit_time(span, bit, 1u))) return 0;
        first = run;
        if (bit != 0u) {
            if (first.start != previous.start) {
                if (first.start != previous.next ||
                    !near(first.begin, bit_time(span, bit, 0u), span / 92u))
                    return 0;
            }
        }
        if (!sample(pulses, count, &run, bit_time(span, bit, 3u)) ||
            run.start != first.next ||
            !near(run.begin, bit_time(span, bit, 2u), span / 92u)) return 0;
        value = first.level; /* high-low = 1; low-high = 0 */
        previous = run;
        if (bit < PREAMBLE_BITS) {
            if (value != 1u) return 0;
        } else if (bit < PREAMBLE_BITS + SYNC_BITS) {
            if (value != ((bit - PREAMBLE_BITS) & 1u)) return 0;
        } else {
            unsigned payload_bit = bit - PREAMBLE_BITS - SYNC_BITS;
            n[payload_bit / 4u] |= (uint8_t)(value << (payload_bit % 4u));
        }
    }
    packet->type = (uint16_t)((n[0] << 12) | (n[1] << 8) | (n[2] << 4) | n[3]);
    if ((packet->type & 0xF0FFu) != 0xF024u ||
        n[8] > 9u || n[9] > 9u || n[10] > 9u ||
        n[12] > 9u || n[13] > 9u) return 0;
    for (bit = 0; bit < 15u; ++bit) checksum += n[bit];
    if ((checksum & 255u) != (unsigned)(n[15] | (n[16] << 4))) return 0;
    temperature = 100 * n[10] + 10 * n[9] + n[8];
    if (n[11] & 8u) temperature = -temperature;
    if (temperature < -500 || temperature > 700 || 10u * n[13] + n[12] > 100u)
        return 0;
    packet->channel_code = n[4];
    packet->rolling_id = (uint8_t)(n[5] | (n[6] << 4));
    packet->flags = n[7];
    packet->temperature_tenths = (int16_t)temperature;
    packet->humidity_percent = (uint8_t)(10u * n[13] + n[12]);
    for (bit = 0; bit < PAYLOAD_NIBBLES; ++bit) packet->nibbles[bit] = n[bit];
    *end_index = run.next;
    return 1;
}

static size_t decode_packets(const oregon_v3_pulse_t *pulses, size_t count,
                             oregon_v3_packet_t *packets, uint64_t *offsets_us,
                             size_t packet_capacity)
{
    size_t i, written = 0;
    if (!pulses || !packets || packet_capacity == 0u) return 0;
    for (i = 1; i < count && written < packet_capacity; ++i) {
        uint64_t span;
        size_t end_index;
        oregon_v3_packet_t packet;
        if (pulses[i].level != 1u || pulses[i - 1].level != 0u ||
            !preceding_gap(pulses, i) ||
            !preamble_period(pulses, count, i, &span) ||
            !decode_burst(pulses, count, i, span, &packet, &end_index)) continue;
        if (offsets_us) {
            uint64_t offset = 0;
            for (size_t j = 0; j < i; ++j) offset += pulses[j].duration_us;
            offsets_us[written] = offset;
        }
        packets[written++] = packet;
        /* Do not search for a second candidate inside the decoded burst. */
        if (end_index > i + 1u) i = end_index - 1u;
    }
    return written;
}

size_t oregon_v3_decode(const oregon_v3_pulse_t *pulses, size_t count,
                        oregon_v3_packet_t *packets, size_t packet_capacity)
{
    return decode_packets(pulses, count, packets, NULL, packet_capacity);
}

size_t oregon_v3_decode_timed(const oregon_v3_pulse_t *pulses, size_t count,
                              oregon_v3_packet_t *packets, uint64_t *offsets_us,
                              size_t packet_capacity)
{
    if (!offsets_us) return 0;
    return decode_packets(pulses, count, packets, offsets_us, packet_capacity);
}
