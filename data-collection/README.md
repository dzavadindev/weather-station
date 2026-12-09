# Pi data collection (C)

This receiver configures a CC1101 over Linux SPI, timestamps both edges of its GDO0 asynchronous data output using the Linux GPIO character-device v2 API, and feeds the measured pulse durations to the Oregon v3 decoder. It prints one deduplicated reading per sensor transmission to stdout and can append a pre-deduplication diagnostic packet log; it does not yet store readings in SQLite or upload them.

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

Enable SPI with `sudo raspi-config` → Interface Options → SPI, then reboot and check that `/dev/spidev0.0` exists. The program also needs access to `/dev/gpiochip0`. Run it as a user with SPI and GPIO device permissions; avoid using root unless needed for initial troubleshooting.

## Build and run

Requires a C compiler, CMake 3.22+, and Linux GPIO/SPI UAPI headers (`linux/gpio.h` and `linux/spi/spidev.h`); no third-party GPIO library is required.

```sh
cd data-collection
cmake -S . -B build
cmake --build build
ctest --test-dir build --output-on-failure
./build/receiver --packet-log packet-observations.log
```

`--packet-log PATH` appends one line per **checksum-valid burst, before deduplication** to a separate file. Each line contains its estimated UTC Unix `timestamp_ms` (at the beginning of the preamble), type, channel code, rolling ID, temperature in tenths of a degree Celsius, humidity percent, flags, and all 17 payload nibbles in hex. Bursts in the same capture get separate timestamps derived from their GPIO edge offsets. The Pi's clock should be synchronized for meaningful UTC times. The packet log is for protocol analysis, not a bounded production datastore; rotate or remove it after the experiment. Do not mix it with an older `--raw` log such as `collection.log`.

Stdout contains `reading` lines: the first valid burst per `(channel_code, rolling_id)` in a one-second monotonic-time window becomes one reading, emitted after that window closes. A later transmission is kept even when its temperature and humidity have not changed. The `reading` line uses the first burst's timestamp and packet fields; the packet log continues to record **every** valid burst. `lowbattery=1` is a **provisional** interpretation of the second bit from the left in the 4-bit `flags` field (`0x4`): a clear bit means low battery, and a set bit means OK. The battery-swap captures include counterexamples, so verify this rule before relying on it for alerts. The diagnostic packet log keeps the unchanged raw `flags` and full payload for reanalysis.

With `--raw`, stdout also includes each capture's `level:duration_us` intervals, including captures that did not decode. Diagnostic radio information and edge-loss warnings go to stderr. Override defaults with `--spi PATH`, `--gpiochip PATH`, and `--gdo OFFSET`. Stop with Ctrl-C.

GPIO events have kernel monotonic timestamps, so userspace scheduling delay does not directly affect measured pulse widths. A 10 ms edge-free interval ends a capture. The unbounded final level is capped for decoding, and a long idle-low gap is normalized to the decoder's preamble-gap range. Lost edges (detected by event sequence numbers) cause the partial capture to be discarded. A successful build alone does **not** establish reliable RF capture: compare real packet counts and raw pulses under Pi load before building storage on top of this receiver.

The Linux build uses CMake and the sources under `src/`. Recorded-capture tests are optional when `captures.log` is absent.
