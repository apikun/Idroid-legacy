"""Download tests against a local HTTP server (offline; no Apple network)."""

import hashlib
import http.server
import os
import sys
import tempfile
import threading
import unittest

sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))

from fwprep import download
from fwprep.errors import ChecksumError

DATA = bytes(range(256)) * 4096  # 1 MiB deterministic payload
DATA_SHA256 = hashlib.sha256(DATA).hexdigest()


class RangeHandler(http.server.BaseHTTPRequestHandler):
    def do_GET(self):
        rng = self.headers.get("Range")
        if rng and rng.startswith("bytes="):
            start = int(rng[6:].split("-")[0])
            body = DATA[start:]
            self.send_response(206)
            self.send_header("Content-Range",
                             "bytes %d-%d/%d" % (start, len(DATA) - 1, len(DATA)))
        else:
            start = 0
            body = DATA
            self.send_response(200)
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)

    def log_message(self, *args):  # silence test output
        pass


class TestDownload(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.server = http.server.ThreadingHTTPServer(("127.0.0.1", 0), RangeHandler)
        cls.port = cls.server.server_address[1]
        cls.thread = threading.Thread(target=cls.server.serve_forever, daemon=True)
        cls.thread.start()
        cls.url = "http://127.0.0.1:%d/iPhone6,1_7.1.2_11D257_Restore.ipsw" % cls.port

    @classmethod
    def tearDownClass(cls):
        cls.server.shutdown()

    def test_full_download_and_verify(self):
        fd, path = tempfile.mkstemp(suffix=".ipsw")
        os.close(fd)
        os.unlink(path)
        try:
            download.download(self.url, path, expected={"sha256": DATA_SHA256}, progress=False)
            self.assertEqual(os.path.getsize(path), len(DATA))
        finally:
            if os.path.exists(path):
                os.unlink(path)

    def test_resume_from_partial(self):
        fd, path = tempfile.mkstemp(suffix=".ipsw")
        with open(path, "wb") as f:
            f.write(DATA[: len(DATA) // 2])
        os.close(fd)
        try:
            download.download(self.url, path, expected={"sha256": DATA_SHA256},
                              resume=True, progress=False)
            self.assertEqual(os.path.getsize(path), len(DATA))
            with open(path, "rb") as f:
                self.assertEqual(f.read(), DATA)
        finally:
            os.unlink(path)

    def test_checksum_mismatch_deletes_file(self):
        fd, path = tempfile.mkstemp(suffix=".ipsw")
        os.close(fd)
        os.unlink(path)
        try:
            with self.assertRaises(ChecksumError):
                download.download(self.url, path,
                                  expected={"sha256": "00" * 32}, progress=False)
            self.assertFalse(os.path.exists(path))
        finally:
            if os.path.exists(path):
                os.unlink(path)


if __name__ == "__main__":
    unittest.main()
