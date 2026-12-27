#!/usr/bin/env python3
"""Tell the staff on Discord about reported decals, with a button that blocks them.

Asks the Rate My Ride server's admin endpoint for the open reports and posts one message
per reported picture in a private channel: how many players reported it, and the picture
behind a spoiler. A new report of the same picture edits that message. "Block" makes the
server delete the picture and refuse it from then on; "Unblock" takes that back.

The buttons arrive over Discord's gateway, so nothing has to be reachable from outside.
Standard library only.

  LARECOMP_DECAL_REPORTS_TOKEN    the bot's token
  LARECOMP_DECAL_REPORTS_CHANNEL  id of the channel; only its buttons are obeyed

Usage: larecomp_decal_reports.py --admin-key-file <rmr_admin.key> [--rmr http://127.0.0.1:31002]
       add --dry-run to print the open reports and post nothing
"""
import argparse
import base64
import json
import os
import pathlib
import re
import socket
import ssl
import struct
import sys
import threading
import time
import urllib.error
import urllib.parse
import urllib.request
import uuid
import zlib

DISCORD = "https://discord.com/api/v10"
AGENT = "DiscordBot (https://larecomp.com, 1.0)"
SIDE = 512  # of a picture; BC3, one level
MAY_MODERATE = 0x8 | 0x2000  # ADMINISTRATOR, MANAGE_MESSAGES
BACKGROUND = (72, 74, 80)  # black and white decals both show on it


def say(text):
    print(f"decal-reports: {text}", file=sys.stderr, flush=True)


# ------------------------------------------------------------ the picture

def decode_bc3(blocks):
    """SIDE x SIDE BC3 blocks -> RGB rows over BACKGROUND."""
    if len(blocks) != SIDE * SIDE:
        raise ValueError(f"a picture of {len(blocks)} bytes")
    rows = [bytearray(SIDE * 3) for _ in range(SIDE)]
    known = {}
    for i in range(len(blocks) // 16):
        block = blocks[i * 16:i * 16 + 16]
        lines = known.get(block)
        if lines is None:
            lines = known[block] = _block(block)
        x, y = i % (SIDE // 4) * 12, i // (SIDE // 4) * 4
        for k in range(4):
            rows[y + k][x:x + 12] = lines[k]
    return rows


def _block(b):
    a0, a1 = b[0], b[1]
    if a0 > a1:
        alpha = [a0, a1] + [((7 - i) * a0 + i * a1) // 7 for i in range(1, 7)]
    else:
        alpha = [a0, a1] + [((5 - i) * a0 + i * a1) // 5 for i in range(1, 5)] + [0, 255]
    alpha_bits = int.from_bytes(b[2:8], "little")
    c0, c1, color_bits = struct.unpack("<HHI", b[8:16])
    colors = []
    for c in (c0, c1):
        r, g, bl = c >> 11, c >> 5 & 63, c & 31
        colors.append((r << 3 | r >> 2, g << 2 | g >> 4, bl << 3 | bl >> 2))
    for near, far in ((0, 1), (1, 0)):
        colors.append(tuple((2 * colors[near][k] + colors[far][k]) // 3 for k in range(3)))
    lines = []
    for row in range(4):
        line = bytearray()
        for col in range(4):
            i = row * 4 + col
            a = alpha[alpha_bits >> 3 * i & 7]
            color = colors[color_bits >> 2 * i & 3]
            line += bytes((color[k] * a + BACKGROUND[k] * (255 - a)) // 255 for k in range(3))
        lines.append(bytes(line))
    return lines


def png(rows):
    """The part of the picture that is not background, with a small margin."""
    empty = bytes(BACKGROUND) * SIDE
    used = [y for y, row in enumerate(rows) if row != empty]
    top, bottom, left, right = 0, SIDE, 0, SIDE
    if used:
        gray = bytes(BACKGROUND)
        columns = [x for x in range(SIDE)
                   if any(rows[y][x * 3:x * 3 + 3] != gray for y in range(used[0], used[-1] + 1))]
        top, bottom = max(0, used[0] - 16), min(SIDE, used[-1] + 17)
        left, right = max(0, columns[0] - 16), min(SIDE, columns[-1] + 17)
    raw = b"".join(b"\0" + bytes(rows[y][left * 3:right * 3]) for y in range(top, bottom))

    def chunk(kind, data):
        return struct.pack(">I", len(data)) + kind + data + struct.pack(">I", zlib.crc32(kind + data))

    return (b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", right - left, bottom - top, 8, 2, 0, 0, 0))
            + chunk(b"IDAT", zlib.compress(raw, 9)) + chunk(b"IEND", b""))


# ------------------------------------------------------------ the two ends

class RmrServer:
    def __init__(self, url, key_file):
        self.url, self.key_file = url.rstrip("/"), pathlib.Path(key_file)

    def ask(self, action, **query):
        query["action"] = action
        request = urllib.request.Request(
            f"{self.url}/admin/v1?{urllib.parse.urlencode(query)}",
            headers={"X-Admin-Key": self.key_file.read_text(encoding="utf-8").strip()})
        with urllib.request.urlopen(request, timeout=2.5) as reply:
            return reply.read()

    def reports(self):
        return json.loads(self.ask("decal-reports"))["reports"]

    def picture(self, decal):
        return self.ask("decal-picture", decal=decal)


class Discord:
    def __init__(self, api, token):
        self.api, self.token = api.rstrip("/"), token

    def call(self, method, path, payload=None, picture=None, authorized=True):
        body, headers = None, {"User-Agent": AGENT}
        if authorized:
            headers["Authorization"] = f"Bot {self.token}"
        if picture is not None:
            mark = uuid.uuid4().hex
            headers["Content-Type"] = f"multipart/form-data; boundary={mark}"
            body = (f'--{mark}\r\nContent-Disposition: form-data; name="payload_json"\r\n'
                    f"Content-Type: application/json\r\n\r\n{json.dumps(payload)}\r\n"
                    f'--{mark}\r\nContent-Disposition: form-data; name="files[0]"; filename="{SPOILER}"\r\n'
                    f"Content-Type: image/png\r\n\r\n").encode() + picture + f"\r\n--{mark}--\r\n".encode()
        elif payload is not None:
            headers["Content-Type"] = "application/json"
            body = json.dumps(payload).encode()
        for attempt in range(4):
            request = urllib.request.Request(self.api + path, data=body, method=method, headers=headers)
            try:
                with urllib.request.urlopen(request, timeout=20) as reply:
                    text = reply.read()
                    return json.loads(text) if text else None
            except urllib.error.HTTPError as e:
                if e.code != 429 or attempt == 3:
                    raise
                try:
                    wait = float(json.loads(e.read()).get("retry_after", 1))
                except (ValueError, TypeError, AttributeError):
                    wait = 1.0
                time.sleep(min(wait, 60) + 0.25)


# ------------------------------------------------------------ the message

def plain(name):
    """A player's name as text, whatever Discord would make of it."""
    return re.sub(r"([^A-Za-z0-9 ])", r"\\\1", name or "") or "a player with no name"


SPOILER = "SPOILER_decal.png"  # the prefix is what hides it until it is clicked


DAYS = (("1", "1 day"), ("7", "7 days"), ("30", "30 days"), ("forever", "Forever"))
FOREVER = -1


def button(label, custom_id, style=2):
    return {"type": 2, "style": style, "label": label, "custom_id": custom_id}


def message(decal, entry):
    n = entry["reports"]
    lines = [f"**Decal reported** by {n} player{'' if n == 1 else 's'}, last <t:{entry['last']}:R>",
             f"Decal `{decal}`", f"Uploaded by **{plain(entry.get('name'))}** (`{entry['owner']}`)"]
    blocked = entry.get("blocked_by")
    if blocked:
        lines.append(f"**Blocked** by <@{blocked}>. The server no longer hands it out.")
    elif entry.get("unblocked_by"):
        lines.append(f"Unblocked by <@{entry['unblocked_by']}>.")
    until, owner = entry.get("no_uploads", 0), entry["owner"]
    if until and (until == FOREVER or until > time.time()):
        lines.append("This player may " + ("never upload decals." if until == FOREVER else
                                           f"not upload decals until <t:{until}:f>."))
        if entry.get("no_uploads_by"):
            lines[-1] = lines[-1][:-1] + f", decided by <@{entry['no_uploads_by']}>."
        uploads = [button("Allow uploads", f"uploads:0:{owner}:{decal}")]
    else:
        uploads = [button(f"No uploads: {name}", f"uploads:{days}:{owner}:{decal}",
                          4 if days == "forever" else 2) for days, name in DAYS]
    rows = [[button("Unblock decal", f"decal:unblock:{decal}") if blocked else
             button("Block decal", f"decal:block:{decal}", 4)]]
    if re.fullmatch("[0-9a-f]{16}", owner):
        rows.append(uploads)
    return {"content": "\n".join(lines), "allowed_mentions": {"parse": []},
            "components": [{"type": 1, "components": row} for row in rows]}


class Reports:
    """What was posted, kept in a file so a restart posts nothing twice."""

    def __init__(self, rmr, discord, channel, state_file):
        self.rmr, self.discord, self.channel = rmr, discord, channel
        self.pause = 1.0
        self.file, self.lock = pathlib.Path(state_file), threading.RLock()
        self.posted = json.loads(self.file.read_text(encoding="utf-8")) if self.file.exists() else {}

    def save(self):
        while len(self.posted) > 5000:
            del self.posted[next(iter(self.posted))]
        self.file.parent.mkdir(parents=True, exist_ok=True)
        tmp = self.file.with_suffix(".tmp")
        tmp.write_text(json.dumps(self.posted), encoding="utf-8")
        os.replace(tmp, self.file)

    def look(self):
        for report in reversed(self.rmr.reports()):  # the oldest first
            decal = report["decal"]
            with self.lock:
                old = self.posted.get(decal)
                entry = {"reports": report["reports"], "last": report["last"], "owner": report["owner"],
                         "name": report["name"], "no_uploads": report["no_uploads"]}
                if old and not old.get("closed"):
                    if old.get("no_uploads", 0) == entry["no_uploads"] and "no_uploads_by" in old:
                        entry["no_uploads_by"] = old["no_uploads_by"]
                    if all(old.get(k) == entry[k] for k in ("reports", "name", "no_uploads")):
                        continue
                    try:
                        self.discord.call("PATCH", f"/channels/{self.channel}/messages/{old['message']}",
                                          message(decal, entry))
                        entry["message"] = old["message"]
                    except urllib.error.HTTPError as e:
                        if e.code != 404:
                            raise
                        old = None  # someone deleted it: post again
                else:
                    old = None
                if old is None:
                    try:
                        picture = png(decode_bc3(self.rmr.picture(decal)))
                    except urllib.error.HTTPError as e:
                        if e.code == 404:  # blocked or dropped since
                            continue
                        raise
                    payload = message(decal, entry)
                    payload["attachments"] = [{"id": 0, "filename": SPOILER,
                                               "description": "The reported decal"}]
                    entry["message"] = self.discord.call(
                        "POST", f"/channels/{self.channel}/messages", payload, picture)["id"]
                    say(f"posted {decal[:12]}")
                self.posted[decal] = entry
                self.save()
            time.sleep(self.pause)  # outside the lock: a button must not wait

    # A button: the callback Discord wants within three seconds.
    def pressed(self, event):
        try:
            answer = self.answer(event)
        except Exception as e:  # the staff see it, and the service goes on
            say(f"a button failed: {e}")
            answer = self.whisper("The game server did not answer. Try again.")
        if answer:
            self.discord.call("POST", f"/interactions/{event['id']}/{event['token']}/callback", answer,
                              authorized=False)

    @staticmethod
    def whisper(text):
        return {"type": 4, "data": {"content": text, "flags": 64}}

    def answer(self, event):
        parts = str(event.get("data", {}).get("custom_id", "")).split(":")
        if event.get("type") != 3:
            return None
        if parts[0] == "decal" and len(parts) == 3 and parts[1] in ("block", "unblock"):
            _, action, decal = parts
        elif parts[0] == "uploads" and len(parts) == 4 and parts[1] in ("0", *(days for days, _ in DAYS)):
            action, days, owner, decal = parts
        else:
            return None
        member = event.get("member") or {}
        if event.get("channel_id") != self.channel or not int(member.get("permissions", 0)) & MAY_MODERATE:
            return self.whisper("Only moderators can do that.")
        user = member["user"]["id"]
        with self.lock:
            if action == "uploads":
                until = FOREVER if days == "forever" else int(days) and int(time.time()) + int(days) * 86400
                self.rmr.ask("decal-uploads", owner=owner, until=days if until == FOREVER else until)
            else:
                try:
                    self.rmr.ask(f"{action}-decal", decal=decal)
                except urllib.error.HTTPError as e:
                    if action != "unblock" or e.code != 404:  # 404: it is not blocked any more
                        raise
            entry = dict(self.posted.get(decal) or
                         {"reports": 1, "last": int(time.time()), "owner": owner if action == "uploads" else "unknown",
                          "message": event["message"]["id"]})
            if action == "uploads":
                entry["no_uploads"], entry["no_uploads_by"] = until, user
            else:
                entry.pop("blocked_by", None)
                entry.pop("unblocked_by", None)
                entry[f"{action}ed_by"] = user
                # The server forgets a blocked picture's reports: the next one is a new case.
                entry["closed"] = True
            self.posted[decal] = entry
            self.save()
        say(f"uploads of {owner}: {days} by {user}" if action == "uploads" else f"{action} {decal[:12]} by {user}")
        return {"type": 7, "data": message(decal, entry)}


# ------------------------------------------------------------ the gateway

class WebSocket:
    """Client side of RFC 6455, text only."""

    def __init__(self, url):
        at = urllib.parse.urlsplit(url)
        secure = at.scheme == "wss"
        self.sock = socket.create_connection((at.hostname, at.port or (443 if secure else 80)), timeout=20)
        if secure:
            self.sock = ssl.create_default_context().wrap_socket(self.sock, server_hostname=at.hostname)
        self.sending, self.buffer = threading.Lock(), b""
        key = base64.b64encode(os.urandom(16)).decode()
        self.sock.sendall((f"GET {at.path or '/'}?{at.query} HTTP/1.1\r\nHost: {at.netloc}\r\nUpgrade: websocket\r\n"
                           f"Connection: Upgrade\r\nSec-WebSocket-Key: {key}\r\nSec-WebSocket-Version: 13\r\n"
                           f"User-Agent: {AGENT}\r\n\r\n").encode())
        while b"\r\n\r\n" not in self.buffer:
            self.fill()
        head, self.buffer = self.buffer.split(b"\r\n\r\n", 1)
        if b" 101 " not in head.split(b"\r\n")[0]:
            raise ConnectionError(head.split(b"\r\n")[0].decode("latin-1"))
        self.sock.settimeout(120)  # longer than any heartbeat

    def fill(self):
        data = self.sock.recv(65536)
        if not data:
            raise ConnectionError("closed")
        self.buffer += data

    def take(self, n):
        while len(self.buffer) < n:
            self.fill()
        out, self.buffer = self.buffer[:n], self.buffer[n:]
        return out

    def send(self, data, opcode=1):
        mask, n = os.urandom(4), len(data)
        head = bytes([0x80 | opcode]) + (bytes([0x80 | n]) if n < 126 else
                                         b"\xfe" + struct.pack(">H", n) if n < 65536 else
                                         b"\xff" + struct.pack(">Q", n))
        with self.sending:
            self.sock.sendall(head + mask + bytes(c ^ mask[i & 3] for i, c in enumerate(data)))

    def receive(self):
        whole = b""
        while True:
            first, n = self.take(2)
            if n & 127 == 126:
                n = struct.unpack(">H", self.take(2))[0]
            elif n & 127 == 127:
                n = struct.unpack(">Q", self.take(8))[0]
            if n > 1 << 24:
                raise ConnectionError("a frame too large")
            data, opcode = self.take(n), first & 15
            if opcode == 8:
                code = struct.unpack(">H", data[:2])[0] if len(data) >= 2 else 0
                raise ConnectionError(f"closed by Discord, {code} {data[2:].decode('utf-8', 'replace')}")
            if opcode == 9:
                self.send(data, 10)
            elif opcode < 3:
                whole += data
                if first & 0x80:
                    return json.loads(whole)

    def close(self):
        try:
            self.sock.close()
        except OSError:
            pass


def listen(discord, reports, once=False):
    """Stays connected for the buttons. A press while it is away shows as failed and can be repeated."""
    wait = 5
    while True:
        ws, stop, started = None, threading.Event(), time.monotonic()
        try:
            url = discord.call("GET", "/gateway/bot")["url"]
            ws = WebSocket(url + ("" if urllib.parse.urlsplit(url).path else "/") + "?v=10&encoding=json")
            state = {"seq": None, "answered": True}

            def beat(seconds, ws=ws, state=state, stop=stop):
                while not stop.wait(seconds):
                    if not state["answered"]:
                        ws.close()  # a dead line: the reader fails and connects again
                        return
                    state["answered"] = False
                    try:
                        ws.send(json.dumps({"op": 1, "d": state["seq"]}).encode())
                    except OSError:
                        return

            while True:
                event = ws.receive()
                if event.get("s") is not None:
                    state["seq"] = event["s"]
                op = event["op"]
                if op == 10:
                    threading.Thread(target=beat, args=(event["d"]["heartbeat_interval"] / 1000,), daemon=True).start()
                    ws.send(json.dumps({"op": 2, "d": {
                        "token": discord.token, "intents": 0,
                        "properties": {"os": "linux", "browser": "larecomp", "device": "larecomp"}}}).encode())
                elif op == 11:
                    state["answered"] = True
                elif op == 1:
                    ws.send(json.dumps({"op": 1, "d": state["seq"]}).encode())
                elif op in (7, 9):
                    raise ConnectionError("Discord asked for a new connection")
                elif op == 0 and event["t"] == "READY":
                    say("listening for buttons")
                elif op == 0 and event["t"] == "INTERACTION_CREATE":
                    reports.pressed(event["d"])
        except Exception as e:  # whatever it was: connect again, slower each time it fails at once
            say(f"gateway: {type(e).__name__}: {e}")
        finally:
            stop.set()
            if ws:
                ws.close()
        if once:
            return
        wait = 5 if time.monotonic() - started > 300 else min(wait * 2, 300)
        time.sleep(wait)


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("--rmr", default="http://127.0.0.1:31002")
    ap.add_argument("--admin-key-file", required=True)
    ap.add_argument("--state", default="/var/lib/larecomp/decal-reports/state.json")
    ap.add_argument("--every", type=float, default=30, help="seconds between two looks")
    ap.add_argument("--api", default=DISCORD, help=argparse.SUPPRESS)  # the test's own Discord
    ap.add_argument("--dry-run", action="store_true")
    a = ap.parse_args(argv)
    rmr = RmrServer(a.rmr, a.admin_key_file)
    if a.dry_run:
        print(json.dumps(rmr.reports(), indent=1))
        return 0
    token = os.environ.get("LARECOMP_DECAL_REPORTS_TOKEN", "").strip()
    channel = os.environ.get("LARECOMP_DECAL_REPORTS_CHANNEL", "").strip()
    if not token or not channel.isdigit():
        say("LARECOMP_DECAL_REPORTS_TOKEN and LARECOMP_DECAL_REPORTS_CHANNEL must be set")
        return 2
    discord = Discord(a.api, token)
    reports = Reports(rmr, discord, channel, a.state)
    threading.Thread(target=listen, args=(discord, reports), daemon=True).start()
    while True:
        try:
            reports.look()
        except Exception as e:  # the server restarting, Discord away: the next look tries again
            say(f"look: {type(e).__name__}: {e}")
        time.sleep(a.every)


if __name__ == "__main__":
    sys.exit(main())
