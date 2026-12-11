#ifndef OREGON_V3_H
#define OREGON_V3_H

#include <stddef.h>
#include <stdint.h>

/** One measured GDO0 level and its duration in microseconds. */
typedef struct {
    uint32_t duration_us;
    uint8_t level;
} oregon_v3_pulse_t;

/** A checksum-validated, THGR810-like Oregon v3 weather packet.
 *  The type field can vary between repeated UNNI bursts; rolling_id and
 *  channel_code are transmitted values, not verified physical device labels.
 */
typedef struct {
    uint16_t type;
    uint8_t channel_code;
    uint8_t rolling_id;
    uint8_t flags;
    int16_t temperature_tenths;
    uint8_t humidity_percent;
    uint8_t nibbles[17];
} oregon_v3_packet_t;

/**
 * @brief Find and decode v3 bursts in chronological GDO0 level/duration pulses.
 * @note Validates the 24-bit preamble, 0101 sync, high-to-low=1 Manchester
 *       coding, expected type family, BCD fields, and additive nibble checksum.
 *       Adjacent entries with equal levels are treated as one continuous pulse.
 * @param[in] pulses Measured signal intervals (not decoded bits).
 * @param[in] count Number of input intervals.
 * @param[out] packets Buffer for decoded packets.
 * @param[in] packet_capacity Maximum number of packets to return.
 * @return Number of valid packets written, at most packet_capacity.
 */
size_t oregon_v3_decode(
    const oregon_v3_pulse_t *pulses,
    size_t count,
    oregon_v3_packet_t *packets,
    size_t packet_capacity
);

/** As above, also return each burst's preamble-start offset in microseconds
 *  from the beginning of the first input pulse. offsets must have capacity
 *  for packet_capacity entries. Repeated bursts receive distinct offsets.
 */
size_t oregon_v3_decode_timed(
    const oregon_v3_pulse_t *pulses,
    size_t count,
    oregon_v3_packet_t *packets,
    uint64_t *offsets_us,
    size_t packet_capacity
);

#endif
