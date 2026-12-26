"""Access the receiver's SQLite queue without holding transactions across HTTP calls."""

import sqlite3
from contextlib import closing, contextmanager
from pathlib import Path
from uuid import uuid4


@contextmanager
def connect(path: Path, timeout: float):
    with closing(sqlite3.connect(path.as_uri() + "?mode=rw", uri=True, timeout=timeout)) as db:
        db.row_factory = sqlite3.Row
        db.execute("PRAGMA foreign_keys=ON")
        yield db


def prepare_upload(path: Path, timeout: float):
    with connect(path, timeout) as db, db:
        devices = [dict(row) for row in db.execute(
            "SELECT uuid, channel_code, rolling_id, label FROM devices ORDER BY id"
        )]
        db.execute("SELECT 1 FROM readings LIMIT 0")
        db.execute("BEGIN IMMEDIATE")
        db.execute("CREATE TABLE IF NOT EXISTS collector_meta (key TEXT PRIMARY KEY, value TEXT NOT NULL)")
        row = db.execute("SELECT value FROM collector_meta WHERE key='collector_id'").fetchone()
        if row is None:
            collector_id = str(uuid4())
            db.execute("INSERT INTO collector_meta (key, value) VALUES ('collector_id', ?)", (collector_id,))
        else:
            collector_id = row["value"]

        # Match the C uploader's migration for older queues that kept already-acknowledged rows.
        if db.execute("SELECT 1 FROM sqlite_master WHERE type='table' AND name='uploaded_readings'").fetchone():
            db.execute("PRAGMA defer_foreign_keys=ON")
            db.execute("DELETE FROM readings WHERE id IN (SELECT reading_id FROM uploaded_readings)")
            db.execute("DROP TABLE uploaded_readings")
    return collector_id, devices


def pending_batch(path: Path, timeout: float):
    devices = {}
    readings = []
    with connect(path, timeout) as db:
        for row in db.execute("""
            SELECT r.id, r.timestamp_ms, r.temperature_tenths, r.humidity_percent,
                   r.lowbattery, r.raw_flags, r.payload_hex, d.uuid AS device_uuid,
                   d.channel_code, d.rolling_id, d.label
            FROM readings r JOIN devices d ON d.id = r.device_id
            ORDER BY r.id LIMIT 100
        """):
            reading = dict(row)
            uuid = reading["device_uuid"]
            device = {key: reading.pop(key) for key in ("channel_code", "rolling_id", "label")}
            devices[uuid] = {"uuid": uuid, **device}
            reading["lowbattery"] = bool(reading["lowbattery"])
            readings.append(reading)
    return readings, devices


def purge_batch(path: Path, timeout: float, readings: list[dict]):
    with connect(path, timeout) as db, db:
        db.execute("BEGIN IMMEDIATE")
        cursor = db.executemany("""
            DELETE FROM readings WHERE id = :id
              AND device_id = (SELECT id FROM devices WHERE uuid = :device_uuid)
              AND timestamp_ms = :timestamp_ms AND temperature_tenths = :temperature_tenths
              AND humidity_percent = :humidity_percent AND lowbattery = :lowbattery
              AND raw_flags = :raw_flags AND payload_hex = :payload_hex
        """, readings)
        if cursor.rowcount != len(readings):
            raise sqlite3.DatabaseError("An acknowledged reading changed or disappeared before purge")
