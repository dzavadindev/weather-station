#ifndef STORAGE_H
#define STORAGE_H

#include "oregon_v3.h"

#include <stdbool.h>
#include <stdint.h>

typedef struct storage storage_t;

/* Opens or creates a database. Returns NULL and writes to stderr on failure. */
storage_t *storage_open(const char *path);

/* Saves one already-deduplicated reading and its device mapping atomically.
 * Returns 0 on success, -1 on failure; errors are available via storage_error.
 */
int storage_save_reading(
    storage_t *storage,
    const oregon_v3_packet_t *packet,
    uint64_t timestamp_ms,
    bool lowbattery);

/* The returned string is owned by storage and is valid until the next operation. */
const char *storage_error(const storage_t *storage);
void storage_close(storage_t *storage);

#endif
