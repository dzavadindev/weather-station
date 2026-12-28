import os
import tempfile
import unittest
from pathlib import Path
from unittest.mock import patch

import httpx
from fastapi.testclient import TestClient

from backend.main import app

PI_AUTHORIZATION = "Bearer test-token"
ENDPOINT = "/api/collector/upload"


class UploadTriggerTests(unittest.TestCase):
    def setUp(self):
        directory = self.enterContext(tempfile.TemporaryDirectory())
        env_file = Path(directory) / ".env"
        env_file.write_text("COLLECTOR_TOKEN=test-token\nRPI_URL=http://pi.test:8081/\n", encoding="utf-8")
        self.enterContext(patch.dict(os.environ, {"BACKEND_ENV_FILE": str(env_file)}, clear=True))
        self.client = self.enterContext(TestClient(app))

    def mock_pi(self, handler):
        client_class = httpx.AsyncClient

        def connect(**kwargs):
            self.assertFalse(kwargs["trust_env"])
            self.assertFalse(kwargs["follow_redirects"])
            return client_class(**kwargs, transport=httpx.MockTransport(handler))

        return patch("backend.main.httpx.AsyncClient", side_effect=connect)

    def test_anonymous_trigger_uses_server_token_and_forwards_count(self):
        def pi(request):
            self.assertEqual((request.method, str(request.url)), ("POST", "http://pi.test:8081/upload"))
            self.assertEqual(request.headers["Authorization"], PI_AUTHORIZATION)
            return httpx.Response(200, json={"uploaded": 137})

        with self.mock_pi(pi):
            for headers in ({}, {"Authorization": "Bearer ignored-caller-token"}):
                with self.subTest(headers=headers):
                    response = self.client.post(ENDPOINT, headers=headers)
                    self.assertEqual(response.status_code, 200)
                    self.assertEqual(response.json(), {"uploaded": 137})

    def test_invalid_counts_and_redirects_are_not_reported_as_success(self):
        for body in ({}, {"uploaded": True}, {"uploaded": -1}, {"uploaded": "1"}):
            with self.subTest(body=body), self.mock_pi(lambda request: httpx.Response(200, json=body)):
                self.assertEqual(self.client.post(ENDPOINT).status_code, 502)
        with self.mock_pi(lambda request: httpx.Response(302, headers={"Location": "http://other.test"})):
            self.assertEqual(self.client.post(ENDPOINT).status_code, 502)

    def test_relay_conflict_and_partial_progress(self):
        with self.mock_pi(lambda request: httpx.Response(409)):
            self.assertEqual(self.client.post(ENDPOINT).status_code, 409)
        partial = {"detail": {"uploaded": 100, "error": "upload_timeout"}}
        with self.mock_pi(lambda request: httpx.Response(504, json=partial)):
            response = self.client.post(ENDPOINT)
        self.assertEqual(response.status_code, 504)
        self.assertEqual(response.json(), partial)

    def test_pi_timeout_is_unknown_progress(self):
        def pi(request):
            raise httpx.ReadTimeout("test timeout", request=request)

        with self.mock_pi(pi):
            response = self.client.post(ENDPOINT)
        self.assertEqual(response.status_code, 504)
        self.assertIn("progress is unknown", response.json()["detail"])

    def test_pi_rejecting_server_token_is_reported_as_upstream_failure(self):
        with self.mock_pi(lambda request: httpx.Response(401)):
            self.assertEqual(self.client.post(ENDPOINT).status_code, 502)

    def test_missing_pi_config_is_unavailable_without_outbound_request(self):
        for key in ("RPI_URL", "COLLECTOR_TOKEN"):
            with self.subTest(key=key), patch.dict(os.environ, {key: ""}), self.mock_pi(None) as connect:
                self.assertEqual(self.client.post(ENDPOINT).status_code, 503)
                connect.assert_not_called()
