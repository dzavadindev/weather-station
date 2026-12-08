# Pi data collection (C)

This receiver configures a CC1101 over Linux SPI, timestamps both edges of its GDO0 asynchronous data output using the Linux GPIO character-device v2 API, and feeds the measured pulse durations to the existing Oregon v3 decoder. It prints checksum-valid weather packets to stdout; it does not yet save or upload records.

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
./build/receiver --raw
```

Without `--raw`, stdout contains only decoded packet lines. With `--raw`, each capture is also printed as `level:duration_us` intervals, including captures that did not decode; diagnostic radio information and edge-loss warnings go to stderr. Override defaults with `--spi PATH`, `--gpiochip PATH`, and `--gdo OFFSET`. Stop with Ctrl-C.

GPIO events have kernel monotonic timestamps, so userspace scheduling delay does not directly affect measured pulse widths. A 10 ms edge-free interval ends a capture. The unbounded final level is capped for decoding, and a long idle-low gap is normalized to the decoder's preamble-gap range. Lost edges (detected by event sequence numbers) cause the partial capture to be discarded. A successful build alone does **not** establish reliable RF capture: compare real packet counts and raw pulses under Pi load before building storage on top of this receiver.

The Linux build uses CMake and the sources under `src/`. Recorded-capture tests are optional when `captures.log` is absent.
