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

Copy `.env.example` to `.env` in `data-collection/` and set `BACKEND_URL` to the reachable backend address (`http://computer-ip:8000`, **no trailing slash**), `COLLECTOR_TOKEN` to the same long random secret configured in the backend `.env` (or process environment), and `DATABASE_PATH` to the **absolute path of the existing receiver SQLite file**. The uploader reads these keys **from the file passed as its argument**. 

```sh
./build/uploader .env
```
