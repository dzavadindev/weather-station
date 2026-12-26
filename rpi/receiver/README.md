# Pi data collection

The C **`receiver`** listens through a CC1101 radio, saves deduplicated readings from Oregon v3 wireless sensors in a local SQLite database, and prints saved readings to stdout. Optional raw pulse output and a packet log help diagnose reception.

Use the [Pi uploader API](../uploader/README.md) to send queued readings to the backend. The legacy C **`uploader`** is retained for rollback.

## Hardware

The defaults assume a Raspberry Pi Zero 2, a CC1101 with a **26 MHz crystal**, SPI0 CE0 (`/dev/spidev0.0`), and GDO0 on GPIO25 (`/dev/gpiochip0`, line 25):

| CC1101 | Pi GPIO (BCM) | Physical pin |
| --- | --- | --- |
| VCC | 3.3 V | 1 or 17 |
| GND | Ground | 6 |
| SCK | GPIO11 | 23 |
| MOSI / SI | GPIO10 | 19 |
| MISO / SO | GPIO9 | 21 |
| CSN | GPIO8 | 24 |
| GDO0 | GPIO25 | 22 |

**Use 3.3 V, not 5 V.** Enable SPI with `sudo raspi-config` (Interface Options → SPI), reboot, and check that `/dev/spidev0.0` exists. The receiver also needs permission to open `/dev/gpiochip0`. Verify your chip and line if your wiring differs; `./build/receiver --help` lists the overrides. Keep the Pi clock synchronized for accurate timestamps.

## Build and receive

On Raspberry Pi OS, install a C compiler, CMake 3.22+, SQLite development files (`libsqlite3-dev`), and libcurl development files (`libcurl4-openssl-dev`). The uploader target is skipped if libcurl is unavailable. From `rpi/receiver/`:

```sh
cmake -S . -B build
cmake --build build
ctest --test-dir build --output-on-failure
./build/receiver --database ./collector.sqlite3
```

The receiver runs until stopped. `--database` defaults to `collector.sqlite3` in the current directory; use an **absolute** path in a writable directory for a service. `--packet-log PATH` appends checksum-valid bursts before deduplication; `--raw` prints pulse diagnostics. Saved readings and nonfatal dropped-edge/capture warnings go to stdout; fatal errors remain on stderr. In a systemd service, `StandardOutput=null` and `StandardError=journal` suppress routine output while retaining errors. See `./build/receiver --help` for the device options. Protect the database and its SQLite sidecar files (`-wal`, `-shm`) when moving or backing it up.

## Legacy C uploader

Do not run the legacy uploader against the same database while the Python API is running. The [systemd timer](../uploader/DEPLOY.md) now calls the Python API instead. For manual use or rollback, copy `../uploader/.conf.example` to `.conf` and edit the three values:

```text
BACKEND_URL=http://backend-host:8000
COLLECTOR_TOKEN=the-same-secret-as-the-backend
DATABASE_PATH=/absolute/path/to/collector.sqlite3
```

`BACKEND_URL` must be reachable from the Pi and have no trailing slash; `COLLECTOR_TOKEN` must match the backend's `.env`. `DATABASE_PATH` must point to the **existing receiver database**: the uploader will not create one. The config accepts plain `KEY=value` lines without quotes, shell expansion, or inline comments. Keep `.conf` private (`chmod 600 .conf`); it is ignored by Git.

```sh
./build/uploader           # reads .conf in the current directory
./build/uploader /absolute/path/to/uploader.conf  # explicit config for a service
./build/uploader --help
```

For systemd, keep the uploader config outside the repository (for example, `/etc/weather-station/uploader.conf`) and pass that absolute path to the uploader service. Make it readable by the service account, and back it up securely because it contains the token.

The receiver can continue writing during uploads. If the backend is down, pending readings stay in SQLite for the next run. Successful uploads remove acknowledged readings from the Pi database; back up the database to preserve pending readings and persistent collector/device identities. The backend must listen on an address reachable from the Pi; see [the backend README](../../backend/README.md). Plain HTTP exposes the token on the network, so use HTTPS or a VPN outside a trusted LAN.
