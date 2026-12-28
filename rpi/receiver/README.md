# Pi receiver setup

## Wire the radio

The defaults assume a Raspberry Pi Zero 2 and a CC1101 with a **26 MHz crystal**:

| CC1101 | Pi GPIO (BCM) | Physical pin |
| --- | --- | --- |
| VCC | 3.3 V | 1 or 17 |
| GND | Ground | 6 |
| SCK | GPIO11 | 23 |
| MOSI / SI | GPIO10 | 19 |
| MISO / SO | GPIO9 | 21 |
| CSN | GPIO8 (SPI0 CE0) | 24 |
| GDO0 | GPIO25 | 22 |

**Use 3.3 V, not 5 V.** Enable SPI in `sudo raspi-config` under **Interface Options**, then reboot. Check that the run user can access `/dev/spidev0.0` and `/dev/gpiochip0` (typically through the `spi` and `gpio` groups). Keep the Pi clock synchronized for accurate timestamps.

## Build and run

On Raspberry Pi OS, install a C compiler, CMake 3.22+, and `libsqlite3-dev`. From `rpi/receiver/`:

```sh
cmake -S . -B build -DBUILD_TESTING=ON
cmake --build build
ctest --test-dir build --output-on-failure
./build/receiver --database ./collector.sqlite3
```

Configure the receiver with flags when starting it:

| Option | Default or use |
| --- | --- |
| `--spi PATH` | SPI device; defaults to `/dev/spidev0.0`. |
| `--gpiochip PATH`, `--gdo OFFSET` | GPIO chip and line offset for GDO0; default to `/dev/gpiochip0` and `25`. |
| `--database PATH` | Defaults to `./collector.sqlite3`. For deployment, use an absolute path in a writable directory and point the [uploader](../uploader/README.md#configure) at the same file. |
| `--packet-log PATH`, `--raw` | Optional reception diagnostics: append checksum-valid bursts to a file or print pulse timings. |

Restart the receiver to apply flag changes. For unattended operation, set the flags in `ExecStart` in the [systemd receiver service](../systemd/README.md). When moving or backing up the queue, account for SQLite’s `-wal` and `-shm` sidecar files.
