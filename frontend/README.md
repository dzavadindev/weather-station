# Weather station dashboard

React + TypeScript dashboard for the sensor readings API.

## Run locally

Start the backend from `backend/` with `uv run fastapi dev` (port 8000), then from `frontend/`:

```sh
yarn install
yarn dev
```

Vite proxies `/api` requests to the backend. For a container deployment, see the [root Compose guide](../README.md#docker-compose): Nginx serves the compiled dashboard and proxies `/api` to the backend service. Run `yarn test` for Vitest + React Testing Library interaction tests, and `yarn build` and `yarn lint` for production and lint checks.

## Update from the Pi

**Update**, next to **The bigger picture.**, sends an unauthenticated `POST /api/collector/upload` to the backend. The frontend doesn't need a token or an environment file. Set `RPI_URL` on the [backend](../backend/README.md#request-an-upload) and keep the same `COLLECTOR_TOKEN` on the backend and Pi. The token authenticates only communication between those services.

Anyone who can reach the backend trigger route, directly or through the dashboard, can request an upload. Keep the route on a trusted network or restrict access at a proxy if needed.

After a successful upload, the dashboard shows **No updates** or **Fetched N records** and reloads its readings. Scheduled uploads are unchanged.

## Code organization

- `src/consts.ts` defines reading types, metrics, time ranges, plot dimensions, and sensor color theme references.
- `src/api.ts` fetches collector readings by period, last-24-hour summaries, registered devices, and saves renamed devices; `src/useReadings.ts` manages loading, errors, cancellation, and period changes. No query library is needed for these requests yet.
- `src/components/` contains the overview, section headings, chart and its tabs/legend, and selected readings. The chart keeps its SVG renderer to support the existing draggable and keyboard-accessible date marker without introducing a plotting dependency.
- `src/index.scss` defines the theme with CSS custom properties; `src/styles/` groups dashboard SCSS by section. Edit colors there rather than in components.

The overview has a single-choice sensor selector above its cards, showing the selected sensor's average temperature and humidity over the rolling last 24 hours and its latest low-battery status (or an empty state if it has no recent readings). Rename the selected device there; names are saved by UUID on the backend, including for devices without readings. This selection is independent of the chart's legend. The graph can show a day, week, month, or all available history. Click or drag the chart to select a reading; arrow keys, Home, and End also move the selection when the chart is focused. All sensors start selected. Select any sensors in the legend to focus their lines and control the readings below the chart; with none selected, lines are dimmed and no per-sensor readings are shown.

The dashboard groups readings by their `uuid` and uses names from `GET /api/collector/devices`. New collector devices without a label default to `sensor N`; renaming uses `PATCH /api/collector/devices/{uuid}`. The backend calculates rolling 24-hour, 7-day, and 30-day windows for `GET /api/collector/readings?period=day|week|month`; `period=all` returns all history. The collector provides a low-battery flag, not a battery percentage; the dashboard shows status and charts only temperature and humidity. The collector GET and rename routes currently have no authentication; restrict access to the backend at the network or proxy boundary. Production deployments must route `/api` to the backend as well; Vite's proxy is development-only, while the provided Docker image uses Nginx.
