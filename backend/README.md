# Backend setup

## Configure

From `backend/`, copy the example and edit the copy:

```sh
cp .env.example .env
chmod 600 .env
```

| Setting | Value |
| --- | --- |
| `COLLECTOR_TOKEN` | A long random secret matching the Pi uploader’s `.conf`. Required for Pi uploads and on-demand updates. |
| `RPI_URL` | The Pi uploader’s base URL, e.g. `http://pi-host:8081`. Required for on-demand updates only. Use an address the backend can reach. |
| `DATABASE_PATH` | Optional writable SQLite path. Use an absolute path, or omit it to use `backend/data/sensor_data.sqlite3` when running from the checkout. |

Use plain `KEY=value` lines without quotes, shell expansion, or inline comments. Remove unused entries rather than leaving them blank. Process environment values take precedence. Set `BACKEND_ENV_FILE` in the process environment to use a different file. File edits apply on the next request; restart the process to change its environment.

## Run locally

Requires Python 3.14+ and [uv](https://docs.astral.sh/uv/). From `backend/`:

```sh
uv run --locked fastapi dev
```

Open `http://localhost:8000/docs`. To verify the server, request `http://localhost:8000/api/health`. To accept uploads from a Pi on another host, run `uv run --locked fastapi run --host 0.0.0.0` and point the Pi’s `BACKEND_URL` at the backend host’s LAN address on port `8000`. 

## Run in Docker

From `backend/`, create the shared network once, then build and run the backend:

```sh
docker network create weather-station
docker build -t weather-station-backend .
docker run -d --name backend --network weather-station \
  --env-file .env -p 127.0.0.1:8000:8000 \
  -v weather-station-data:/data weather-station-backend
```

Start this container before the [frontend container](../frontend/README.md#run-in-docker). Omit `DATABASE_PATH` from the container’s environment to use `/data/sensor_data.sqlite3`, or set another path under `/data`. If the Pi is on another machine, replace `127.0.0.1` in the port mapping with the host’s LAN IP. Recreate the container to apply changes to `.env` or the port mapping.

For **Update**, allow the backend to reach `RPI_URL`. The dashboard uses the backend’s default 135-second wait. Keep the Pi’s upload deadline below that, or increase the backend default and proxy timeout together. Direct API callers can override the backend wait with `?timeout_seconds=180`, for example (allowed range: 1–3660 seconds).
