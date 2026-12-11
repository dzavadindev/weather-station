
import sqlite3
from collections.abc import Generator
from contextlib import closing, contextmanager
from pathlib import Path

from backend.config import load_settings

DEFAULT_DATABASE_PATH = Path(__file__).resolve().parents[2] / "data" / "sensor_data.sqlite3"


@contextmanager
def connect() -> Generator[sqlite3.Connection]:
    path = Path(load_settings().get("DATABASE_PATH", DEFAULT_DATABASE_PATH))
    path.parent.mkdir(parents=True, exist_ok=True)
    with closing(sqlite3.connect(path, timeout=10)) as connection:
        connection.row_factory = sqlite3.Row
        connection.execute("PRAGMA foreign_keys = ON")
        with connection:
            connection.execute("""
                CREATE TABLE IF NOT EXISTS sensors (
                    uuid TEXT PRIMARY KEY,
                    description TEXT NOT NULl
                )
            """)
            connection.execute("""
                CREATE TABLE IF NOT EXISTS sensor_data (
                    id INTEGER PRIMARY KEY,
                    uuid TEXT NOT NULL REFERENCES sensors(uuid),
                    humidity REAL NOT NULL,
                    temperature REAL NOT NULL,
                    battery REAL NOT NULL,
                    timestamp INTEGER NOT NULL
                )
            """)
            connection.execute(
                "CREATE INDEX IF NOT EXISTS idx_sensor_data_timestamp ON sensor_data (timestamp)"
            )
            connection.execute("""
                CREATE TABLE IF NOT EXISTS collector_devices (
                    uuid TEXT PRIMARY KEY,
                    collector_id TEXT NOT NULL,
                    channel_code INTEGER NOT NULL CHECK (channel_code BETWEEN 0 AND 15),
                    rolling_id INTEGER NOT NULL CHECK (rolling_id BETWEEN 0 AND 255),
                    label TEXT,
                    UNIQUE (collector_id, channel_code, rolling_id),
                    UNIQUE (collector_id, uuid)
                )
            """)
            connection.execute("""
                CREATE TABLE IF NOT EXISTS collector_readings (
                    collector_id TEXT NOT NULL,
                    id INTEGER NOT NULL CHECK (id > 0),
                    device_uuid TEXT NOT NULL,
                    timestamp_ms INTEGER NOT NULL CHECK (timestamp_ms >= 0),
                    temperature_tenths INTEGER NOT NULL CHECK (temperature_tenths BETWEEN -500 AND 700),
                    humidity_percent INTEGER NOT NULL CHECK (humidity_percent BETWEEN 0 AND 100),
                    lowbattery INTEGER NOT NULL CHECK (lowbattery IN (0, 1)),
                    raw_flags INTEGER NOT NULL CHECK (raw_flags BETWEEN 0 AND 15),
                    payload_hex TEXT NOT NULL CHECK (length(payload_hex) = 17),
                    PRIMARY KEY (collector_id, id),
                    FOREIGN KEY (collector_id, device_uuid)
                        REFERENCES collector_devices (collector_id, uuid)
                )
            """)
            yield connection
