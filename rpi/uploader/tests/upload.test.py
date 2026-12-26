import asyncio
import json
import os
import sqlite3
import tempfile
import unittest
from contextlib import closing, redirect_stderr, redirect_stdout
from io import StringIO
from pathlib import Path
from unittest.mock import patch

import httpx

from config import Settings
from main import create_app
from scheduled_upload import main as scheduled_upload

TOKEN = "test-token"
AUTH = {"Authorization": f"Bearer {TOKEN}"}
DEVICE = "aaaaaaaa-aaaa-4aaa-aaaa-aaaaaaaaaaaa"
NEW_DEVICE = "bbbbbbbb-bbbb-4bbb-bbbb-bbbbbbbbbbbb"
COLLECTOR = "cccccccc-cccc-4ccc-accc-cccccccccccc"


class UploadTests(unittest.IsolatedAsyncioTestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.db = Path(temp.name) / "receiver.sqlite3"
        with closing(sqlite3.connect(self.db)) as db, db:
            db.executescript("""
                PRAGMA journal_mode=WAL;
                CREATE TABLE devices (id INTEGER PRIMARY KEY, uuid TEXT UNIQUE,
                    channel_code INTEGER, rolling_id INTEGER, label TEXT);
                CREATE TABLE readings (id INTEGER PRIMARY KEY AUTOINCREMENT, device_id INTEGER REFERENCES devices(id),
                    timestamp_ms INTEGER, temperature_tenths INTEGER, humidity_percent INTEGER,
                    lowbattery INTEGER, raw_flags INTEGER, payload_hex TEXT);
                CREATE TABLE collector_meta (key TEXT PRIMARY KEY, value TEXT NOT NULL);
            """)
            db.execute("INSERT INTO devices VALUES(1, ?, 1, 15, NULL)", (DEVICE,))
            db.execute("INSERT INTO collector_meta VALUES('collector_id', ?)", (COLLECTOR,))

    def enqueue(self, count, device_id=1):
        with closing(sqlite3.connect(self.db)) as db, db:
            db.executemany("INSERT INTO readings VALUES(NULL, ?, ?, 220, 80, 0, 0, '0123456789ABCDEF0')",
                           [(device_id, 1700000000000 + i) for i in range(count)])

    def pending_ids(self):
        with closing(sqlite3.connect(self.db)) as db:
            return [row[0] for row in db.execute("SELECT id FROM readings ORDER BY id")]

    async def client_for(self, handler, timeout=120):
        cfg = Settings("http://backend.test", TOKEN, self.db, timeout)
        app = create_app(cfg, transport=httpx.MockTransport(handler))
        await self.enterAsyncContext(app.router.lifespan_context(app))
        return await self.enterAsyncContext(httpx.AsyncClient(
            transport=httpx.ASGITransport(app=app), base_url="http://pi.test",
        ))

    async def test_drains_new_rows_and_registers_new_device_during_upload(self):
        self.enqueue(102)
        batches, devices = [], []

        def backend(request):
            self.assertEqual(request.headers["Authorization"], AUTH["Authorization"])
            payload = json.loads(request.content)
            self.assertEqual(payload["collector_id"], COLLECTOR)
            if request.url.path == "/api/collector/devices":
                devices.append(payload["uuid"])
                return httpx.Response(200, json={"uuid": payload["uuid"]})
            self.assertEqual(request.url.path, "/api/collector/readings")
            readings = payload["readings"]
            batches.append([r["id"] for r in readings])
            for row in readings:
                self.assertIn(row["device_uuid"], devices)
                self.assertIs(row["lowbattery"], False)
            if len(batches) == 1:
                with closing(sqlite3.connect(self.db)) as db, db:
                    db.execute("INSERT INTO devices VALUES(2, ?, 2, 16, 'New')", (NEW_DEVICE,))
                self.enqueue(1, device_id=2)
            return httpx.Response(200, json={"accepted": len(readings), "inserted": 0})

        client = await self.client_for(backend)
        response = await client.post("/upload", headers=AUTH)
        self.assertEqual(response.status_code, 200)
        self.assertEqual(response.json(), {"uploaded": 103})
        self.assertEqual(batches, [list(range(1, 101)), [101, 102, 103]])
        self.assertEqual(devices, [DEVICE, NEW_DEVICE])
        self.assertEqual(self.pending_ids(), [])
        self.assertEqual((await client.post("/upload", headers=AUTH)).json(), {"uploaded": 0})

    async def test_invalid_ack_reports_partial_count_and_leaves_batch_for_retry(self):
        self.enqueue(101)
        reject = True

        def backend(request):
            payload = json.loads(request.content)
            if "readings" not in payload:
                return httpx.Response(200, json={"uuid": payload["uuid"]})
            count = len(payload["readings"])
            if count == 1 and reject:
                return httpx.Response(200, json={"accepted": True, "inserted": 1})
            return httpx.Response(200, json={"accepted": count, "inserted": count})

        client = await self.client_for(backend)
        response = await client.post("/upload", headers=AUTH)
        self.assertEqual(response.status_code, 502)
        self.assertEqual(response.json(), {"detail": {"error": "backend_error", "uploaded": 100}})
        self.assertEqual(self.pending_ids(), [101])
        reject = False
        self.assertEqual((await client.post("/upload", headers=AUTH)).json(), {"uploaded": 1})

    async def test_auth_and_conflict_then_deadline_releases_lock(self):
        self.enqueue(1)
        started = asyncio.Event()
        calls = 0

        async def backend(request):
            nonlocal calls
            calls += 1
            if request.url.path.endswith("/devices"):
                return httpx.Response(200, json={"uuid": DEVICE})
            started.set()
            await asyncio.sleep(10)
            self.fail("The upload deadline should cancel the pending request")

        client = await self.client_for(backend, timeout=1)
        for headers in ({}, {"Authorization": "Bearer wrong"}):
            self.assertEqual((await client.post("/upload", headers=headers)).status_code, 401)
        self.assertEqual(calls, 0)
        first = asyncio.create_task(client.post("/upload", headers=AUTH))
        await asyncio.wait_for(started.wait(), timeout=1)
        self.assertEqual((await client.post("/upload", headers=AUTH)).status_code, 409)
        response = await first
        self.assertEqual(response.status_code, 504)
        self.assertEqual(response.json(), {"detail": {"error": "upload_timeout", "uploaded": 0}})
        self.assertEqual(self.pending_ids(), [1])
        self.assertEqual((await client.post("/upload", headers=AUTH)).status_code, 504)
        self.assertEqual(calls, 4)

    async def test_changed_row_rolls_back_whole_purge(self):
        self.enqueue(2)

        def backend(request):
            if request.url.path.endswith("/devices"):
                return httpx.Response(200, json={"uuid": DEVICE})
            with closing(sqlite3.connect(self.db)) as db, db:
                db.execute("UPDATE readings SET humidity_percent = 50 WHERE id = 2")
            return httpx.Response(200, json={"accepted": 2, "inserted": 2})

        client = await self.client_for(backend)
        response = await client.post("/upload", headers=AUTH)
        self.assertEqual(response.status_code, 500)
        self.assertEqual(response.json(), {"detail": {"error": "storage_error", "uploaded": 0}})
        self.assertEqual(self.pending_ids(), [1, 2])

    async def test_missing_database_is_not_created(self):
        self.db.unlink()
        client = await self.client_for(lambda request: self.fail("No backend calls expected"))
        self.assertEqual((await client.post("/upload", headers=AUTH)).status_code, 500)
        self.assertFalse(self.db.exists())

    async def test_initializes_identity_and_migrates_legacy_acknowledgements(self):
        self.enqueue(2)
        with closing(sqlite3.connect(self.db)) as db, db:
            db.execute("DROP TABLE collector_meta")
            db.execute("CREATE TABLE uploaded_readings (reading_id INTEGER REFERENCES readings(id))")
            db.execute("INSERT INTO uploaded_readings VALUES (1)")

        identities = set()

        def backend(request):
            payload = json.loads(request.content)
            identities.add(payload["collector_id"])
            if "readings" not in payload:
                return httpx.Response(200, json={"uuid": DEVICE})
            self.assertEqual([row["id"] for row in payload["readings"]], [2])
            return httpx.Response(200, json={"accepted": 1, "inserted": 1})

        client = await self.client_for(backend)
        self.assertEqual((await client.post("/upload", headers=AUTH)).json(), {"uploaded": 1})
        self.assertEqual((await client.post("/upload", headers=AUTH)).json(), {"uploaded": 0})
        with closing(sqlite3.connect(self.db)) as db:
            saved = db.execute("SELECT value FROM collector_meta WHERE key='collector_id'").fetchone()[0]
        self.assertEqual(identities, {saved})
        self.assertEqual(self.pending_ids(), [])


class ScheduledUploadTests(unittest.TestCase):
    def setUp(self):
        directory = Path(self.enterContext(tempfile.TemporaryDirectory()))
        config = directory / "uploader.conf"
        config.write_text(
            f"BACKEND_URL=http://backend.test\nCOLLECTOR_TOKEN={TOKEN}\n"
            f"DATABASE_PATH={directory / 'collector.sqlite3'}\n",
            encoding="utf-8",
        )
        self.enterContext(patch.dict(os.environ, {"UPLOADER_CONFIG": str(config)}, clear=True))

    def run_scheduled(self, handler):
        stdout, stderr = StringIO(), StringIO()
        with redirect_stdout(stdout), redirect_stderr(stderr):
            status = scheduled_upload(transport=httpx.MockTransport(handler))
        output = stdout.getvalue() + stderr.getvalue()
        self.assertNotIn(TOKEN, output)
        return status, output

    def test_posts_to_local_api_with_configured_token(self):
        def api(request):
            self.assertEqual(request.method, "POST")
            self.assertEqual(str(request.url), "http://127.0.0.1:8081/upload")
            self.assertEqual(request.headers["Authorization"], AUTH["Authorization"])
            self.assertEqual(request.content, b"")
            return httpx.Response(200, json={"uploaded": 12})

        status, output = self.run_scheduled(api)
        self.assertEqual(status, 0)
        self.assertIn("12 readings uploaded", output)

    def test_in_progress_upload_is_a_successful_skip(self):
        status, output = self.run_scheduled(lambda request: httpx.Response(409))
        self.assertEqual(status, 0)
        self.assertIn("already running", output)

    def test_errors_and_invalid_counts_fail_without_printing_response_bodies(self):
        for response in (
            httpx.Response(401, text=TOKEN),
            httpx.Response(504, text=TOKEN),
            httpx.Response(200, json={"uploaded": True}),
        ):
            with self.subTest(status=response.status_code):
                status, _ = self.run_scheduled(lambda request: response)
                self.assertEqual(status, 1)

    def test_read_timeout_does_not_repeat_the_upload_request(self):
        calls = 0

        def api(request):
            nonlocal calls
            calls += 1
            raise httpx.ReadTimeout("no response", request=request)

        status, _ = self.run_scheduled(api)
        self.assertEqual((status, calls), (1, 1))


if __name__ == "__main__":
    unittest.main()
