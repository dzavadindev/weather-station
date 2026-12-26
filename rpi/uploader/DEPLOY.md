# Switch from the C uploader to the FastAPI service

1. Install the [Pi uploader API](README.md) dependencies. Reuse the existing uploader config and database; keep a secure backup and leave the receiver running.
2. Before starting the new service, stop and disable `weather-station-uploader.timer` and wait for any active `weather-station-uploader.service` invocation to finish. Stop any previous trigger process as well. The C uploader remains available for rollback, but it does not share the API's lock.
3. Adapt [`uploader-trigger.service`](../systemd/uploader-trigger.service) for your installation. The template assumes the existing `weather` service account, a checkout in `/home/weather/weather-station`, `/home/weather/uploader.conf`, and a writable SQLite directory at `/home/weather/data` (where SQLite also keeps its `-wal` and `-shm` files). Check these paths and allow the backend host to reach port `8081` before enabling the unit. Do not expose it to the Internet.

   From `rpi/uploader/`:

   ```sh
   sudo systemctl disable --now weather-station-uploader.timer
   sudo systemctl status weather-station-uploader.service
   sudo install -m 644 ../systemd/uploader-trigger.service /etc/systemd/system/uploader-trigger.service
   sudo systemctl daemon-reload
   sudo systemctl enable --now uploader-trigger.service
   ```

4. Set the backend's `RPI_URL` to the Pi's LAN URL, e.g. `http://pi-lan-host:8081`. Have a trusted client send `POST /api/collector/upload` to the backend with the existing bearer token. Check the returned `uploaded` count and verify the readings in the backend. If the Pi deadline is changed, set the backend request's `timeout_seconds` and any reverse proxy/client timeout longer than the Pi's deadline.
5. If you need scheduled uploads, have the scheduler call the authenticated upload API instead of invoking the C uploader. For rollback, stop the API service first, then re-enable the old timer. The queue and collector ID are shared and need no conversion.
