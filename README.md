# Weather Station

Dashboard and API for temperature and humidity readings from [UNNI sensors](https://unni.store/products/wireless-weather-stations-0585). **Work in progress.**

## Run locally

Requires Python 3.14+, [uv](https://docs.astral.sh/uv/), Node.js, and Yarn. In separate terminals:

```sh
cd backend
uv run fastapi dev
```

```sh
cd frontend
yarn install
yarn dev
```

Dashboard: http://localhost:5173 · API/docs: http://localhost:8000/docs. Vite proxies `/api` during development. To enable **Update**, [configure `RPI_URL` on the backend](frontend/README.md#update-from-the-pi) and the same `COLLECTOR_TOKEN` on the backend and Pi. The frontend does not need any secrets. For demo data, run `uv run python -m backend.seed` from `backend/`.

## Deploy with Compose

The pull-only [`compose.yaml`](compose.yaml) uses GHCR images. Set `COLLECTOR_TOKEN` in `backend/.env` to the same secret used by the Pi, and select a released version in the **repository-root** `.env`:

```sh
cp backend/.env.example backend/.env
chmod 600 backend/.env
# Edit backend/.env and set COLLECTOR_TOKEN.
```

```dotenv
# .env in the repository root
IMAGE_TAG=v1.2.0
```

```sh
podman compose pull
podman compose up -d
```

Use `docker compose` instead if preferred. Private GHCR images require `podman login ghcr.io -u YOUR_GITHUB_USERNAME` (enter a token with `read:packages`); public packages do not. For a fork, set `IMAGE_REPOSITORY=ghcr.io/<owner>/<repo>` in the root `.env`.

Dashboard: http://localhost:8080 · API: http://localhost:8000. Both bind to localhost by default. For Pi uploads, set `BACKEND_BIND_IP` to the host's LAN IP in the root `.env` and point the Pi's `BACKEND_URL` to that IP and port 8000. Set `FRONTEND_BIND_IP` similarly for LAN dashboard access. For on-demand uploads, set `RPI_URL` on the backend container; only the backend and Pi need `COLLECTOR_TOKEN`. Restrict dashboard access: reads, renames, and dashboard-initiated uploads are available to anyone who can reach the backend, directly or through the dashboard proxy. Plain HTTP between services exposes the upload token.

SQLite persists in the Compose `backend_data` volume: `compose down` keeps it, **`compose down -v` deletes it**. Existing `backend/data/` files are not migrated automatically.

## Checks and details

Backend: `cd backend && uv run python -m unittest discover -s tests`. Frontend: `cd frontend && yarn test && yarn lint && yarn build`.

See the [Pi receiver](rpi/receiver/README.md), [Pi uploader API](rpi/uploader/README.md), [backend](backend/README.md), and [frontend](frontend/README.md) READMEs for setup details. Planned work includes GCP deployment, AI plant-care advice, and aggregation that accounts for sensors reporting a few seconds apart.

## In progress

These are planned or under development, not shipped yet:
  - GCP cloud deployment and continuous delivery (CD)
  - AI integration for personalized plant-care advice based on historical data


## Notes to self

The sensors are not going to be sending the requests at exactly the same times, their timings are offset by an arbitrary number of seconds/milliseconds. I guess there should be a "aggregation period" of like 5-10 seconds (because the sensors send out data on ~30 second interval). I'll make a design proper in a bit. Just a thing to consider for now.
