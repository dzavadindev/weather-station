# Pi data collection (C)

This receiver configures a CC1101 over Linux SPI, timestamps both edges of its GDO0 asynchronous data output using the Linux GPIO character-device v2 API, and feeds the measured pulse durations to the Oregon v3 decoder. It saves one deduplicated reading per sensor transmission to a local SQLite database before printing it to stdout, and can append a pre-deduplication diagnostic packet log. 

## Hardware

The defaults assume a Raspberry Pi Zero 2, SPI0 CE0, and a CC1101 with a **26 MHz crystal**:

| CC1101 | Pi GPIO (BCM) | Physical pin |
| --- | --- | --- |
| VCC | 3.3 V | 1 or 17 |
| GND | Ground | 6 |
| SCK | GPIO11 / SPI0 SCLK | 23 |
| MOSI / SI | GPIO10 / SPI0 MOSI | 19 |
| MISO / SO | GPIO9 / SPI0 MISO | 21 |
| CSN | GPIO8 / SPI0 CE0 | 24 |
| GDO0 | GPIO25 | 22 |

**Use 3.3 V only**; check the module's actual crystal and pin labels before wiring. Do not connect GDO0 to the SPI chip-select GPIO. Radio settings (433.92 MHz, asynchronous ASK/OOK, GDO0 serial data) are carried over from the previous ESP receiver and require the 26 MHz crystal. The kernel GPIO line offset defaults to 25 on `/dev/gpiochip0`; verify the chip/offset on your Pi (for example with `gpioinfo -c gpiochip0 25`).

Enable SPI with `sudo raspi-config` → Interface Options → SPI, then reboot and check that `/dev/spidev0.0` exists. The program also needs access to `/dev/gpiochip0`. 

## Build and run

Requires a C compiler, CMake 3.22+, Linux GPIO/SPI UAPI headers (`linux/gpio.h` and `linux/spi/spidev.h`), and SQLite development headers and library (`sudo apt install libsqlite3-dev` on Raspberry Pi OS). For the separate `uploader` target, install libcurl development files (`sudo apt install libcurl4-openssl-dev`); CMake skips this target with a warning if they are missing.

```sh
cd data-collection
cmake -S . -B build
cmake --build build
ctest --test-dir build --output-on-failure
./build/receiver --packet-log packet-observations.log
```

`--packet-log PATH` appends one line per **checksum-valid burst, before deduplication** to a separate file. Each line contains its estimated UTC Unix `timestamp_ms` (at the beginning of the preamble), type, channel code, rolling ID, temperature in tenths of a degree Celsius, humidity percent, flags, and all 17 payload nibbles in hex. Bursts in the same capture get separate timestamps derived from their GPIO edge offsets. The Pi's clock should be synchronized for meaningful UTC times. The packet log is mainlt for protocol analysis.

The receiver creates `collector.sqlite3` in its current working directory by default; `--database PATH` selects another file. For a service, use an **absolute** path in a writable directory. SQLite may create `-wal` and `-shm` sidecar files; keep them alongside the database. If a database write fails, the receiver reports an error and exits rather than claiming the reading was saved.

`devices` maps each observed `(channel_code, rolling_id)` to a persistent UUID and optional label. `readings` has a non-reused integer `id`, device foreign key, UTC `timestamp_ms`, integer `temperature_tenths`, integer `humidity_percent`, provisional boolean `lowbattery`, `raw_flags`, and the 17 decoded nibbles as `payload_hex`. 

Stdout contains `reading` lines **after a successful SQLite insert**: the first valid burst per `(channel_code, rolling_id)` in a one-second monotonic-time window becomes one reading, emitted after that window closes. A later transmission is kept even when its temperature and humidity have not changed. The `reading` line uses the first burst's timestamp and packet fields; the packet log continues to record **every** valid burst. `lowbattery=1` is a **provisional** interpretation of the payload flags. 

With `--raw`, stdout also includes each capture's `level:duration_us` intervals, including captures that did not decode. Diagnostic radio information and edge-loss warnings go to stderr. Override defaults with `--spi PATH`, `--gpiochip PATH`, and `--gdo OFFSET`. 

GPIO events have kernel monotonic timestamps, so userspace scheduling delay does not directly affect measured pulse widths. A 10 ms edge-free interval ends a capture. The unbounded final level is capped for decoding, and a long idle-low gap is normalized to the decoder's preamble-gap range. Lost edges (detected by event sequence numbers) cause the partial capture to be discarded.

## Manual backend upload

Copy `.env.example` to `.env` in `data-collection/` and set `BACKEND_URL` to the reachable backend address (`http://computer-ip:8000`, **no trailing slash**), `COLLECTOR_TOKEN` to the same long random secret configured in the backend `.env` (or process environment), and `DATABASE_PATH` to the **absolute path of the existing receiver SQLite file**. `.env` is ignored by git. The uploader accepts only plain `KEY=value` lines (no quotes, shell expansion, or inline comments). Keep this file readable only by the service account (`chmod 600 .env`).

Start the backend bound to a LAN-accessible interface rather than localhost (for example `uv run fastapi run --host 0.0.0.0` in `backend/`), configure `COLLECTOR_TOKEN` in `backend/.env` (or its process environment), and allow the Pi to reach that port through your firewall. From `data-collection/`, run:

```sh
./build/uploader .env
```

The receiver can continue writing during uploads. The uploader opens an **existing** database (it will not create a new empty one), creates a persistent collector UUID and an `uploaded_readings` acknowledgement table, registers the Pi's device UUIDs with the backend, then POSTs pending readings in batches of at most 100. Only a complete successful server acknowledgement marks the exact snapshot of rows uploaded; failed transfers leave them pending for a later run. A lost response after server commit is safe to retry because the backend checks the collector UUID and reading ID for duplicates. All original readings remain in the Pi database. Keep the database and SQLite sidecars safe: losing the collector UUID or reusing its identity with different readings will cause backend conflicts. This is a **manual** command; there is no timer or purge yet. New backend records are stored in the separate `collector_readings` table, not exposed by the legacy frontend GET endpoints.

**Security:** plain HTTP exposes the bearer token to anyone able to observe LAN traffic. Use HTTPS or a VPN beyond a trusted private network; never commit the token, and avoid exposing the backend port publicly.
