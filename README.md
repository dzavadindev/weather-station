# Weather Station

**Active work in progress.** Weather Station is a project for growing plants indoors and outdoors. It collects temperature and humidity data from [UNNI sensors](https://unni.store/products/wireless-weather-stations-0585) to help make better plant-care decisions over time.

## Run locally

You'll need [uv](https://docs.astral.sh/uv/), Python 3.14 or newer, Node.js, and Yarn.

**Backend**

```sh
cd backend
uv run fastapi dev
```

The API runs at http://localhost:8000, with interactive docs at http://localhost:8000/docs. Its SQLite database is created at `backend/data/sensor_data.sqlite3` on first use. To populate demo readings, run `uv run python -m backend.seed` from `backend/`.

**Frontend**

```sh
cd frontend
yarn install
yarn dev
```

Vite serves the dashboard at http://localhost:5173. During development, it proxies `/api` requests to the backend on port 8000, so keep both running.

## Docker Compose

From the repository root, create a private backend config file with a strong collector token matching the Pi's uploader:

```sh
cp backend/.env.example backend/.env
chmod 600 backend/.env
# Edit backend/.env and set COLLECTOR_TOKEN to your secret.
docker compose up --build -d
```

The dashboard is at http://localhost:8080; Nginx serves the compiled frontend and proxies `/api/` to the backend. The backend is also available at http://localhost:8000 (including `/docs`). Both published ports bind to **localhost by default**. Compose supplies `DATABASE_PATH=/data/sensor_data.sqlite3` regardless of any local-development value in `backend/.env`, and persists SQLite (including its WAL files) in the `backend_data` named volume. `docker compose down` keeps the data; **`docker compose down -v` deletes it**. Existing data in `backend/data/` is *not* automatically copied into this volume; back up and migrate it before switching if needed.

If the Pi uploads over your LAN, expose the backend on an appropriate host interface by putting `BACKEND_BIND_IP=0.0.0.0` in a separate **repository-root** `.env` file (or specify the host's LAN IP instead), then run `docker compose up -d`. Set `BACKEND_URL=http://<host-lan-ip>:8000` in the Pi uploader config. The root `.env` controls Compose port bindings; `backend/.env` supplies the backend token through Compose's `env_file` (as a container environment variable, visible to Docker administrators). You can similarly set `FRONTEND_BIND_IP=0.0.0.0` to view the dashboard from other devices, and override `BACKEND_PORT` (default 8000) or `FRONTEND_PORT` (default 8080). Exposing either service publicly is unsafe: collector reads and renames are currently unauthenticated, and plain HTTP exposes the upload token to network observers. Restrict access with a firewall and use HTTPS or a VPN beyond a trusted LAN.

```sh
docker compose ps
docker compose logs -f backend frontend
```

Images are built from `backend/Dockerfile` and `frontend/Dockerfile`; the frontend image contains static files and no collector token. Install Docker with the Compose plugin on the deployment host before running these commands.

## Checks

From `backend/`:

```sh
uv run python -m unittest discover -s tests
```

From `frontend/`:

```sh
yarn test
yarn lint
yarn build
```

## In progress

These are planned or under development, **not shipped yet**:


- A CI pipeline
- GCP cloud deployment and continuous delivery (CD)
- AI integration for personalized plant-care advice based on historical data

See the [Pi data-collection README](data-collection/README.md) for receiver and manual uploader setup, and the [backend README](backend/README.md) and [frontend README](frontend/README.md) for their respective services.

## Notes to self

1. The sensors are not going to be sending the requests at exactly the same times, their timings are offset by an arbitrary number of seconds/milliseconds. I guess there should be a "aggregation period" of like 5-10 seconds (because the sensors send out data on ~30 second interval). I'll make a design proper in a bit. Just a thing to consider for now.
