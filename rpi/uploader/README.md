# Pi uploader API

This standalone FastAPI app uploads readings directly from the C receiver's SQLite queue. It does not execute the C uploader or require a schema change. Use Python 3.11 or later.

From `rpi/uploader/`:

```sh
python3 -m venv .venv
.venv/bin/python -m pip install -r requirements.txt
cp .conf.example .conf
chmod 600 .conf
```

Edit `.conf` with the backend's `BACKEND_URL`, the same `COLLECTOR_TOKEN` used by the backend, and the absolute `DATABASE_PATH` of the **existing** receiver database. If you already have a C uploader config, point `UPLOADER_CONFIG` at it instead. The service reads config at startup; restart after changes. Set `UPLOAD_TIMEOUT_SECONDS` in the process environment to override the 120-second drain deadline (1–3600 seconds).

```sh
.venv/bin/python -m uvicorn main:app --host 0.0.0.0 --port 8081 --workers 1
```

Run only one worker and one instance per queue. The receiver can continue writing while uploads run. Do **not** run the old C uploader against the same database while using this API. Restrict port `8081` to the backend host on the LAN. Plain HTTP does not protect the token in transit; use HTTPS or a VPN on untrusted networks.

## `POST /upload`

Requires `Authorization: Bearer <COLLECTOR_TOKEN>` and no request body. It registers devices, uploads batches of up to 100 and keeps checking SQLite until the queue is empty, including rows that arrive while it is running. It never keeps a SQLite transaction open while waiting for the backend. A reading is removed only after the backend acknowledges its full batch and its local row still matches what was sent. Failed batches stay queued and can be retried with the same IDs.

- `200` with `{"uploaded": N}`: count of readings acknowledged and removed, including exact replays the backend already had. An empty queue reports zero.
- `401`: missing or incorrect token; `409`: another upload is running.
- `500`, `502` or `504`: storage failure, backend failure or timeout, respectively. The body includes `{"detail":{"error":"…","uploaded":N}}` for progress confirmed before the failure. If the calling backend times out first or disconnects, the Pi may still be working.

## Scheduled uploads

The existing systemd timer still runs at midnight and noon (Pi local time) and catches up after downtime. Its one-shot service reads the token from the same `.conf` and sends `POST http://127.0.0.1:8081/upload`; it does not run another uploader. If an on-demand upload is already draining the queue, the scheduled request logs that it was skipped and exits successfully.

See [deployment](DEPLOY.md) for systemd and cutover instructions. Run tests with `PYTHONPATH=. .venv/bin/python tests/upload.test.py -v` from this directory.
