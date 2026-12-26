"""Send the SQLite queue to the backend and count only committed local purges."""

import asyncio
import sqlite3

import httpx
import storage
from config import Settings


class UploadError(Exception):
    def __init__(self, code: str, uploaded: int):
        super().__init__(code)
        self.code = code
        self.uploaded = uploaded


class InvalidAcknowledgement(Exception):
    pass


async def drain_queue(settings: Settings, client: httpx.AsyncClient) -> int:
    loop = asyncio.get_running_loop()
    deadline = loop.time() + settings.timeout_seconds
    uploaded = 0
    registered = set()

    def remaining() -> float:
        seconds = deadline - loop.time()
        if seconds <= 0:
            raise TimeoutError
        return seconds

    async def db_call(operation, *args):
        # Don't cancel a SQLite write mid-commit. Bound its lock wait instead, and
        # await its result before releasing the upload lock or reporting progress.
        task = asyncio.create_task(asyncio.to_thread(operation, settings.database, min(5, remaining()), *args))
        try:
            return await asyncio.shield(task)
        except asyncio.CancelledError:
            await asyncio.gather(task, return_exceptions=True)
            raise

    async def post(endpoint: str, payload: dict) -> dict:
        remaining()
        async with asyncio.timeout_at(deadline):
            response = await client.post(endpoint, json=payload)
            response.raise_for_status()
            if response.status_code != 200:
                raise InvalidAcknowledgement
            data = response.json()
        if not isinstance(data, dict):
            raise InvalidAcknowledgement
        return data

    async def register(device: dict):
        uuid = device["uuid"]
        if uuid not in registered:
            ack = await post("/api/collector/devices", {"collector_id": collector_id, **device})
            if ack != {"uuid": uuid}:
                raise InvalidAcknowledgement
            registered.add(uuid)

    try:
        collector_id, devices = await db_call(storage.prepare_upload)
        for device in devices:
            await register(device)
        while True:
            readings, batch_devices = await db_call(storage.pending_batch)
            remaining()
            if not readings:
                return uploaded
            for device in batch_devices.values():
                await register(device)
            ack = await post("/api/collector/readings", {"collector_id": collector_id, "readings": readings})
            accepted, inserted = ack.get("accepted"), ack.get("inserted")
            if (
                ack.keys() != {"accepted", "inserted"} or type(accepted) is not int
                or type(inserted) is not int or accepted != len(readings) or not 0 <= inserted <= accepted
            ):
                raise InvalidAcknowledgement
            await db_call(storage.purge_batch, readings)
            uploaded += len(readings)
    except (TimeoutError, httpx.TimeoutException) as exc:
        raise UploadError("upload_timeout", uploaded) from exc
    except (httpx.HTTPError, httpx.InvalidURL, ValueError, InvalidAcknowledgement) as exc:
        raise UploadError("backend_error", uploaded) from exc
    except sqlite3.Error as exc:
        code = "upload_timeout" if loop.time() >= deadline else "storage_error"
        raise UploadError(code, uploaded) from exc
