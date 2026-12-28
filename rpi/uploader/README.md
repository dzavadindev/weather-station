# Pi uploader setup

## Install

Requires Python 3.11+. From `rpi/uploader/`:

```sh
python3 -m venv .venv
.venv/bin/python -m pip install -r requirements.txt
cp .conf.example .conf
chmod 600 .conf
```

## Configure

Edit `.conf` using plain `KEY=value` lines without quotes, shell expansion, or inline comments. Replace all example values with your deployment settings:

| Setting | Value |
| --- | --- |
| `BACKEND_URL` | The backend’s base URL as seen from the Pi, e.g. `http://backend-host:8000`. Do not append `/api`. |
| `COLLECTOR_TOKEN` | The same long random secret as the backend’s `COLLECTOR_TOKEN`. Use printable ASCII without spaces. |
| `DATABASE_PATH` | Absolute path to the existing SQLite file written by the receiver. The uploader needs write access to the file and its directory. |

Set `UPLOADER_CONFIG` in the process environment to use an absolute config path instead of `.conf` in the working directory. Set `UPLOAD_TIMEOUT_SECONDS` in the environment, not `.conf`, to change the upload deadline (default `120`, range `1`–`3600`). Keep the backend’s wait and any proxy timeout longer than the Pi’s deadline. Restart the API to apply changes to its file or environment.

## Run

Start the [receiver](../receiver/README.md#build-and-run) first so the queue database exists. From `rpi/uploader/`:

```sh
.venv/bin/python -m uvicorn main:app --host 0.0.0.0 --port 8081 --workers 1
```

On the backend, set `RPI_URL` to a reachable address for this API, such as `http://pi-host:8081`. Restrict port `8081` to the backend and local callers. Use HTTPS or a VPN on untrusted networks. Run one worker and one uploader instance per queue.

To request a test upload locally, run `.venv/bin/python -m scheduled_upload` from a second shell with the same config and environment. It calls the running API on `127.0.0.1:8081`. For unattended operation and scheduling, use the [systemd deployment guide](../systemd/README.md).
