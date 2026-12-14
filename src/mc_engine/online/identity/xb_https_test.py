"""Run the native xb.live transport test without an account, game or internet connection."""
import contextlib
import http.server
import os
from pathlib import Path
import shutil
import ssl
import subprocess
import tempfile
import sys
import threading
import time


class Fixture(http.server.BaseHTTPRequestHandler):
    def log_message(self, *_):
        pass

    def session(self, path, status):
        if (self.path != path or self.headers.get("Authorization") != "Bearer test-token" or
                self.headers.get("Idempotency-Key") or int(self.headers.get("Content-Length", "0"))):
            self.send_error(400)
            return
        self.send_response(status)
        self.send_header("Content-Length", "0")
        self.end_headers()

    def do_GET(self):
        self.session("/api/sessions?title_id=545407F8", 200)

    def do_DELETE(self):
        self.session("/api/sessions/8123456789ABCDEF", 204)

    def do_POST(self):
        body = self.rfile.read(int(self.headers["Content-Length"]))
        content = "application/octet-stream" if self.path.startswith("/api/mcla/") else "application/json"
        if (body != b"a\0b" or self.headers.get("Content-Type") != content or
                self.headers.get("Authorization") != "Bearer test-token" or
                self.headers.get("Idempotency-Key") != "test-key"):
            self.send_error(400)
            return
        self.send_response({"/redirect": 307, "/denied": 401}.get(self.path, 200))
        if self.path == "/redirect":
            self.send_header("Location", "/followed")
        if self.path in ("/limit", "/over"):
            body = b"x" * (1024 * 1024 + int(self.path == "/over"))
        if self.path == "/slow":
            body = b"x" * 50
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        try:
            if self.path == "/slow":
                for _ in body:
                    self.wfile.write(b"x")
                    time.sleep(0.1)
            else:
                self.wfile.write(body)
        except ConnectionError:
            pass  # The client closes oversized and timed-out requests.


@contextlib.contextmanager
def serve(tls=None):
    with http.server.ThreadingHTTPServer(("127.0.0.1", 0), Fixture) as server:
        if tls:
            server.socket = tls.wrap_socket(server.socket, server_side=True)
        threading.Thread(target=server.serve_forever, daemon=True).start()
        try:
            yield str(server.server_port)
        finally:
            server.shutdown()


if __name__ == "__main__":
    with contextlib.ExitStack() as stack:
        args = [str(Path(sys.argv[1]).resolve()), stack.enter_context(serve())]
        if shutil.which("openssl"):
            # A matching name but no trusted issuer. Never modify the machine's trust store.
            tmp = Path(stack.enter_context(tempfile.TemporaryDirectory()))
            cert, key, config = tmp / "cert.pem", tmp / "key.pem", tmp / "cert.cnf"
            config.write_text("[req]\nprompt=no\ndistinguished_name=dn\nx509_extensions=ext\n"
                              "[dn]\nCN=127.0.0.1\n[ext]\nsubjectAltName=IP:127.0.0.1\n", encoding="ascii")
            subprocess.run(["openssl", "req", "-x509", "-newkey", "rsa:2048", "-nodes", "-days", "1",
                            "-config", config, "-keyout", key, "-out", cert], check=True, capture_output=True)
            tls = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
            tls.load_cert_chain(cert, key)
            args.append(stack.enter_context(serve(tls)))
        else:
            print("OpenSSL unavailable, skipping the self-signed certificate check")
        subprocess.run(args, check=True, timeout=20, env={**os.environ, "no_proxy": "127.0.0.1"})
