#!/usr/bin/env python3
"""The report service against the real server program and a Discord of our own.

Usage: test_decal_reports.py <larecomp_rmr_server> [folder for the posted pictures]
"""
import base64
import hashlib
import http.server
import json
import pathlib
import queue
import re
import socket
import struct
import subprocess
import sys
import tempfile
import threading
import time
import urllib.error
import urllib.request

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parent))
import larecomp_decal_reports as dr  # noqa: E402

CHANNEL, STAFF, PLAYER = "111", "7001", "7002"
failed = 0


def check(ok, what):
    global failed
    print(("ok      " if ok else "FAILED  ") + what)
    failed += not ok


def until(condition, seconds=10):
    end = time.time() + seconds
    while time.time() < end:
        if condition():
            return True
        time.sleep(0.05)
    return False


class FakeDiscord(http.server.ThreadingHTTPServer):
    daemon_threads = True

    def __init__(self):
        super().__init__(("127.0.0.1", 0), Handler)
        self.messages, self.next, self.answers = {}, 1000, {}
        self.events, self.identified, self.refuse, self.beats = queue.Queue(), [], 0, 0
        threading.Thread(target=self.serve_forever, daemon=True).start()

    def press(self, custom_id, message, permissions=dr.MAY_MODERATE, channel=CHANNEL, user=STAFF):
        number = str(self.next)
        self.next += 1
        self.events.put({"op": 0, "s": 5, "t": "INTERACTION_CREATE", "d": {
            "id": number, "token": "tok", "type": 3, "channel_id": channel, "message": {"id": message},
            "member": {"user": {"id": user}, "permissions": str(permissions)}, "data": {"custom_id": custom_id}}})
        until(lambda: number in self.answers)
        return self.answers.get(number)


class Handler(http.server.BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"

    def log_message(self, *_):
        pass

    def reply(self, code, value=None):
        body = json.dumps(value).encode() if value is not None else b""
        self.send_response(code)
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)

    def body(self):
        data = self.rfile.read(int(self.headers.get("Content-Length", 0)))
        kind = self.headers.get("Content-Type", "")
        if not kind.startswith("multipart"):
            return json.loads(data), None, None
        parts = data.split(b"--" + kind.split("boundary=")[1].encode())
        payload = json.loads(parts[1].split(b"\r\n\r\n", 1)[1])
        head, picture = parts[2].split(b"\r\n\r\n", 1)
        return payload, re.search(rb'filename="([^"]+)"', head)[1].decode(), picture[:-2]

    def do_POST(self):
        payload, name, picture = self.body()
        s = self.server
        if "/interactions/" in self.path:
            s.answers[self.path.split("/")[2]] = payload
            return self.reply(204)
        if self.headers.get("Authorization") != "Bot secret":
            return self.reply(401, {})
        if s.refuse:
            s.refuse -= 1
            return self.reply(429, {"retry_after": 0.05})
        number = str(s.next)
        s.next += 1
        s.messages[number] = {"payload": payload, "name": name, "picture": picture, "edits": 0, "path": self.path}
        self.reply(200, {"id": number})

    def do_PATCH(self):
        payload, _, _ = self.body()
        found = self.server.messages.get(self.path.rsplit("/", 1)[1])
        if not found:
            return self.reply(404, {})
        found["payload"].update(payload)
        found["edits"] += 1
        self.reply(200, {})

    def do_GET(self):
        s = self.server
        if self.path == "/gateway/bot":
            return self.reply(200, {"url": f"ws://127.0.0.1:{s.server_address[1]}"})
        accept = base64.b64encode(hashlib.sha1(
            (self.headers["Sec-WebSocket-Key"] + "258EAFA5-E914-47DA-95CA-C5AB0DC85B11").encode()).digest()).decode()
        self.send_response(101)
        for k, v in (("Upgrade", "websocket"), ("Connection", "Upgrade"), ("Sec-WebSocket-Accept", accept)):
            self.send_header(k, v)
        self.end_headers()
        self.close_connection = True
        wire = threading.Lock()

        def send(value):
            data = json.dumps(value).encode()
            with wire:
                self.wfile.write(b"\x81" + (bytes([len(data)]) if len(data) < 126 else
                                            b"\x7e" + struct.pack(">H", len(data))) + data)

        send({"op": 10, "d": {"heartbeat_interval": 200}})

        def read():
            try:
                while True:
                    _, n = self.rfile.read(2)
                    n &= 127
                    if n == 126:
                        n = struct.unpack(">H", self.rfile.read(2))[0]
                    mask = self.rfile.read(4)
                    said = json.loads(bytes(c ^ mask[i & 3] for i, c in enumerate(self.rfile.read(n))))
                    if said["op"] == 2:
                        s.identified.append(said["d"])
                        send({"op": 0, "s": 1, "t": "READY", "d": {}})
                    elif said["op"] == 1:
                        s.beats += 1
                        send({"op": 11})
            except (OSError, ValueError):
                pass

        threading.Thread(target=read, daemon=True).start()
        while True:
            event = s.events.get()
            if event == "drop":
                self.connection.shutdown(socket.SHUT_RDWR)
                return
            send(event)


def picture_of(color, alpha=255):
    """A square of one color in the middle of an empty picture."""
    empty, full = bytes(16), bytes([alpha, alpha]) + bytes(6) + struct.pack("<HHI", color, color, 0)
    return b"".join(full if 40 <= x < 88 and 50 <= y < 78 else empty for y in range(128) for x in range(128))


class Player:
    def __init__(self, url, number):
        self.url, self.token, self.name = url, bytes([number]) * 16, b"Player_%d" % number

    def ask(self, op, tail):
        request = urllib.request.Request(self.url + "/decals/v1", data=b"LDC1" + bytes([op]) + self.token + tail)
        with urllib.request.urlopen(request, timeout=5) as reply:
            return reply.read()[4]

    def put(self, picture):
        packed = b"".join(b"\x7f" + picture[i:i + 128 * 16] for i in range(0, len(picture), 128 * 16))
        digest = hashlib.sha256(picture).digest()
        return digest, self.ask(2, bytes([len(self.name)]) + self.name + digest + packed)

    def report(self, digest):
        return self.ask(5, digest)


def main():
    program, out = str(pathlib.Path(sys.argv[1]).resolve()), pathlib.Path(sys.argv[2]) if len(sys.argv) > 2 else None
    with tempfile.TemporaryDirectory(ignore_cleanup_errors=True) as folder:
        folder = pathlib.Path(folder)
        with socket.socket() as s:
            s.bind(("127.0.0.1", 0))
            port = s.getsockname()[1]
        url = f"http://127.0.0.1:{port}"
        with open(folder / "log", "wb") as log:
            server = subprocess.Popen([program, "--port", str(port), "--bind", "127.0.0.1", "--data-dir", str(folder / "rmr"),
                                       "--rate-upload-per-sec", "0"],
                                      stdout=log, stderr=log)
        try:
            run(folder, url, server, out)
        finally:
            server.terminate()
            server.wait(10)
    print("FAILED" if failed else "all passed")
    return 1 if failed else 0


def run(folder, url, server, out):
    key = folder / "rmr" / "rmr_admin.key"

    def up():
        try:
            return key.exists() and dr.RmrServer(url, key).reports() == []
        except (OSError, ValueError):
            return False
    check(until(up), "the server is up and has no reports")
    discord = FakeDiscord()
    api = f"http://127.0.0.1:{discord.server_address[1]}"
    rmr, state = dr.RmrServer(url, key), folder / "state" / "state.json"

    def service():
        r = dr.Reports(rmr, dr.Discord(api, "secret"), CHANNEL, state)
        r.pause = 0
        return r
    reports = service()

    a, b, c = Player(url, 1), Player(url, 2), Player(url, 3)
    red, status = a.put(picture_of(0xF800))
    check(status == 0, "a picture is on the server")
    white, _ = a.put(picture_of(0xFFFF, 128))
    reports.look()
    check(not discord.messages, "nothing reported, nothing posted")

    b.report(red)
    discord.refuse = 2
    reports.look()
    check(len(discord.messages) == 1, "one message, after Discord asked to slow down")
    number, post = next(iter(discord.messages.items()))
    text = post["payload"]["content"]
    check(post["path"] == f"/channels/{CHANNEL}/messages", "in the channel")
    check("by 1 player," in text and red.hex() in text, "says who and what")
    check("**Player\\_1** (`" in text, "and names the player who uploaded it")
    check(post["name"].startswith("SPOILER_") and post["payload"]["attachments"][0]["filename"].startswith("SPOILER_"),
          "the picture is a spoiler")
    check("embeds" not in post["payload"], "and is nowhere else in the message")
    check(post["picture"][:8] == b"\x89PNG\r\n\x1a\n" and
          struct.unpack(">II", post["picture"][16:24]) == (192 + 33 - 1, 112 + 33 - 1), "cut to what it shows")
    check(post["payload"]["allowed_mentions"] == {"parse": []}, "pings nobody")
    button = post["payload"]["components"][0]["components"][0]
    check(button["label"] == "Block decal" and len(button["custom_id"]) <= 100, "with a Block button")
    stops = post["payload"]["components"][1]["components"]
    check([b["custom_id"].split(":")[1] for b in stops] == ["1", "7", "30", "forever"] and
          max(len(b["custom_id"]) for b in stops) <= 100, "and four to stop the uploads of that player")

    b.report(red)
    reports.look()
    check(post["edits"] == 0, "the same player again changes nothing")
    c.report(red)
    reports.look()
    check(len(discord.messages) == 1 and post["edits"] == 1 and "by 2 players," in post["payload"]["content"],
          "another player: the same message, edited")
    reports = service()
    reports.look()
    check(len(discord.messages) == 1 and post["edits"] == 1, "a restart posts nothing twice")

    b.report(white)
    reports.look()
    check(len(discord.messages) == 2, "another picture, another message")
    if out:
        out.mkdir(parents=True, exist_ok=True)
        for i, m in enumerate(discord.messages.values()):
            (out / f"posted_{i}.png").write_bytes(m["picture"])

    def listener():
        threading.Thread(target=dr.listen, args=(reports.discord, reports, True), daemon=True).start()
        n = len(discord.identified)
        return until(lambda: len(discord.identified) > n)
    check(listener() and discord.identified[-1]["intents"] == 0, "listening for buttons, and for nothing else")

    answer = discord.press(button["custom_id"], number, permissions=0, user=PLAYER)
    check(answer and answer["type"] == 4 and answer["data"]["flags"] == 64, "someone who is no moderator is refused")
    answer = discord.press(button["custom_id"], number, channel="222")
    check(answer and answer["type"] == 4, "so is a button of another channel")
    check(rmr.picture(red.hex()) == picture_of(0xF800), "the picture is still there")

    answer = discord.press(stops[1]["custom_id"], number, permissions=0, user=PLAYER)
    check(answer and answer["type"] == 4 and a.put(picture_of(0x001F))[1] == 0, "nor can they stop anyone's uploads")
    answer = discord.press(stops[1]["custom_id"], number)
    allow = answer["data"]["components"][1]["components"]
    check(answer["type"] == 7 and f"not upload decals until <t:" in answer["data"]["content"] and
          f"decided by <@{STAFF}>" in answer["data"]["content"], "7 days: the message says so")
    check([b["label"] for b in allow] == ["Allow uploads"], "and offers to allow them again")
    check(a.put(picture_of(0x07E0))[1] == 3 and b.put(picture_of(0x07E0))[1] == 0,
          "that player's uploads are refused, the others' are not")
    edits = post["edits"]
    other = next(m for m in discord.messages.values() if m is not post)
    reports.look()
    check(post["edits"] == edits and "until <t:" in other["payload"]["content"],
          "the same player's other message follows")
    answer = discord.press(stops[3]["custom_id"], number)
    check(answer and "never upload decals" in answer["data"]["content"] and a.put(picture_of(0x07FF))[1] == 3, "forever")
    answer = discord.press(allow[0]["custom_id"], number)
    check(answer and "upload decals" not in answer["data"]["content"] and a.put(picture_of(0x07FF))[1] == 0, "allowed again")

    answer = discord.press(button["custom_id"], number)
    check(answer and answer["type"] == 7 and f"Blocked** by <@{STAFF}>" in answer["data"]["content"], "Block: the message says so")
    undo = answer["data"]["components"][0]["components"][0] if answer else {}
    check(undo.get("label") == "Unblock decal", "and offers Unblock")
    check(a.put(picture_of(0xF800))[1] == 3, "the server refuses the picture")
    reports.look()
    check(len(discord.messages) == 2, "nothing more about it")

    answer = discord.press(undo["custom_id"], number)
    check(answer and answer["type"] == 7 and "Unblocked by" in answer["data"]["content"], "Unblock")
    check(a.put(picture_of(0xF800))[1] == 0, "the server takes it again")
    b.report(red)
    reports.look()
    check(len(discord.messages) == 3, "a new report is a new message")

    check(until(lambda: discord.beats >= 3), "keeps the line alive")
    discord.events.put("drop")
    time.sleep(0.3)
    check(listener(), "connects again after the line drops")

    del discord.messages[list(discord.messages)[1]]
    c.report(white)
    reports.look()
    check(len(discord.messages) == 3, "a message someone deleted is posted again")

    server.terminate()
    server.wait(10)
    answer = discord.press(button["custom_id"], number)
    check(answer and answer["type"] == 4 and "Try again" in answer["data"]["content"], "the server away: the button says so")


if __name__ == "__main__":
    sys.exit(main())
