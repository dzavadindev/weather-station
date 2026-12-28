import asyncio
import json
import sqlite3
from hmac import compare_digest
from time import time_ns
from typing import Annotated, Literal
from urllib.parse import urlsplit
from uuid import UUID

import httpx
from fastapi import Depends, FastAPI, Header, HTTPException, Query
from pydantic import BaseModel, ConfigDict, Field, field_validator

from backend.config import ConfigError, load_settings
from backend.database import connect

app = FastAPI()


def collector_settings() -> dict[str, str]:
    try:
        settings = load_settings()
    except ConfigError as exc:
        raise HTTPException(status_code=503, detail="Collector configuration is invalid.") from exc
    if not settings.get("COLLECTOR_TOKEN"):
        raise HTTPException(status_code=503, detail="Collector authentication is not configured.")
    return settings


def require_collector_token(
    settings: Annotated[dict[str, str], Depends(collector_settings)],
    authorization: Annotated[str | None, Header()] = None,
) -> None:
    token = settings["COLLECTOR_TOKEN"]
    if not authorization or not compare_digest(authorization.encode(), f"Bearer {token}".encode()):
        raise HTTPException(
            status_code=401, detail="Invalid collector credentials.",
            headers={"WWW-Authenticate": "Bearer"},
        )


class CollectorDevice(BaseModel):
    model_config = ConfigDict(extra="forbid")

    collector_id: UUID
    uuid: UUID
    channel_code: int = Field(strict=True, ge=0, le=15)
    rolling_id: int = Field(strict=True, ge=0, le=255)
    label: str | None = Field(default=None, strict=True)


class CollectorDeviceDescription(BaseModel):
    model_config = ConfigDict(extra="forbid")

    description: str = Field(strict=True, min_length=1, max_length=100)

    @field_validator("description", mode="before")
    @classmethod
    def trim_description(cls, value):
        return value.strip() if isinstance(value, str) else value


class CollectorDeviceView(BaseModel):
    uuid: UUID
    description: str


class CollectorReadingView(BaseModel):
    uuid: UUID
    temperature: float
    humidity: float
    lowbattery: bool
    timestamp: int


class CollectorDaySummary(BaseModel):
    uuid: UUID
    average_temperature: float
    average_humidity: float
    lowbattery: bool
    latest_timestamp: int


class CollectorReading(BaseModel):
    model_config = ConfigDict(extra="forbid")

    id: int = Field(strict=True, gt=0, le=2**63 - 1)
    device_uuid: UUID
    timestamp_ms: int = Field(strict=True, ge=0, le=2**63 - 1)
    temperature_tenths: int = Field(strict=True, ge=-500, le=700)
    humidity_percent: int = Field(strict=True, ge=0, le=100)
    lowbattery: bool = Field(strict=True)
    raw_flags: int = Field(strict=True, ge=0, le=15)
    payload_hex: str = Field(strict=True, pattern=r"^[0-9A-F]{17}$")


class CollectorBatch(BaseModel):
    model_config = ConfigDict(extra="forbid")

    collector_id: UUID
    readings: list[CollectorReading] = Field(min_length=1, max_length=100)


class SensorRegistration(BaseModel):
    uuid: UUID
    description: str | None = None


class Sensor(BaseModel):
    uuid: UUID
    description: str


class SensorData(BaseModel):
    uuid: UUID
    humidity: float = Field(strict=True, ge=0, le=1, allow_inf_nan=False)
    temperature: float = Field(strict=True, allow_inf_nan=False)
    battery: float = Field(strict=True, ge=0, le=1, allow_inf_nan=False)
    timestamp: int = Field(strict=True, ge=0)


class SensorDaySummary(BaseModel):
    uuid: UUID
    average_humidity: float
    average_temperature: float
    battery: float
    latest_timestamp: int


@app.get("/api/health")
def health():
    return {"status": "ok"}


@app.post("/api/sensor/register", status_code=201, response_model=Sensor, dependencies=[Depends(require_collector_token)])
def register_sensor(sensor: SensorRegistration):
    with connect() as connection:
        connection.execute("BEGIN IMMEDIATE")
        if connection.execute("SELECT 1 FROM sensors WHERE uuid = ?", (str(sensor.uuid),)).fetchone():
            raise HTTPException(status_code=409, detail="Sensor UUID is already registered.")
        description = sensor.description
        if description is None:
            count = connection.execute("SELECT COUNT(*) FROM sensors").fetchone()[0]
            description = f"Sensor {count + 1}"
        connection.execute(
            "INSERT INTO sensors (uuid, description) VALUES (?, ?)",
            (str(sensor.uuid), description),
        )
    return {"uuid": sensor.uuid, "description": description}


@app.get("/api/sensor/", response_model=list[Sensor])
def list_sensors():
    with connect() as connection:
        rows = connection.execute("SELECT uuid, description FROM sensors ORDER BY rowid").fetchall()
    return [dict(row) for row in rows]


@app.post("/api/sensor/data", status_code=201, dependencies=[Depends(require_collector_token)])
def create_sensor_data(records: list[SensorData]):
    with connect() as connection:
        uuids = {str(record.uuid) for record in records}
        if uuids:
            placeholders = ", ".join("?" for _ in uuids)
            registered = {
                row["uuid"] for row in connection.execute(
                    f"SELECT uuid FROM sensors WHERE uuid IN ({placeholders})", tuple(uuids)
                )
            }
            if uuids - registered:
                raise HTTPException(status_code=400, detail="All sensor UUIDs must be registered.")
        try:
            connection.executemany(
                "INSERT INTO sensor_data (uuid, humidity, temperature, battery, timestamp) "
                "VALUES (?, ?, ?, ?, ?)",
                [(str(record.uuid), record.humidity, record.temperature, record.battery, record.timestamp)
                 for record in records],
            )
        except sqlite3.IntegrityError as exc:
            raise HTTPException(status_code=400, detail="All sensor UUIDs must be registered.") from exc
    return {"inserted": len(records)}


@app.post("/api/collector/devices", dependencies=[Depends(require_collector_token)])
def register_collector_device(device: CollectorDevice):
    collector_id, uuid = str(device.collector_id), str(device.uuid)
    with connect() as connection:
        connection.execute("BEGIN IMMEDIATE")
        existing = connection.execute(
            "SELECT collector_id, channel_code, rolling_id, label FROM collector_devices WHERE uuid = ?",
            (uuid,),
        ).fetchone()
        if existing:
            if (existing["collector_id"], existing["channel_code"], existing["rolling_id"]) != (
                collector_id, device.channel_code, device.rolling_id
            ):
                raise HTTPException(status_code=409, detail="Device registration conflicts with existing identity.")
        else:
            label = device.label
            if label is None:
                count = connection.execute("SELECT COUNT(*) FROM collector_devices").fetchone()[0]
                label = f"sensor {count + 1}"
            try:
                connection.execute(
                    "INSERT INTO collector_devices (uuid, collector_id, channel_code, rolling_id, label) "
                    "VALUES (?, ?, ?, ?, ?)",
                    (uuid, collector_id, device.channel_code, device.rolling_id, label),
                )
            except sqlite3.IntegrityError as exc:
                raise HTTPException(status_code=409, detail="Device identity is already registered.") from exc
    return {"uuid": uuid}


@app.get("/api/collector/devices", response_model=list[CollectorDeviceView])
def list_collector_devices():
    with connect() as connection:
        rows = connection.execute(
            "SELECT uuid, COALESCE(label, 'sensor ' || rowid) AS description "
                        "FROM collector_devices ORDER BY rowid"
        ).fetchall()
    return [dict(row) for row in rows]


@app.patch("/api/collector/devices/{uuid}", response_model=CollectorDeviceView)
def rename_collector_device(uuid: UUID, update: CollectorDeviceDescription):
    with connect() as connection:
        cursor = connection.execute(
            "UPDATE collector_devices SET label = ? WHERE uuid = ?",
            (update.description, str(uuid)),
        )
        if cursor.rowcount == 0:
            raise HTTPException(status_code=404, detail="Collector device not found.")
    return {"uuid": uuid, "description": update.description}


@app.post("/api/collector/readings", dependencies=[Depends(require_collector_token)])
def ingest_collector_readings(batch: CollectorBatch):
    collector_id = str(batch.collector_id)
    inserted_payloads = []
    with connect() as connection:
        connection.execute("BEGIN IMMEDIATE")
        for reading in batch.readings:
            values = (
                str(reading.device_uuid), reading.timestamp_ms, reading.temperature_tenths,
                reading.humidity_percent, int(reading.lowbattery), reading.raw_flags, reading.payload_hex,
            )
            existing = connection.execute(
                "SELECT device_uuid, timestamp_ms, temperature_tenths, humidity_percent, "
                "lowbattery, raw_flags, payload_hex FROM collector_readings "
                "WHERE collector_id = ? AND id = ?",
                (collector_id, reading.id),
            ).fetchone()
            if existing:
                if tuple(existing) != values:
                    raise HTTPException(status_code=409, detail="Reading ID conflicts with existing content.")
                continue
            if not connection.execute(
                "SELECT 1 FROM collector_devices WHERE collector_id = ? AND uuid = ?",
                (collector_id, str(reading.device_uuid)),
            ).fetchone():
                raise HTTPException(status_code=400, detail="Device is not registered to this collector.")
            connection.execute(
                "INSERT INTO collector_readings (collector_id, id, device_uuid, timestamp_ms, "
                "temperature_tenths, humidity_percent, lowbattery, raw_flags, payload_hex) "
                "VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?)",
                (collector_id, reading.id, *values),
            )
            inserted_payloads.append(reading.payload_hex)
    for payload in inserted_payloads:
        print(json.dumps({"payload_hex": payload}), flush=True)
    return {"accepted": len(batch.readings), "inserted": len(inserted_payloads)}


@app.get("/api/collector/readings/today", response_model=list[CollectorDaySummary])
def get_collector_today_summaries():
    now = time_ns() // 1_000_000
    with connect() as connection:
        rows = connection.execute("""
            SELECT uuid, average_temperature, average_humidity, lowbattery,
                   timestamp_ms AS latest_timestamp
            FROM (
                SELECT device_uuid AS uuid, lowbattery, timestamp_ms,
                       AVG(temperature_tenths) OVER (PARTITION BY device_uuid) / 10.0
                           AS average_temperature,
                       AVG(humidity_percent) OVER (PARTITION BY device_uuid) / 100.0
                           AS average_humidity,
                       ROW_NUMBER() OVER (
                           PARTITION BY device_uuid ORDER BY timestamp_ms DESC, id DESC
                       ) AS recency
                FROM collector_readings
                WHERE timestamp_ms >= ? AND timestamp_ms <= ?
            )
            WHERE recency = 1
            ORDER BY uuid
        """, (now - 86_400_000, now)).fetchall()
    return [dict(row) for row in rows]


@app.get("/api/collector/readings", response_model=list[CollectorReadingView])
def get_collector_readings(period: Literal["day", "week", "month", "all"] = "all"):
    query = (
        "SELECT device_uuid AS uuid, temperature_tenths / 10.0 AS temperature, "
        "humidity_percent / 100.0 AS humidity, lowbattery, timestamp_ms AS timestamp "
        "FROM collector_readings"
    )
    parameters = ()
    if period != "all":
        now = time_ns() // 1_000_000
        duration = {"day": 1, "week": 7, "month": 30}[period] * 86_400_000
        query += " WHERE timestamp_ms >= ? AND timestamp_ms <= ?"
        parameters = (now - duration, now)
    query += " ORDER BY timestamp_ms, id, collector_id"
    with connect() as connection:
        rows = connection.execute(query, parameters).fetchall()
    return [dict(row) for row in rows]


@app.get("/api/sensor/data/today", response_model=list[SensorDaySummary])
def get_today_summaries():
    now = time_ns() // 1_000_000
    with connect() as connection:
        rows = connection.execute("""
            SELECT uuid, average_humidity, average_temperature, battery, timestamp AS latest_timestamp
            FROM (
                SELECT uuid, battery, timestamp,
                       AVG(humidity) OVER (PARTITION BY uuid) AS average_humidity,
                       AVG(temperature) OVER (PARTITION BY uuid) AS average_temperature,
                       ROW_NUMBER() OVER (PARTITION BY uuid ORDER BY timestamp DESC, id DESC) AS recency
                FROM sensor_data
                WHERE timestamp >= ? AND timestamp <= ?
            )
            WHERE recency = 1
            ORDER BY uuid
        """, (now - 86_400_000, now)).fetchall()
    return [dict(row) for row in rows]


@app.get("/api/sensor/data", response_model=list[SensorData])
def get_sensor_data(
    device: Annotated[list[UUID] | None, Query()] = None,
    period: Literal["day", "week", "month", "all"] | None = None,
    from_: Annotated[int | None, Query(alias="from", ge=0)] = None,
    to: Annotated[int | None, Query(ge=0)] = None,
):
    if period is not None and (from_ is not None or to is not None):
        raise HTTPException(status_code=422, detail="period cannot be combined with from or to.")
    if from_ is not None and to is not None and from_ > to:
        raise HTTPException(status_code=422, detail="from must be less than or equal to to.")
    conditions = []
    parameters = []
    if device is not None:
        uuids = [str(uuid) for uuid in device]
        conditions.append(f"uuid IN ({', '.join('?' for _ in uuids)})")
        parameters.extend(uuids)
    if period is not None and period != "all":
        duration = {"day": 1, "week": 7, "month": 30}[period] * 86_400_000
        now = time_ns() // 1_000_000
        conditions.append("timestamp >= ? AND timestamp <= ?")
        parameters.extend((now - duration, now))
    if from_ is not None:
        conditions.append("timestamp >= ?")
        parameters.append(from_)
    if to is not None:
        conditions.append("timestamp < ?")
        parameters.append(to)

    query = "SELECT uuid, humidity, temperature, battery, timestamp FROM sensor_data"
    if conditions:
        query += " WHERE " + " AND ".join(conditions)
    query += " ORDER BY timestamp, id"
    with connect() as connection:
        rows = connection.execute(query, parameters).fetchall()
    return [dict(row) for row in rows]


class UploadResult(BaseModel):
    model_config = ConfigDict(extra="forbid")
    uploaded: int = Field(strict=True, ge=0, description="Readings acknowledged and removed from the Pi queue.")


class UploadFailure(UploadResult):
    error: Literal["upload_timeout", "backend_error", "storage_error"]


@app.post("/api/collector/upload", response_model=UploadResult)
async def trigger_upload(
    settings: Annotated[dict[str, str], Depends(collector_settings)],
    timeout_seconds: Annotated[int, Query(ge=1, le=3660)] = 135,
):
    """Ask the Pi to drain its queue and wait for the confirmed upload count."""
    rpi_url = settings.get("RPI_URL", "")
    token = settings["COLLECTOR_TOKEN"]
    try:
        url = urlsplit(rpi_url)
        port = url.port
        if (
            url.scheme not in {"http", "https"} or not url.hostname or url.username is not None
            or port == 0 or any(char.isspace() for char in rpi_url) or any(char in rpi_url for char in "?#")
            or not all(33 <= ord(char) <= 126 for char in token)
        ):
            raise ValueError
    except ValueError:
        raise HTTPException(503, "Configure an HTTP(S) RPI_URL and a valid collector token.") from None

    try:
        async with asyncio.timeout(timeout_seconds), httpx.AsyncClient(
            timeout=httpx.Timeout(timeout_seconds, connect=min(10, timeout_seconds)),
            follow_redirects=False,
            trust_env=False,
        ) as client:
            response = await client.post(
                f"{rpi_url.rstrip('/')}/upload", headers={"Authorization": f"Bearer {token}"},
            )
    except (TimeoutError, httpx.TimeoutException) as exc:
        raise HTTPException(504, "The Pi did not respond in time; upload progress is unknown.") from exc
    except httpx.InvalidURL as exc:
        raise HTTPException(503, "RPI_URL is invalid.") from exc
    except httpx.RequestError as exc:
        raise HTTPException(502, "Could not reach the Pi uploader; upload progress is unknown.") from exc

    if response.status_code == 409:
        raise HTTPException(409, "An upload is already running on the Pi.")
    try:
        if response.status_code == 200:
            return UploadResult.model_validate_json(response.content)
        if response.status_code in {500, 502, 504}:
            failure = UploadFailure.model_validate(response.json()["detail"])
            raise HTTPException(
                504 if response.status_code == 504 else 502, failure.model_dump(),
            )
    except (ValueError, TypeError, KeyError) as exc:
        raise HTTPException(502, "The Pi uploader returned an invalid response.") from exc
    raise HTTPException(502, "The Pi uploader returned an unexpected status.")
