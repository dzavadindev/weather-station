"""Exercise the C uploader against a deliberately small HTTP acknowledgement server."""
import json
import sqlite3
import subprocess
import sys
import tempfile
import threading
import unittest
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path
from typing import cast

UPLOADER = sys.argv.pop(1)


class TestHTTPServer(ThreadingHTTPServer):
    def __init__(self):
        super().__init__(('127.0.0.1', 0), Handler)
        self.requests: list[tuple[str, dict, str]] = []
        self.batches: list[dict] = []
        self.fail_once = True


class Handler(BaseHTTPRequestHandler):
    def do_POST(self):
        server = cast(TestHTTPServer, self.server)
        body = json.loads(self.rfile.read(int(self.headers['Content-Length'])))
        server.requests.append((self.path, body, self.headers['Authorization']))
        if self.path.endswith('/devices'):
            reply = {'uuid': body['uuid']}
        else:
            server.batches.append(body)
            if server.fail_once:
                server.fail_once = False
                reply = {'accepted': len(body['readings']) - 1, 'inserted': 0}
            else:
                reply = {'accepted': len(body['readings']), 'inserted': 0}
        encoded = json.dumps(reply, separators=(',', ':')).encode()
        self.send_response(200)
        self.send_header('Content-Type', 'application/json')
        self.send_header('Content-Length', str(len(encoded)))
        self.end_headers()
        self.wfile.write(encoded)

    def log_message(self, format, *args):
        pass


class UploadTests(unittest.TestCase):
    def test_existing_rows_batches_retry_and_acknowledgement(self):
        with tempfile.TemporaryDirectory() as directory:
            db_path = Path(directory) / 'collector.sqlite3'
            with sqlite3.connect(db_path) as db:
                db.executescript('''
                    CREATE TABLE devices (id INTEGER PRIMARY KEY, uuid TEXT, channel_code INT, rolling_id INT, label TEXT);
                    CREATE TABLE readings (id INTEGER PRIMARY KEY AUTOINCREMENT, device_id INT, timestamp_ms INT,
                        temperature_tenths INT, humidity_percent INT, lowbattery INT, raw_flags INT, payload_hex TEXT);
                    INSERT INTO devices VALUES(1, 'aaaaaaaa-aaaa-4aaa-aaaa-aaaaaaaaaaaa', 2, 110, 'Inside');
                ''')
                db.executemany('INSERT INTO readings (device_id, timestamp_ms, temperature_tenths, humidity_percent, lowbattery, raw_flags, payload_hex) VALUES (1, ?, -15, 55, 1, 0, ?)',
                               [(1700000000000 + i, 'F8242E60862064A75') for i in range(102)])
            server = TestHTTPServer()
            thread = threading.Thread(target=server.serve_forever, daemon=True)
            thread.start()
            try:
                cfg = Path(directory) / '.env'
                cfg.write_text(f'BACKEND_URL=http://127.0.0.1:{server.server_port}\n'
                               f'COLLECTOR_TOKEN=test-secret\nDATABASE_PATH={db_path}\n')

                def run():
                    return subprocess.run([UPLOADER, str(cfg)], capture_output=True, text=True, timeout=15, check=False)

                failed = run()
                self.assertNotEqual(failed.returncode, 0, failed.stderr)
                with sqlite3.connect(db_path) as db:
                    self.assertEqual(db.execute('SELECT count(*) FROM uploaded_readings').fetchone()[0], 0)
                    collector_id = db.execute("SELECT value FROM collector_meta WHERE key='collector_id'").fetchone()[0]

                success = run()
                self.assertEqual(success.returncode, 0, f'{success.stderr}; collector_id={collector_id!r}')
                self.assertEqual([len(batch['readings']) for batch in server.batches], [100, 100, 2])
                self.assertEqual([r['id'] for r in server.batches[1]['readings']], list(range(1, 101)))
                self.assertTrue(all(b['collector_id'] == collector_id for b in server.batches))
                self.assertTrue(all(auth == 'Bearer test-secret' for _, _, auth in server.requests))
                self.assertEqual(server.batches[1]['readings'][0]['lowbattery'], True)
                self.assertEqual(server.batches[1]['readings'][0]['temperature_tenths'], -15)
                self.assertEqual(server.batches[1]['readings'][0]['payload_hex'], 'F8242E60862064A75')
                with sqlite3.connect(db_path) as db:
                    self.assertEqual(db.execute('SELECT count(*) FROM readings').fetchone()[0], 102)
                    self.assertEqual(db.execute('SELECT count(*) FROM uploaded_readings').fetchone()[0], 102)
                self.assertEqual(run().returncode, 0)
                self.assertEqual(len(server.batches), 3)  # No sent rows repeated on a normal run.
            finally:
                server.shutdown()
                server.server_close()
                thread.join(timeout=5)


if __name__ == '__main__':
    unittest.main()
