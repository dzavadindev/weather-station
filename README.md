# Weather Station

Weather Station is a self-hosted dashboard for temperature and humidity readings from compatible Oregon Scientific v3 wireless sensors. A Raspberry Pi with a CC1101 radio collects the readings; a separate server stores them and serves the dashboard.

## Table of contents

- [Features](#features)
- [Architecture and design](#architecture-and-design)
- [Installation](#installation)

## Features

- **See how each sensor is doing.** View its average temperature and humidity over the last 24 hours, its latest reading time, and whether it reports a low battery. Give sensors recognizable names like “Living room” or “Balcony.”
- **Explore the history.** Switch between temperature and humidity, choose a day, week, month, or all available history, and select which sensors to compare. Click, drag, or use the keyboard to inspect readings at a point in time.
- **Bring the dashboard up to date.** The Pi can upload on a schedule (midnight and noon by default). For an immediate refresh, click **Update**. The dashboard reports how many readings it fetched or tells you there were no updates.

## Architecture and design

```text
Wireless sensors → CC1101 → Pi receiver → Pi SQLite queue
                                              ↓
Browser ← React dashboard ← FastAPI backend ← Pi uploader
                                  ↓
            Pi uploader ← requests an upload 
```

The C receiver handles the radio and writes readings locally, so collection can continue while the backend is offline. The Pi’s Python uploader sends readings in batches and removes them from the queue only after the backend acknowledges them. The backend recognizes exact retries, so retrying a batch does not add duplicate readings. Both scheduled and on-demand uploads use the same uploader, with only one run at a time.

The backend uses SQLite for stored history. The React dashboard talks only to the backend; it never receives the shared token used between the backend and Pi. Dashboard reads, sensor renames, and requests to start an upload have no user authentication, so deploy them on a trusted network or behind access control.

## Installation

Use the component guides for prerequisites, configuration, and deployment. Start with the backend and dashboard to bring up the UI; add the Pi receiver and uploader for live readings.

| Component | Setup guide |
| --- | --- |
| Backend API and database | [Backend](backend/README.md) |
| Web dashboard | [Frontend](frontend/README.md) |
| Pi radio wiring and collection | [Receiver](rpi/receiver/README.md) |
| Pi uploads | [Uploader](rpi/uploader/README.md) |
| Pi services and upload schedule | [systemd deployment](rpi/systemd/README.md) |
