# Weather station backend

FastAPI service backed by a local SQLite file.

## Run

From `backend/`:

```sh
uv run fastapi dev
```

Copy `backend/.env.example` to `backend/.env` and set `COLLECTOR_TOKEN` to the same long random secret as the Pi. Keep `.env` private (`chmod 600 .env`) and never commit it. The backend reads this file from the `backend/` directory regardless of its working directory. It supports plain `KEY=value` lines for `COLLECTOR_TOKEN` and optional `DATABASE_PATH`, with blank lines and whole-line `#` comments; it does not interpret quotes, shell variables, `~`, or inline comments. Process environment values take precedence (even an empty `COLLECTOR_TOKEN`, which disables POST authentication); set `BACKEND_ENV_FILE` to an explicit file path if needed. A missing default `.env` remains optional, but a missing explicitly configured file or invalid file fails data-provision POSTs closed. Changes to `.env` are picked up on the next request.

By default, data is stored in `backend/data/sensor_data.sqlite3`. Set `DATABASE_PATH` in `.env` or the process environment to use another SQLite file (prefer an absolute path); the database and tables are created on first use. Schema migrations are not supported during development: delete the old SQLite file (including any `-wal` and `-shm` files) while the backend is stopped before starting with a changed schema.

## Pi collector intake

Set `COLLECTOR_TOKEN` in the backend `.env` (or process environment) to the same long random secret as the Pi's `data-collection/.env`; without it, data-provision POSTs fail closed with HTTP 503. All four POST routes require `Authorization: Bearer <token>`; missing or invalid credentials get HTTP 401. Bind to a LAN-accessible host if the Pi is on another machine (for example `uv run fastapi run --host 0.0.0.0`); restrict the port with your firewall. Plain HTTP reveals the token to observers: use HTTPS or a VPN outside a trusted private network.

The Pi registers devices with `POST /api/collector/devices` (`collector_id`, `uuid`, `channel_code`, `rolling_id`, optional `label`), then sends batches of up to 100 to `POST /api/collector/readings` (`collector_id`, `readings`). Each reading contains its local integer `id`, `device_uuid`, Unix UTC `timestamp_ms`, integer `temperature_tenths`, integer `humidity_percent`, boolean `lowbattery`, integer `raw_flags`, and uppercase 17-digit `payload_hex`. Exact registration/readings retries succeed; conflicting identities or reused reading IDs with changed content return 409. A successful response reports `accepted` and `inserted` after commit; the backend prints newly inserted payloads. These normalized collector tables are separate from the legacy `sensor_data` GET API and are not yet visible to the frontend. The Pi does not delete local records after upload.

## API

- `POST /api/sensor/register` accepts `{ "uuid": "aaaaaaaa-aaaa-4aaa-aaaa-aaaaaaaaaaaa", "description": "Outside" }`. `description` is optional; when omitted, it becomes `Sensor N`, where N is the current number of registered sensors plus one. Returns HTTP 201 with `{ "uuid", "description" }`; duplicate UUIDs return HTTP 409.
- `GET /api/sensor/` returns all registered sensors as `{ "uuid", "description" }` objects.
- `POST /api/sensor/data` accepts a JSON **array** of `{ "uuid": "aaaaaaaa-aaaa-4aaa-aaaa-aaaaaaaaaaaa", "humidity": 0.55, "temperature": 21.4, "battery": 0.9, "timestamp": 1730000000000 }` readings. Every UUID must already be registered, or the whole batch is rejected with HTTP 400. Humidity and battery must be finite numbers between 0 and 1; temperature must be a finite number; timestamp must be a nonnegative integer Unix UTC timestamp in milliseconds. Returns HTTP 201 and `{"inserted": N}`. Invalid input returns HTTP 422.
- `GET /api/sensor/data/today` returns one summary per sensor with readings in the rolling last 24 hours: `{ "uuid", "average_humidity", "average_temperature", "battery", "latest_timestamp" }`. Humidity and temperature are arithmetic means of all readings for that sensor in the window; battery and `latest_timestamp` come from its most recent reading (ties at the same timestamp use the most recently inserted reading). The window includes its start and the current server time, excluding future readings. Sensors without recent readings are omitted. Despite the endpoint name, this is not a local calendar-day summary.
- `GET /api/sensor/data?period=week&device=aaaaaaaa-aaaa-4aaa-aaaa-aaaaaaaaaaaa` returns readings in ascending timestamp order. `period` accepts `day` (rolling 24 hours), `week` (rolling 7 days), `month` (rolling 30 days), or `all` (no time bound). Rolling windows start inclusively and include readings through the current server time; future readings are excluded. Repeat `device` to select multiple sensor UUIDs; omit it for all devices. Alternatively, optional `from` (inclusive) and `to` (exclusive) select an explicit range using nonnegative Unix UTC milliseconds. Either bound can be omitted, and equal bounds return no readings. `period` cannot be combined with `from` or `to` (even for `all`); omit all time parameters to return all readings. Invalid parameters or `from > to` return HTTP 422.

## Seed mock data

```sh
uv run python -m backend.seed
```

Registers stable `Bathroom` and `Balcony` UUIDs (if not already present) and inserts 48 readings per sensor, 30 minutes apart, ending at the current UTC minute. Bathroom stays near 23–25 °C and 45–50% humidity; Balcony warms from roughly 4–5 °C toward 9–10 °C and cools again, with 30–45% humidity. Small deterministic variations keep the curves realistic. Rerunning the seed adds another 96 readings; it does not delete existing data, including sensors from an earlier seed version. For exactly these two sensors, start with a fresh database.

## Tests

```sh
uv run python -m unittest discover -s tests
```
