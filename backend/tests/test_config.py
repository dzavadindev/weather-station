import os
import tempfile
import unittest
from pathlib import Path
from unittest.mock import patch

from fastapi.testclient import TestClient

from backend import config
from backend.config import ConfigError, load_settings
from backend.main import app


class ConfigTests(unittest.TestCase):
    def setUp(self):
        directory = tempfile.TemporaryDirectory()
        self.addCleanup(directory.cleanup)
        self.path = Path(directory.name) / ".env"
        self.db_path = Path(directory.name) / "test.sqlite3"
        environment = patch.dict(os.environ, {"BACKEND_ENV_FILE": str(self.path)}, clear=True)
        environment.start()
        self.addCleanup(environment.stop)

    def test_file_configures_auth_and_database_independently_of_working_directory(self):
        self.path.write_text(
            f"# Local backend settings\nCOLLECTOR_TOKEN=file-secret\nDATABASE_PATH={self.db_path}\n",
            encoding="utf-8",
        )
        with TestClient(app) as client:
            self.assertEqual(client.post("/api/sensor/data", json=[]).status_code, 401)
            response = client.post(
                "/api/sensor/data", json=[], headers={"Authorization": "Bearer file-secret"},
            )
        self.assertEqual(response.status_code, 201)
        self.assertTrue(self.db_path.exists())

    def test_process_environment_takes_precedence_including_empty_token(self):
        self.path.write_text("COLLECTOR_TOKEN=file-secret\n", encoding="utf-8")
        with patch.dict(os.environ, {"COLLECTOR_TOKEN": "override-secret", "DATABASE_PATH": str(self.db_path)}):
            self.assertEqual(load_settings()["COLLECTOR_TOKEN"], "override-secret")
            self.assertEqual(load_settings()["DATABASE_PATH"], str(self.db_path))
            with TestClient(app) as client:
                self.assertEqual(client.post("/api/sensor/data", json=[], headers={
                    "Authorization": "Bearer file-secret",
                }).status_code, 401)
                self.assertEqual(client.post("/api/sensor/data", json=[], headers={
                    "Authorization": "Bearer override-secret",
                }).status_code, 201)
        with patch.dict(os.environ, {"COLLECTOR_TOKEN": ""}), TestClient(app) as client:
            self.assertEqual(client.post("/api/sensor/data", json=[], headers={
                "Authorization": "Bearer file-secret",
            }).status_code, 503)
        with patch.dict(os.environ, {"DATABASE_PATH": ""}), self.assertRaises(ConfigError):
            load_settings()

    def test_missing_default_file_does_not_break_existing_configuration(self):
        with patch.dict(os.environ, {}, clear=True), patch.object(config, "DEFAULT_ENV_FILE", self.path):
            self.assertEqual(load_settings(), {})
            with TestClient(app) as client:
                self.assertEqual(client.post("/api/sensor/data", json=[]).status_code, 503)
                self.assertEqual(client.get("/api/health").status_code, 200)

    def test_missing_and_invalid_file_fail_closed(self):
        with TestClient(app) as client:
            self.assertEqual(client.post("/api/sensor/data", json=[]).status_code, 503)
            for contents in (
                "COLLECTOR_TOKEN=one\nCOLLECTOR_TOKEN=two\n",
                "UNEXPECTED_KEY=secret\n",
                "COLLECTOR_TOKEN\n",
                "COLLECTOR_TOKEN=\n",
            ):
                with self.subTest(contents=contents):
                    self.path.write_text(contents, encoding="utf-8")
                    with self.assertRaises(ConfigError):
                        load_settings()
                    self.assertEqual(client.post("/api/sensor/data", json=[]).status_code, 503)


if __name__ == "__main__":
    unittest.main()
