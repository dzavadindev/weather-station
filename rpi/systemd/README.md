# Pi systemd deployment

First [build the receiver](../receiver/README.md#build-and-run) and [install the Python uploader](../uploader/README.md#install). Use an unprivileged service account such as `weather`. If replacing an existing deployment, stop its timer, let any upload finish, then stop the existing uploader before starting these units.

## Configure the units

Copy the unit files to `/etc/systemd/system/` from `rpi/systemd/`:

```sh
sudo install -m 644 weather-station-*.service weather-station-uploader.timer /etc/systemd/system/
```

Edit the installed copies to match your paths and account:

| Unit | What to set |
| --- | --- |
| `weather-station-receiver.service` | Set `User` and `Group`, the absolute receiver executable and `--database` path in `ExecStart`, and the SPI/GPIO groups or flags if needed. Create the database directory and give the service account write access. |
| `weather-station-server.service` | Set `User`, `Group`, and `WorkingDirectory` (the uploader directory containing `main.py`). Use the absolute uploader virtualenv Python in `ExecStart` instead of `python3`. Set `UPLOADER_CONFIG` to the absolute `.conf` path and `ReadWritePaths` to the database directory. Keep one worker, and keep port `8081` for the local scheduled client. |
| `weather-station-uploader.service` | Set `User`, `WorkingDirectory`, `UPLOADER_CONFIG`, and the virtualenv Python path as for the API. If you set `UPLOAD_TIMEOUT_SECONDS`, use the same value in both services. |
| `weather-station-uploader.timer` | `OnCalendar` defaults to midnight and noon in the Pi’s local time. Edit it to change the schedule. `Persistent=true` runs a catch-up upload if the Pi missed one or more scheduled runs. |

The `.conf` must be readable by the service account and should be private. Its `DATABASE_PATH` must match the receiver’s `--database` path.

## Enable and verify

```sh
sudo systemctl daemon-reload
sudo systemctl enable --now weather-station-receiver.service weather-station-server.service
sudo systemctl enable --now weather-station-uploader.timer
systemctl list-timers weather-station-uploader.timer
```

To verify an upload immediately, run `sudo systemctl start weather-station-uploader.service` and check `journalctl -u weather-station-uploader.service -n 20` for the result.

After editing a unit, run `sudo systemctl daemon-reload`, then restart the affected service or timer. After editing only `.conf`, restart `weather-station-server.service`; the scheduled client reads the file on each run.
