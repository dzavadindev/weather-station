# Weather station dashboard

React dashboard for viewing readings from registered collector devices.

## What you can do

- Select a device to see its average temperature and humidity over the last 24 hours, plus its latest battery status. Use **Rename** to give it a useful name, even before it has readings.
- Switch between temperature and humidity charts, and choose the past 24 hours, 7 days, 30 days, or all history. Toggle devices in the chart legend to compare them.
- Click or drag on the chart to inspect readings; use Left/Right or Home/End to navigate while the chart is focused.

## Run locally

Requires Node.js and Yarn; the backend needs Python 3.14+ and `uv`. From the repository root, start the backend in one terminal:

```sh
cd backend
uv run fastapi dev
```

In another terminal:

```sh
cd frontend
yarn install
yarn dev
```

Open the URL printed by `yarn dev`. The dashboard displays **collector** data, not legacy seed data: register devices and upload readings as described in `../data-collection/README.md` and `../backend/README.md`. During development, Vite forwards `/api` requests to `localhost:8000`.

From `frontend/`, run `yarn test`, `yarn lint`, or `yarn build` as needed. In production, route `/api` to the backend yourself and restrict access: collector readings and renaming are unauthenticated.
