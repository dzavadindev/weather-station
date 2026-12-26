import json
import os
import tempfile
import unittest
from contextlib import redirect_stdout
from io import StringIO
from pathlib import Path
from unittest.mock import patch

from fastapi.testclient import TestClient

from backend.database import connect
from backend.main import app

COLLECTOR = "aaaaaaaa-aaaa-4aaa-aaaa-aaaaaaaaaaaa"
OTHER_COLLECTOR = "bbbbbbbb-bbbb-4bbb-bbbb-bbbbbbbbbbbb"
DEVICE = "cccccccc-cccc-4ccc-accc-cccccccccccc"
OTHER_DEVICE = "dddddddd-dddd-4ddd-addd-dddddddddddd"
TOKEN = "collector-test-secret"


class CollectorIngestTests(unittest.TestCase):
    def setUp(self):
        directory = tempfile.TemporaryDirectory()
        self.addCleanup(directory.cleanup)
        env_file = Path(directory.name) / ".env"
        env_file.touch()
        database_env = patch.dict(os.environ, {
            "BACKEND_ENV_FILE": str(env_file),
            "DATABASE_PATH": str(Path(directory.name) / "sensor.sqlite3"),
            "COLLECTOR_TOKEN": TOKEN,
        })
        database_env.start()
        self.addCleanup(database_env.stop)
        self.client = TestClient(app)
        self.addCleanup(self.client.close)
        self.auth = {"Authorization": f"Bearer {TOKEN}"}

    def device(self, **changes):
        return {
            "collector_id": COLLECTOR, "uuid": DEVICE,
            "channel_code": 0, "rolling_id": 255, "label": "Outdoor",
            **changes,
        }

    def reading(self, **changes):
        return {
            "id": 1, "device_uuid": DEVICE, "timestamp_ms": 0,
            "temperature_tenths": -500, "humidity_percent": 100,
            "lowbattery": False, "raw_flags": 15, "payload_hex": "0123456789ABCDEF0",
            **changes,
        }

    def batch(self, *readings, collector_id=COLLECTOR):
        return {"collector_id": collector_id, "readings": list(readings)}

    def post(self, path, body, headers=None):
        return self.client.post(path, json=body, headers=self.auth if headers is None else headers)

    def rows(self, table):
        with connect() as connection:
            return [dict(row) for row in connection.execute(f"SELECT * FROM {table}")]

    def test_authentication_on_all_data_provision_posts(self):
        requests = (
            ("/api/collector/devices", self.device()),
            ("/api/collector/readings", self.batch(self.reading())),
            ("/api/sensor/register", {"uuid": DEVICE}),
            ("/api/sensor/data", []),
        )
        for path, body in requests:
            with self.subTest(path=path):
                for headers in ({}, {"Authorization": "Bearer wrong"},
                                {"Authorization": TOKEN}, {"Authorization": "Basic " + TOKEN},
                                {"Authorization": "Bearer " + TOKEN + " extra"}):
                    response = self.post(path, body, headers=headers)
                    self.assertEqual(response.status_code, 401)
                    self.assertEqual(response.headers["www-authenticate"], "Bearer")
                with patch.dict(os.environ, {"COLLECTOR_TOKEN": ""}):
                    self.assertEqual(self.post(path, body).status_code, 503)
                with patch.dict(os.environ, {"COLLECTOR_TOKEN": ""}):
                    with patch.dict(os.environ):
                        del os.environ["COLLECTOR_TOKEN"]
                        self.assertEqual(self.post(path, body).status_code, 503)
        self.assertEqual(self.rows("collector_devices"), [])
        self.assertEqual(self.rows("collector_readings"), [])
        self.assertEqual(self.rows("sensors"), [])
        self.assertEqual(self.client.get("/api/sensor/").status_code, 200)
        self.assertEqual(self.client.get("/api/sensor/data").json(), [])

    def test_device_registration_idempotency_and_conflicting_identities(self):
        response = self.post("/api/collector/devices", self.device())
        self.assertEqual(response.status_code, 200)
        self.assertEqual(response.json(), {"uuid": DEVICE})
        self.assertEqual(self.post("/api/collector/devices", self.device()).json(), {"uuid": DEVICE})
        # Label is metadata, not part of the radio/UUID mapping; a retry leaves it unchanged.
        self.assertEqual(self.post("/api/collector/devices", self.device(label="New name")).status_code, 200)
        for changed in (
            {"collector_id": OTHER_COLLECTOR}, {"channel_code": 1}, {"rolling_id": 0},
            {"uuid": OTHER_DEVICE},
        ):
            with self.subTest(changed=changed):
                self.assertEqual(self.post("/api/collector/devices", self.device(**changed)).status_code, 409)
        self.assertEqual(self.rows("collector_devices"), [{
            "uuid": DEVICE, "collector_id": COLLECTOR, "channel_code": 0,
            "rolling_id": 255, "label": "Outdoor",
        }])

    def test_device_validation(self):
        for change in (
            {"collector_id": "invalid"}, {"uuid": "invalid"},
            {"channel_code": -1}, {"channel_code": 16}, {"channel_code": True},
            {"rolling_id": -1}, {"rolling_id": 256}, {"rolling_id": 1.0},
            {"label": 1}, {"unexpected": 1},
        ):
            with self.subTest(change=change):
                self.assertEqual(self.post("/api/collector/devices", self.device(**change)).status_code, 422)
        self.assertEqual(self.post("/api/collector/devices", self.device(label=None)).status_code, 200)
        self.assertEqual(self.rows("collector_devices")[0]["label"], "sensor 1")

    def test_reading_validation_and_batch_limits(self):
        self.post("/api/collector/devices", self.device())
        for change in (
            {"id": 0}, {"id": True}, {"id": 2**63},
            {"device_uuid": "invalid"}, {"timestamp_ms": -1}, {"timestamp_ms": 2**63},
            {"temperature_tenths": -501}, {"temperature_tenths": 701},
            {"temperature_tenths": 1.5}, {"humidity_percent": -1},
            {"humidity_percent": 101}, {"lowbattery": 0},
            {"raw_flags": -1}, {"raw_flags": 16},
            {"payload_hex": "0123456789abcdef0"}, {"payload_hex": "0123"},
            {"payload_hex": "0123456789ABCDEFG"}, {"extra": 1},
        ):
            with self.subTest(change=change):
                self.assertEqual(self.post("/api/collector/readings", self.batch(self.reading(**change))).status_code, 422)
        for invalid_batch in (self.batch(), self.batch(*[self.reading(id=i) for i in range(1, 102)]),
                              {**self.batch(self.reading()), "extra": 1},
                              self.batch(self.reading(), collector_id="invalid")):
            self.assertEqual(self.post("/api/collector/readings", invalid_batch).status_code, 422)
        self.assertEqual(self.rows("collector_readings"), [])

    def test_readings_retry_logging_and_legacy_gets_unchanged(self):
        self.post("/api/collector/devices", self.device())
        first = self.reading()
        second = self.reading(id=2, temperature_tenths=700, lowbattery=True,
                              payload_hex="AAAAAAAAAAAAAAAAA")
        output = StringIO()
        with redirect_stdout(output):
            response = self.post("/api/collector/readings", self.batch(first, second, first))
            retry = self.post("/api/collector/readings", self.batch(first, second))
        self.assertEqual(response.status_code, 200)
        self.assertEqual(response.json(), {"accepted": 3, "inserted": 2})
        self.assertEqual(retry.json(), {"accepted": 2, "inserted": 0})
        self.assertEqual([json.loads(line) for line in output.getvalue().splitlines()], [
            {"payload_hex": first["payload_hex"]}, {"payload_hex": second["payload_hex"]},
        ])
        self.assertEqual(len(self.rows("collector_readings")), 2)
        self.assertEqual(self.rows("collector_readings")[1]["lowbattery"], 1)
        self.assertEqual(self.client.get("/api/sensor/").json(), [])
        self.assertEqual(self.client.get("/api/sensor/data").json(), [])
        self.assertEqual(self.client.get("/api/sensor/data/today").json(), [])

    def test_conflict_rolls_back_whole_batch(self):
        self.post("/api/collector/devices", self.device())
        self.post("/api/collector/readings", self.batch(self.reading()))
        original = self.rows("collector_readings")
        output = StringIO()
        with redirect_stdout(output):
            response = self.post("/api/collector/readings", self.batch(
                self.reading(id=2), self.reading(timestamp_ms=1),
            ))
            within_batch = self.post("/api/collector/readings", self.batch(
                self.reading(id=3), self.reading(id=3, raw_flags=1),
            ))
        self.assertEqual(response.status_code, 409)
        self.assertEqual(within_batch.status_code, 409)
        self.assertEqual(self.rows("collector_readings"), original)
        self.assertEqual(output.getvalue(), "")

    def test_unknown_and_foreign_devices_roll_back_whole_batch(self):
        self.post("/api/collector/devices", self.device())
        self.post("/api/collector/devices", self.device(
            collector_id=OTHER_COLLECTOR, uuid=OTHER_DEVICE, channel_code=1,
        ))
        for collector_id, device_uuid in ((COLLECTOR, OTHER_DEVICE),
                                          (OTHER_COLLECTOR, DEVICE),
                                          (COLLECTOR, "eeeeeeee-eeee-4eee-aeee-eeeeeeeeeeee")):
            with self.subTest(collector_id=collector_id, device_uuid=device_uuid):
                output = StringIO()
                with redirect_stdout(output):
                    response = self.post("/api/collector/readings", self.batch(
                        self.reading(id=10, device_uuid=DEVICE if collector_id == COLLECTOR else OTHER_DEVICE),
                        self.reading(id=11, device_uuid=device_uuid),
                        collector_id=collector_id,
                    ))
                self.assertEqual(response.status_code, 400)
                self.assertEqual(self.rows("collector_readings"), [])
                self.assertEqual(output.getvalue(), "")
        self.assertEqual(self.post("/api/collector/readings", self.batch(
            self.reading(device_uuid=OTHER_DEVICE), collector_id=OTHER_COLLECTOR,
        )).json(), {"accepted": 1, "inserted": 1})

    def test_collector_device_listing_defaults_and_rename(self):
        self.assertEqual(self.client.get("/api/collector/devices").json(), [])
        first = self.device(label=None)
        second = self.device(collector_id=OTHER_COLLECTOR, uuid=OTHER_DEVICE,
                             channel_code=1)
        del second["label"]
        self.assertEqual(self.post("/api/collector/devices", first).status_code, 200)
        self.assertEqual(self.post("/api/collector/devices", first).status_code, 200)
        self.assertEqual(self.post("/api/collector/devices", second).status_code, 200)
        self.assertEqual(self.client.get("/api/collector/devices").json(), [
            {"uuid": DEVICE, "description": "sensor 1"},
            {"uuid": OTHER_DEVICE, "description": "sensor 2"},
        ])
        response = self.client.patch(f"/api/collector/devices/{DEVICE}",
                                     json={"description": "  Living room  "})
        self.assertEqual(response.status_code, 200)
        self.assertEqual(response.json(), {"uuid": DEVICE, "description": "Living room"})
        self.assertEqual(self.post("/api/collector/devices", first).status_code, 200)
        self.assertEqual(self.post("/api/collector/devices", self.device(label="Reset")).status_code, 200)
        self.assertEqual(self.client.get("/api/collector/devices").json(), [
            {"uuid": DEVICE, "description": "Living room"},
            {"uuid": OTHER_DEVICE, "description": "sensor 2"},
        ])
        self.assertEqual(self.rows("collector_devices")[0]["label"], "Living room")
        self.assertEqual(self.client.get("/api/collector/readings").json(), [])
        self.assertEqual(self.client.get("/api/collector/readings/today").json(), [])

    def test_existing_unlabeled_device_can_be_listed_and_renamed(self):
        self.post("/api/collector/devices", self.device())
        with connect() as connection:
            connection.execute("UPDATE collector_devices SET label = NULL WHERE uuid = ?", (DEVICE,))
        self.assertEqual(self.client.get("/api/collector/devices").json(), [
            {"uuid": DEVICE, "description": "sensor 1"},
        ])
        self.assertEqual(self.client.patch(f"/api/collector/devices/{DEVICE}",
                                           json={"description": "Patio"}).json(),
                         {"uuid": DEVICE, "description": "Patio"})
        self.assertEqual(self.rows("collector_devices")[0]["label"], "Patio")

    def test_collector_rename_validation_and_missing_device(self):
        self.post("/api/collector/devices", self.device())
        for body in ({}, {"description": None}, {"description": 42},
                     {"description": "  "}, {"description": "x" * 101},
                     {"description": "valid", "extra": True}):
            with self.subTest(body=body):
                self.assertEqual(self.client.patch(f"/api/collector/devices/{DEVICE}",
                                                   json=body).status_code, 422)
        self.assertEqual(self.client.patch("/api/collector/devices/not-a-uuid",
                                           json={"description": "Name"}).status_code, 422)
        self.assertEqual(self.client.patch(f"/api/collector/devices/{OTHER_DEVICE}",
                                           json={"description": "Name"}).status_code, 404)
        self.assertEqual(self.rows("collector_devices")[0]["label"], "Outdoor")
        self.assertEqual(self.client.patch(f"/api/collector/devices/{DEVICE}",
                                           json={"description": "  " + "x" * 100 + "  "}).status_code, 200)

    def test_collector_readings_periods_and_today_summary(self):
        now = 1_800_000_000_000
        day = 86_400_000
        self.post("/api/collector/devices", self.device())
        self.post("/api/collector/devices", self.device(
            collector_id=OTHER_COLLECTOR, uuid=OTHER_DEVICE, channel_code=1,
        ))
        def upload(id, timestamp, temperature, humidity, lowbattery=False,
                   device_uuid=DEVICE, collector_id=COLLECTOR):
            response = self.post("/api/collector/readings", self.batch(self.reading(
                id=id, timestamp_ms=timestamp, temperature_tenths=temperature,
                humidity_percent=humidity, lowbattery=lowbattery,
                device_uuid=device_uuid,
            ), collector_id=collector_id))
            self.assertEqual(response.status_code, 200)

        with patch("backend.main.time_ns", return_value=now * 1_000_000):
            upload(1, now - 31 * day, -100, 25)
            upload(2, now - 30 * day, 100, 50)
            upload(3, now - 7 * day, 150, 60)
            upload(4, now - day, 200, 80, True)
            upload(5, now, 300, 40, False)
            upload(6, now, 400, 20, True)
            upload(7, now + 1, 700, 100, True)
            upload(1, now - day, -50, 20, True, OTHER_DEVICE, OTHER_COLLECTOR)
            all_readings = self.client.get("/api/collector/readings?period=all")
            self.assertEqual(all_readings.status_code, 200)
            self.assertEqual(all_readings.json(), [
                {"uuid": DEVICE, "temperature": -10.0, "humidity": 0.25,
                 "lowbattery": False, "timestamp": now - 31 * day},
                {"uuid": DEVICE, "temperature": 10.0, "humidity": 0.5,
                 "lowbattery": False, "timestamp": now - 30 * day},
                {"uuid": DEVICE, "temperature": 15.0, "humidity": 0.6,
                 "lowbattery": False, "timestamp": now - 7 * day},
                {"uuid": OTHER_DEVICE, "temperature": -5.0, "humidity": 0.2,
                 "lowbattery": True, "timestamp": now - day},
                {"uuid": DEVICE, "temperature": 20.0, "humidity": 0.8,
                 "lowbattery": True, "timestamp": now - day},
                {"uuid": DEVICE, "temperature": 30.0, "humidity": 0.4,
                 "lowbattery": False, "timestamp": now},
                {"uuid": DEVICE, "temperature": 40.0, "humidity": 0.2,
                 "lowbattery": True, "timestamp": now},
                {"uuid": DEVICE, "temperature": 70.0, "humidity": 1.0,
                 "lowbattery": True, "timestamp": now + 1},
            ])
            self.assertEqual(self.client.get("/api/collector/readings").json(), all_readings.json())
            for period, expected in (("month", all_readings.json()[1:7]),
                                     ("week", all_readings.json()[2:7]),
                                     ("day", all_readings.json()[3:7])):
                with self.subTest(period=period):
                    self.assertEqual(self.client.get(
                        "/api/collector/readings", params={"period": period}
                    ).json(), expected)
            self.assertEqual(self.client.get("/api/collector/readings?period=year").status_code, 422)
            today = self.client.get("/api/collector/readings/today")
            self.assertEqual(today.status_code, 200)
            self.assertEqual(today.json(), [
                {"uuid": DEVICE, "average_temperature": 30.0,
                 "average_humidity": (80 + 40 + 20) / 3 / 100,
                 "lowbattery": True, "latest_timestamp": now},
                {"uuid": OTHER_DEVICE, "average_temperature": -5.0,
                 "average_humidity": 0.2, "lowbattery": True,
                 "latest_timestamp": now - day},
            ])
            self.assertEqual(self.client.get("/api/sensor/").json(), [])
            self.assertEqual(self.client.get("/api/sensor/data").json(), [])
            self.assertEqual(self.client.get("/api/sensor/data/today").json(), [])


if __name__ == "__main__":
    unittest.main()
