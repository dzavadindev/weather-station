# Weather station backend

FastAPI service that stores temperature and humidity readings in SQLite. Pi collector and legacy sensor data are kept separate.

## Features

- **Pi uploads:** Register devices with `POST /api/collector/devices`, then upload batches of 1–100 readings with `POST /api/collector/readings`. Exact retries are safe; conflicting identities or reading IDs return 409.
- **Legacy uploads:** Register sensors with `POST /api/sensor/register`, then send an array of readings to `POST /api/sensor/data`.
- **Display:** List devices and readings with `GET /api/collector/devices`, `GET /api/collector/readings`, `GET /api/sensor/`, and `GET /api/sensor/data`. The readings endpoints accept `period=day|week|month|all` (default `all`); their `/today` variants summarize the rolling last 24 hours. Rename a Pi device with `PATCH /api/collector/devices/{uuid}` and `{ "description": "Living room" }`.

All POST routes require `Authorization: Bearer <COLLECTOR_TOKEN>`. Timestamps are Unix UTC milliseconds; collector display temperatures are °C and humidity is 0–1. See `/docs` for payload schemas and additional filters.

## Run

From `backend/` (Python 3.14+ and `uv`), create `.env`:

```text
COLLECTOR_TOKEN=<long-random-secret>
# Optional: DATABASE_PATH=/absolute/path/to/sensor_data.sqlite3
```

Keep `.env` private and untracked. The default database is `backend/data/sensor_data.sqlite3`; it and its tables are created on first use. There are no automatic schema migrations. Process environment values override `.env`; `BACKEND_ENV_FILE` can select another file.

```sh
uv run fastapi dev
```

Check `http://localhost:8000/api/health`, browse `http://localhost:8000/docs`, or try `curl 'http://localhost:8000/api/collector/readings?period=day'` after uploading data.

For a Pi on another machine, run `uv run fastapi run --host 0.0.0.0` and restrict the port with a firewall. On the Pi, copy `../data-collection/.conf.example` to `../data-collection/.conf`; set its `BACKEND_URL` (no trailing slash), matching `COLLECTOR_TOKEN`, and absolute path to the Pi receiver's SQLite database. From `data-collection/`, run `./build/uploader .conf` to upload collected readings.

**Access:** GET routes and the device-rename PATCH are unauthenticated. Keep the service on a trusted network; use HTTPS or a VPN when sending the token over an untrusted network. Never put the token in frontend code.

## Tests and sample data

From `backend/`, run `uv run python -m unittest discover -s tests`. For sample legacy readings, run `uv run python -m backend.seed` (adds data on every run).
