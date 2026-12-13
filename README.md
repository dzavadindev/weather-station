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

## Publish and deploy container images

[CI](.github/workflows/ci.yml) tests pushes and pull requests for `develop` and `main`. Every push to `main` also builds the backend package and frontend; **ordinary branch pushes do not publish images**. To release, merge your changes into `main`, then tag the resulting commit and push the tag:

```sh
git switch main
git pull --ff-only
git tag -a v1.2.0 -m "Release v1.2.0"
git push origin v1.2.0
```

A pushed `vX.Y.Z` tag triggers another test/build run, then publishes **both** Dockerfiles to GitHub Container Registry (GHCR) with the workflow's `GITHUB_TOKEN`, only if the tagged commit is on `main`. For example:

- `ghcr.io/dzavadindev/weather-station-backend:v1.2.0`
- `ghcr.io/dzavadindev/weather-station-frontend:v1.2.0`

Each image also receives `sha-<full commit SHA>` and `latest` tags. Check that the release workflow succeeded before deploying both images from the same version. `latest` is mutable and can briefly be mismatched if one of the two pushes fails; prefer the matching version tag from a green run. Version tags themselves can be overwritten by a rerun; pin by digest for strict immutability. The Git tag controls the image version; it does not automatically change versions in `backend/pyproject.toml` or `frontend/package.json`. Forks publish to their own lowercase `ghcr.io/<owner>/<repo>-backend` and `-frontend` paths. The current workflow builds for the GitHub runner's `linux/amd64` architecture; an ARM deployment host would need a multi-platform build.

New GHCR packages may be private. Make **both** packages public in their GitHub package settings for anonymous pulls, or grant the deployment account access and log in on that host with a GitHub personal access token (classic) with `read:packages`. Run `podman login ghcr.io -u YOUR_GITHUB_USERNAME` (or `docker login ...`) and enter the token at the prompt; do not put it in the command line or Compose file. The publish workflow uses `GITHUB_TOKEN` and needs no personal token stored in the repository.

The pull-only [`compose.yaml`](compose.yaml) uses the published images; it has no build context. From the repository root (or a deployment directory containing `compose.yaml` and `backend/.env`):

```sh
cp backend/.env.example backend/.env
chmod 600 backend/.env
# Edit backend/.env and set COLLECTOR_TOKEN to the same secret used by the Pi.
podman compose pull
podman compose up -d
podman compose ps
```

Use `docker compose` instead if deploying with Docker. With Podman, install a compatible Compose provider and check `podman compose config` first. The default image repository is `ghcr.io/dzavadindev/weather-station`, and the default tag is `latest`. For a fork or a versioned deployment, put the following in a separate, repository-root `.env` (ignored by git), using your actual lowercase owner/repo and published version:

```dotenv
IMAGE_REPOSITORY=ghcr.io/dzavadindev/weather-station
IMAGE_TAG=v1.2.0
```

After changing the tag, run `podman compose pull && podman compose up -d` again. The dashboard is at http://localhost:8080; Nginx serves the compiled frontend and proxies `/api/` to the backend. The backend is at http://localhost:8000 (including `/docs`). Both published ports bind to **localhost by default**. Compose sets `DATABASE_PATH=/data/sensor_data.sqlite3` regardless of any local-development value in `backend/.env`, and persists SQLite (including its WAL files) in the `backend_data` named volume. `podman compose down` keeps the data; **`podman compose down -v` deletes it**. Existing data in `backend/data/` is *not* automatically copied into this volume; back up and migrate it before switching if needed.

If the Pi uploads over your LAN, set `BACKEND_BIND_IP` to the host's LAN IP (or `0.0.0.0`) in that same root `.env`, then run `podman compose up -d`. Set `BACKEND_URL=http://<host-lan-ip>:8000` in the Pi uploader config. You can similarly set `FRONTEND_BIND_IP` to let other devices view the dashboard, and override `BACKEND_PORT` (default 8000) or `FRONTEND_PORT` (default 8080); use the chosen backend port in the Pi's URL. The root `.env` controls Compose interpolation; `backend/.env` supplies the collector token through Compose's `env_file` (as a container environment variable, visible to container-engine administrators). Changes to `backend/.env` require recreating the backend container. Exposing either service publicly is unsafe: collector reads and renames are currently unauthenticated, and plain HTTP exposes the upload token to network observers. Restrict access with a firewall and use HTTPS or a VPN beyond a trusted LAN.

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

- GCP cloud deployment and continuous delivery (CD)
- AI integration for personalized plant-care advice based on historical data

See the [Pi data-collection README](data-collection/README.md) for receiver and manual uploader setup, and the [backend README](backend/README.md) and [frontend README](frontend/README.md) for their respective services.

## Notes to self

1. The sensors are not going to be sending the requests at exactly the same times, their timings are offset by an arbitrary number of seconds/milliseconds. I guess there should be a "aggregation period" of like 5-10 seconds (because the sensors send out data on ~30 second interval). I'll make a design proper in a bit. Just a thing to consider for now.
