# Frontend setup

## Run locally

Use Node.js 24 and Yarn 4.18.1. Start the [backend](../backend/README.md#run-locally) first. From `frontend/`:

```sh
yarn install --immutable
yarn dev
```

Open `http://localhost:5173`. Vite proxies `/api/` to `http://localhost:8000`. If the backend runs elsewhere, change the target in [`vite.config.ts`](vite.config.ts) and restart Vite. The frontend needs no `.env` file or collector token. To enable **Update**, configure `RPI_URL` and `COLLECTOR_TOKEN` on the [backend](../backend/README.md#configure).

## Build

```sh
yarn build
```

## Run in Docker

Start the [backend container](../backend/README.md#run-in-docker) first. From `frontend/`:

```sh
docker build -t weather-station-frontend .
docker run -d --name frontend --network weather-station \
  -p 127.0.0.1:8080:80 weather-station-frontend
```

Open `http://localhost:8080`. Nginx forwards `/api/` to `backend:8000`, so keep the backend container named `backend` on the same Docker network, or edit [`nginx.conf`](nginx.conf) to match your deployment. Its 150-second proxy read timeout accommodates the backend’s default upload wait; increase it if you increase that wait. Rebuild and recreate the frontend container after changing the Nginx config or dashboard code. To make the dashboard available on a trusted LAN, replace `127.0.0.1` in the port mapping with the host’s LAN IP.
