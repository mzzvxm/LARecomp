"""Run Director offline checks, including the same protocol on restricted hosts."""

import contextlib
import concurrent.futures
import io
import itertools
import json
import os
import queue
import socket
import tempfile
import unittest
from pathlib import Path
from unittest.mock import Mock, patch


class MemoryConnection:
    """A byte stream for loopback tests on hosts that prohibit TCP sockets."""

    def __init__(self, inbox, peer):
        self.inbox, self.peer = inbox, peer
        self.closed = False
        self.timeout = None
        self.pending = b""

    def settimeout(self, value):
        self.timeout = value

    def sendall(self, data):
        if self.closed:
            raise OSError("connection closed")
        self.peer.put(data)

    def recv(self, limit):
        if not self.pending:
            try:
                self.pending = self.inbox.get(timeout=self.timeout)
            except queue.Empty as exc:
                raise socket.timeout() from exc
        result, self.pending = self.pending[:limit], self.pending[limit:]
        return result

    def shutdown(self, _how):
        self.close()

    def close(self):
        if not self.closed:
            self.closed = True
            self.inbox.put(b"")
            self.peer.put(b"")

    def fileno(self):
        return -1 if self.closed else 1


@contextlib.contextmanager
def test_transport(dc):
    try:
        with socket.socket() as listener:
            listener.bind(("127.0.0.1", 0))
            listener.listen()
            with socket.create_connection(listener.getsockname(), timeout=1):
                pass
    except PermissionError:
        print("TCP loopback restricted; running MockServer tests over an in-memory byte stream")
    else:
        yield
        return

    servers = {}
    ports = itertools.count(1)

    def start(server):
        server.port = next(ports)
        servers[server.port] = server
        dc.threading.Thread(target=server._tick_loop, daemon=True).start()
        return server.port, server.token

    def stop(server):
        servers.pop(server.port, None)
        server._stop = True
        with server.lock:
            for c in server.clients:
                c.sock.close()

    def connect(address, timeout=None):
        server = servers.get(address[1])
        if server is None:
            raise ConnectionRefusedError("no mock at this address")
        a, b = queue.Queue(), queue.Queue()
        client = MemoryConnection(a, b)
        client.settimeout(timeout)
        server._accept_client(MemoryConnection(b, a))
        return client

    with (patch.object(dc.MockServer, "start", start), patch.object(dc.MockServer, "stop", stop),
          patch.object(socket, "create_connection", connect)):
        yield


def session_suite(st, dc):
    class SessionTests(unittest.TestCase):
        def setUp(self):
            temp = tempfile.TemporaryDirectory(prefix="director-tools-")
            self.addCleanup(temp.cleanup)
            self.root = Path(temp.name)
            self.game_dir = self.root / "game with spaces"
            self.game_dir.mkdir()
            self.path = self.game_dir / "director.json"
            self.mock = dc.MockServer(self.game_dir)
            self.mock.start()
            self.addCleanup(self.mock.stop)

        def cli(self, *args):
            buf = io.StringIO()
            with contextlib.redirect_stdout(buf):
                result = st.main([*map(str, args), "--json"])
            return result, json.loads(buf.getvalue())

        def waiter_peer(self):
            inbox, sent = queue.Queue(), queue.Queue()
            sock = Mock()
            reading = dc.threading.Event()
            self.addCleanup(inbox.put, b"")

            def reply(rid, result):
                inbox.put((json.dumps({"id": rid, "ok": True, "result": result}) + "\n").encode("utf-8"))

            def send(data):
                req = json.loads(data)
                if req["cmd"] == "auth":
                    reply(req["id"], {"pid": os.getpid()})
                else:
                    sent.put(req)

            def recv(_size):
                if sock.recv.call_count > 1:
                    reading.set()
                data = inbox.get()
                if isinstance(data, OSError):
                    raise data
                return data

            sock.sendall.side_effect = send
            sock.recv.side_effect = recv
            with patch.object(dc.socket, "create_connection", return_value=sock):
                client = dc.DirectorClient("127.0.0.1", 1, "test token", timeout=2)

            def finish():
                try:
                    client.close()
                finally:
                    inbox.put(b"")  # The mock socket withholds EOF during local close.
                    client._reader.join(2)
                    self.assertFalse(client._reader.is_alive())

            self.addCleanup(finish)
            self.assertTrue(reading.wait(2))
            sock.sendall.reset_mock()
            return client, sock, inbox, sent, reply

        def test_request_failures_leave_other_waiter_alone(self):
            client, sock, _, sent, reply = self.waiter_peer()
            with concurrent.futures.ThreadPoolExecutor(max_workers=1) as pool:
                good = pool.submit(client.request, "good", timeout=5)
                rid = sent.get(timeout=2)["id"]
                with (patch.object(sock, "sendall", side_effect=OSError("send failed")),
                      self.assertRaisesRegex(dc.DirectorError, r"^failed: send failed:")):
                    client.request("send failure")
                with self.assertRaisesRegex(dc.DirectorError, r"^bad_args: request longer than"):
                    client.request("oversize", {"payload": "x" * dc.MAX_LINE})
                with self.assertRaises(TypeError):
                    client.request("unserializable", {"payload": object()})
                with (patch.object(dc.threading, "Event", return_value=Mock(wait=Mock(side_effect=KeyboardInterrupt))),
                      self.assertRaises(KeyboardInterrupt)):
                    client.request("interrupted", timeout=0)
                self.assertEqual(sent.get_nowait()["cmd"], "interrupted")
                self.assertTrue(sent.empty())
                with client._lock:
                    self.assertEqual(list(client._waiters), [rid])
                reply(rid, "kept")
                self.assertEqual(good.result(timeout=2)["result"], "kept")
            self.assertEqual(client._waiters, {})

        def test_request_close_during_encoding_prevents_send(self):
            client, sock, _, _, _ = self.waiter_peer()
            dumps = json.dumps

            def encode(*args, **kwargs):
                client.close()
                return dumps(*args, **kwargs)

            with (patch.object(dc.json, "dumps", side_effect=encode),
                  self.assertRaisesRegex(dc.DirectorError, r"^failed: connection closed$")):
                client.request("closing", timeout=0)
            sock.sendall.assert_not_called()
            self.assertEqual(client._waiters, {})

        def test_request_close_wakes_waiters_without_eof(self):
            client, sock, _, sent, _ = self.waiter_peer()
            with concurrent.futures.ThreadPoolExecutor(max_workers=2) as pool:
                pending = [pool.submit(client.request, cmd, timeout=5) for cmd in ("first", "second")]
                for _ in pending:
                    sent.get(timeout=2)
                client.close()
                client.close()
                for request in pending:
                    self.assertEqual(request.result(timeout=2), {"ok": False, "error": {"code": "failed", "msg": "connection closed"}})
            self.assertTrue(client._reader.is_alive())
            self.assertEqual(client._waiters, {})
            sock.shutdown.assert_called_once_with(socket.SHUT_RDWR)
            sock.close.assert_called_once()
            sock.sendall.reset_mock()
            with self.assertRaisesRegex(dc.DirectorError, r"^failed: connection closed$"):
                client.request("closed", {"payload": object()}, timeout=0)
            sock.sendall.assert_not_called()

        def test_request_reader_exit_wakes_waiter_and_closes_socket(self):
            for end in (b"", OSError("receive failed")):
                with self.subTest(end=end):
                    client, sock, inbox, sent, _ = self.waiter_peer()
                    with concurrent.futures.ThreadPoolExecutor(max_workers=1) as pool:
                        pending = pool.submit(client.request, "pending", timeout=5)
                        sent.get(timeout=2)
                        inbox.put(end)
                        self.assertEqual(pending.result(timeout=2)["error"]["code"], "failed")
                    client._reader.join(2)
                    self.assertFalse(client._reader.is_alive())
                    self.assertEqual(client._waiters, {})
                    sock.close.assert_called_once()
                    sock.sendall.reset_mock()
                    with self.assertRaisesRegex(dc.DirectorError, r"^failed: connection closed$"):
                        client.request("closed", timeout=0)
                    sock.sendall.assert_not_called()

        def check_event_waiters_close(self, disconnect):
            client, _, inbox, _, _ = self.waiter_peer()
            entered = queue.Queue()
            waiting = dc.threading.local()
            condition_wait = dc.threading.Condition.wait

            def observe_wait(condition, timeout=None):
                if getattr(waiting, "for_event", False):
                    entered.put(None)
                return condition_wait(condition, timeout)

            def wait_for_event():
                waiting.for_event = True
                return client.wait_event("take.done", timeout=4)

            with (patch.object(dc.threading.Condition, "wait", observe_wait),
                  concurrent.futures.ThreadPoolExecutor(max_workers=2) as pool):
                pending = [pool.submit(wait_for_event) for _ in range(2)]
                for _ in pending:
                    entered.get(timeout=2)
                if disconnect is None:
                    client.close()
                else:
                    inbox.put(disconnect)
                for event in pending:
                    with self.assertRaisesRegex(dc.DirectorError, r"^failed: connection closed$"):
                        event.result(timeout=2)

        def test_event_waiters_wake_on_local_close(self):
            self.check_event_waiters_close(None)

        def test_event_waiters_wake_on_peer_eof(self):
            self.check_event_waiters_close(b"")

        def test_event_waiters_wake_on_receive_failure(self):
            self.check_event_waiters_close(OSError("receive failed"))

        def test_channel_reports_event_disconnect(self):
            client, _, _, _, _ = self.waiter_peer()
            channel = st.Channel.__new__(st.Channel)
            channel.dc = client
            self.assertIsNone(channel.wait_event("take.done", timeout=0))
            client.close()
            with self.assertRaisesRegex(st.ToolError, "connection closed"):
                channel.wait_event("take.done", timeout=0)

        def test_event_sent_before_eof_is_available_after_close(self):
            client, _, inbox, _, _ = self.waiter_peer()
            event = {"event": "take.done", "state": "complete"}
            inbox.put((json.dumps(event) + "\n").encode("utf-8"))
            inbox.put(b"")
            client._reader.join(2)
            self.assertFalse(client._reader.is_alive())
            self.assertEqual(client.wait_event("take.done", timeout=2), event)
            self.assertEqual(list(client.events(timeout=2)), [])

        def test_scheduled_still_names_match_game(self):
            self.mock.fixed = True
            self.mock.fps = 32.0
            for times, reason in (([0.03125, 0.03125], "same PNG millisecond"),
                                  ([0.075, 0.060], "same fixed step")):
                with self.subTest(times=times):
                    reply = self.mock._cmd_shot_schedule({"dir": "shots", "times": times}, {})
                    self.assertEqual(reply.get("error", {}).get("code"), "bad_args")
                    self.assertIn(reason, reply["error"]["msg"])
                    self.assertEqual(self.mock.schedule, [])
            reply = self.mock._cmd_shot_schedule({"dir": "shots", "times": [0.125, 0.03125, 0.0625]}, {})
            self.assertTrue(reply["ok"])
            self.assertEqual([path.name for _, path, _, _ in self.mock.schedule],
                             ["t000031-0001.png", "t000063-0002.png", "t000125-0003.png"])

        def test_preview_duplicate_schedule_times(self):
            preview = st.load_preview()
            first, second = self.root / "first.png", self.root / "second.png"
            first.write_bytes(b"first")
            second.write_bytes(b"second")
            events = iter([
                {"event": "shot.done", "index": 2, "t": 1.234, "ok": True, "path": str(second)},
                {"event": "shot.done", "index": 1, "t": 1.234, "ok": True, "path": str(first)},
            ])
            channel = Mock()
            channel.wait_event.side_effect = lambda *args, **kwargs: next(events, None)
            model = Mock()
            model.subject_at.return_value = "car"
            out = self.root / "preview"
            gather = preview.Gather(channel, model, None, {}, None, self.root, out / "shots", (1, 1), "duplicates")
            times = [{"t": 1.234, "kind": "key", "line": 1, "text": "first"},
                     {"t": 1.234, "kind": "cut", "line": 2, "text": "second"}]
            shots = gather.schedule_all(times, "", 0.05)
            self.assertTrue(all(shot["file"] for shot in shots))
            self.assertEqual([(out / shot["file"]).read_bytes() for shot in shots], [b"first", b"second"])

        def test_request_timeout_ignores_late_reply(self):
            client, _, _, sent, reply = self.waiter_peer()
            with self.assertRaisesRegex(dc.DirectorError, r"^timeout: no reply to expired"):
                client.request("expired", timeout=0)
            self.assertEqual(client._waiters, {})
            expired = sent.get_nowait()["id"]
            with concurrent.futures.ThreadPoolExecutor(max_workers=1) as pool:
                pending = pool.submit(client.request, "next", timeout=5)
                rid = sent.get(timeout=2)["id"]
                reply(expired, "late")
                reply(rid, "current")
                self.assertEqual(pending.result(timeout=2)["result"], "current")

        def test_request_published_reply_wins_at_timeout_boundary(self):
            client, _, _, sent, reply = self.waiter_peer()
            event = dc.threading.Event()

            def wait(_timeout):
                reply(sent.get_nowait()["id"], "on the boundary")
                self.assertTrue(event.wait(2))
                return False  # The wait expired just before the reply was published.

            with patch.object(dc.threading, "Event", return_value=Mock(wait=wait, set=event.set)):
                self.assertEqual(client.request("boundary", timeout=0)["result"], "on the boundary")
            self.assertEqual(client._waiters, {})

        def test_concurrent_requests_keep_their_replies(self):
            with dc.DirectorClient("127.0.0.1", self.mock.port, self.mock.token) as client:
                with concurrent.futures.ThreadPoolExecutor(max_workers=8) as pool:
                    replies = list(pool.map(lambda _: client.request("ping", timeout=5), range(32)))
                self.assertTrue(all(reply.get("ok") for reply in replies))
                self.assertEqual(len({reply["id"] for reply in replies}), len(replies))
                self.assertEqual(client._waiters, {})

        def test_find_and_attach(self):
            self.mock.write_info(self.path)
            rc, found = self.cli("slots", "--game-dir", self.game_dir, "--attach", self.path)
            self.assertEqual(rc, 0)
            self.assertEqual([item["info"] for item in found["slots"]], [str(self.path)])
            self.assertTrue(found["slots"][0]["alive"])
            self.assertNotIn(self.mock.token, str(found))
            for opts in (["--game-dir", self.game_dir], ["--attach", self.game_dir], ["--attach", self.path]):
                self.assertEqual(self.cli("cmd", "help", *opts)[0], 0)
            with patch.object(st.Path, "cwd", return_value=self.game_dir):
                self.assertEqual(self.cli("cmd", "help")[0], 0)

        def test_ambiguous_and_stale(self):
            self.mock.write_info(self.path)
            second = self.root / "director.json"
            self.mock.write_info(second)
            with patch.object(st.Path, "cwd", return_value=self.root):
                self.assertEqual(self.cli("cmd", "help", "--game-dir", self.game_dir)[0], st.EXIT_USAGE)
                receipt = self.mock.info()
                second.write_text(json.dumps(dict(receipt, pid=0)), encoding="utf-8")
                self.assertEqual(self.cli("cmd", "help", "--game-dir", self.game_dir)[0], 0)
                self.assertEqual(self.cli("cmd", "help", "--attach", second)[0], st.EXIT_ENV)

        def test_launch_argv_and_identity(self):
            exe = self.game_dir / "larecomp.exe"
            exe.touch()
            proc = Mock(pid=os.getpid())
            proc.poll.return_value = None
            scene = st.resolve_scene("orbit-reveal")
            ffmpeg = self.game_dir / "ffmpeg.exe"
            ffmpeg.touch()

            def start(*args, **kwargs):
                self.mock.write_info(self.path)
                return proc

            with patch.object(st.subprocess, "Popen", side_effect=start) as popen:
                rc, receipt = self.cli("launch", "--exe", exe, "--scene", scene, "--ffmpeg", ffmpeg)
                self.assertEqual(rc, 0)
                work = self.game_dir / "director-work"
                self.assertEqual(popen.call_args.args[0], [
                    str(exe), "--mcla_director=true", f"--mcla_director_info={self.path}",
                    f"--mcla_director_root={work}", f"--mcla_capture_dir={work / 'captures'}",
                    f"--mcla_scene={scene}", f"--mcla_capture_ffmpeg={ffmpeg}",
                ])
                self.assertEqual(popen.call_args.kwargs["cwd"], self.game_dir)
                self.assertEqual(receipt["info"], str(self.path))
                self.assertFalse(proc.terminate.called)
                self.assertEqual(self.cli("launch", "--exe", exe)[0], st.EXIT_USAGE)
                popen.assert_called_once()

        def test_launch_refuses_wrong_pid_and_cleans_up(self):
            exe = self.game_dir / "larecomp.exe"
            exe.touch()
            proc = Mock(pid=os.getpid() + 1)
            proc.poll.return_value = None

            def start(*args, **kwargs):
                self.mock.write_info(self.path)
                return proc

            with patch.object(st.subprocess, "Popen", side_effect=start):
                rc, result = self.cli("launch", "--exe", exe, "--timeout-s", "0.01")
            self.assertEqual(rc, st.EXIT_ENV)
            self.assertEqual(result["error"]["code"], "timeout")
            proc.terminate.assert_called_once()

        def test_launch_explicit_roots(self):
            exe = self.game_dir / "larecomp.exe"
            exe.touch()
            game_data = self.root / "Game data \u00e9"
            user_data = self.root / "User data \u96ea"
            config = user_data / "Test settings.toml"
            game_data.mkdir()
            user_data.mkdir()
            config.touch()
            self.addCleanup(os.chdir, Path.cwd())
            os.chdir(self.root)
            proc = Mock(pid=os.getpid())
            proc.poll.return_value = None

            def start(*_args, **_kwargs):
                self.mock.write_info(self.path)
                return proc

            with patch.object(st.subprocess, "Popen", side_effect=start) as popen:
                rc, receipt = self.cli("launch", "--exe", exe, "--game-data-root", game_data.name,
                                       "--user-data-root", user_data, "--config-file", config.relative_to(self.root))
            self.assertEqual(rc, st.EXIT_OK, receipt)
            self.assertEqual(popen.call_args.args[0][-3:], [f"--game_data_root={game_data}",
                                                           f"--user_data_root={user_data}", f"--config_file={config}"])

        def test_launch_explicit_info_file(self):
            exe = self.game_dir / "larecomp.exe"
            exe.touch()
            self.mock.write_info(self.path)
            default = self.path.read_bytes()
            self.addCleanup(os.chdir, Path.cwd())
            os.chdir(self.root)
            path = self.root / "Chosen connection \u96ea.json"
            proc = Mock(pid=os.getpid())
            proc.poll.return_value = None

            def start(argv, **_kwargs):
                self.assertIn(f"--mcla_director_info={path}", argv)
                self.mock.write_info(path)
                return proc

            with patch.object(st.subprocess, "Popen", side_effect=start) as popen:
                rc, receipt = self.cli("launch", "--exe", exe, "--info-file", path.name)
                self.assertEqual(rc, st.EXIT_OK, receipt)
                self.assertEqual(receipt["info"], str(path))
                self.assertEqual(receipt["pid"], proc.pid)
                self.assertEqual(self.cli("cmd", "help", "--attach", receipt["info"])[0], st.EXIT_OK)
                for owned_or_directory in (path, self.root):
                    self.assertEqual(self.cli("launch", "--exe", exe, "--info-file", owned_or_directory)[0], st.EXIT_USAGE)
                popen.assert_called_once()
            self.assertEqual(self.path.read_bytes(), default)
            proc.terminate.assert_not_called()

        def test_launch_requires_fresh_token(self):
            exe = self.game_dir / "larecomp.exe"
            exe.touch()
            proc = Mock(pid=os.getpid())
            proc.poll.return_value = None
            self.mock.write_info(self.path)
            with (patch.object(st.subprocess, "Popen", return_value=proc) as popen,
                  patch.object(dc, "pid_alive", side_effect=lambda pid: popen.called and pid == proc.pid)):
                rc, result = self.cli("launch", "--exe", exe, "--timeout-s", "0.01")
            self.assertEqual(rc, st.EXIT_ENV, result)
            self.assertEqual(result["error"]["code"], "timeout")
            proc.terminate.assert_called_once()

            previous = self.mock.info() | {"token": "previous session"}
            self.path.write_text(json.dumps(previous), encoding="utf-8")
            proc.reset_mock()

            def publish(*_args, **_kwargs):
                self.mock.write_info(self.path)
                return proc

            with (patch.object(st.subprocess, "Popen", side_effect=publish) as popen,
                  patch.object(dc, "pid_alive", side_effect=lambda pid: popen.called and pid == proc.pid)):
                rc, result = self.cli("launch", "--exe", exe, "--timeout-s", "0.01")
            self.assertEqual(rc, st.EXIT_OK, result)
            proc.terminate.assert_not_called()

        def test_launch_requires_hello_pid(self):
            exe = self.game_dir / "larecomp.exe"
            exe.touch()
            proc = Mock(pid=os.getpid() + 1)
            proc.poll.return_value = None

            def start(*_args, **_kwargs):
                info = self.mock.info() | {"pid": proc.pid}
                self.path.write_text(json.dumps(info), encoding="utf-8")
                return proc

            with (patch.object(st.subprocess, "Popen", side_effect=start), patch.object(dc, "pid_alive", return_value=True)):
                rc, result = self.cli("launch", "--exe", exe)
            self.assertEqual(rc, st.EXIT_ENV, result)
            self.assertEqual(result["error"]["code"], "no_game")
            self.assertIn("hello PID does not match", result["error"]["msg"])
            proc.terminate.assert_called_once()

        def test_launch_refuses_invalid_roots(self):
            exe = self.game_dir / "larecomp.exe"
            exe.touch()
            with patch.object(st.subprocess, "Popen") as popen:
                for option, wrong_kind in (("--game-data-root", exe), ("--user-data-root", exe), ("--config-file", self.root)):
                    for path in (wrong_kind, self.root / "missing"):
                        with self.subTest(option=option, path=path):
                            rc, receipt = self.cli("launch", "--exe", exe, option, path)
                            self.assertEqual(rc, st.EXIT_USAGE, receipt)
                            self.assertEqual(receipt["error"]["code"], "not_found")
                    with self.subTest(option=option, path=""), contextlib.redirect_stderr(io.StringIO()) as err:
                        with self.assertRaises(SystemExit):
                            self.cli("launch", "--exe", exe, option, "")
                        self.assertIn("expected a non-empty path", err.getvalue())
                popen.assert_not_called()
            self.assertFalse((self.game_dir / "director-work").exists())

        def test_launch_reports_exit(self):
            exe = self.game_dir / "larecomp.exe"
            exe.touch()
            proc = Mock()
            proc.poll.return_value = 7
            with patch.object(st.subprocess, "Popen", return_value=proc):
                rc, result = self.cli("launch", "--exe", exe)
            self.assertEqual(rc, st.EXIT_ENV)
            self.assertIn("code 7", result["error"]["msg"])
            proc.terminate.assert_not_called()

        def test_stage_preserves_relative_dependencies(self):
            scene = self.root / "camera.scene"
            scene.write_text(
                'scene test\ncam 0 rig flyby path "my roads/example" up 2 yaw 0 pitch 0\n'
                'at 1 capture fps 60\nend 3\n', encoding="utf-8")
            route = self.root / "routes" / "my roads" / "example.route"
            route.parent.mkdir(parents=True)
            route.write_text("0,0,8,0\n10,0,8,0\n", encoding="utf-8")
            draft = scene.read_text(encoding="utf-8")
            lint = st.lint_one(scene, no_src=True, text=draft)
            self.assertEqual(lint["errors"], 0, lint["diagnostics"])
            stage = self.root / "staged"
            stage.mkdir()
            scene.write_text("scene newer\nend 4\n", encoding="utf-8")
            copied, captures = st.stage_scene(scene, stage, draft, lint["_scene"])
            self.assertEqual(captures, [3])
            self.assertIn("# [scene_tool] at 1 capture", copied.read_text(encoding="utf-8"))
            self.assertEqual((stage / route.relative_to(self.root)).read_bytes(), route.read_bytes())

        def test_new_recipe_copies_spots_and_paths(self):
            custom = self.root / "spots.txt"
            custom.write_text("own-spot 10 1 10 0", encoding="utf-8")
            self.assertEqual(self.cli("new", "my.shot", "--recipe", "chase", "--dir", self.root)[0], 0)
            self.assertIn("own-spot", custom.read_text(encoding="utf-8"))
            self.assertEqual(self.cli("lint", self.root / "my.shot", "--strict")[0], 0)

        def test_lint_reads_the_settings_manifest(self):
            manifest = self.root / "settings" / "generated" / "manifest.json"
            manifest.parent.mkdir(parents=True)
            manifest.write_text(json.dumps({
                "sample": {"type": "f64", "traits": ["rex::Range{0, 5}", "rex::kDebugOnly"]},
                "mode": {"type": "std::string", "traits": ['rex::Allowed("a", "b")', "rex::kRequiresRestart"]},
            }), encoding="utf-8")
            sc = st.scene_check_module()
            settings = sc.scan_cvars(self.root)
            self.assertEqual((settings["sample"].lo, settings["sample"].hi, settings["sample"].debug_only), (0, 5, True))
            self.assertEqual((settings["mode"].allowed, settings["mode"].lifecycle), (["a", "b"], "kRequiresRestart"))
            self.assertTrue(sc.lint("scene sample\nat 0 set sample 6\nend 1\n", settings).diags)

        def test_atlas_output_and_archive_key(self):
            atlas = st.atlas_module()
            self.assertFalse(atlas.ATLAS_ROOT.is_relative_to(st.HERE.parents[1]))
            self.assertEqual(atlas.output_root(self.root), self.root)
            with self.assertRaises(ValueError):
                atlas.output_root(st.HERE)
            game = st.load_module(st.HERE / "atlas_game.py", "atlas_game_test")
            self.assertEqual(len(game.find_rpf_key()), 32)

    suite = unittest.defaultTestLoader.loadTestsFromTestCase(SessionTests)
    return unittest.TextTestRunner(verbosity=2).run(suite).wasSuccessful()


def run(st):
    dc = st.director_client_module()
    scene_run = st.load_module(st.SCENE_RUN, "scene_run_mod")
    take_diff = st.load_module(st.TAKE_DIFF, "take_diff")
    atlas = st.atlas_module()
    game = st.load_module(st.HERE / "atlas_game.py", "atlas_game")
    offline = (st.scene_check_module().selftest, atlas._selftest, game._selftest, scene_run.selftest, take_diff.selftest)
    outcomes = []
    for check in offline:
        print(f"\n{check.__module__}")
        outcomes.append(check() == 0)
    results = st.selftest_tool()
    with test_transport(dc):
        outcomes.append(dc._selftest() == 0)
        outcomes.append(session_suite(st, dc))
        results += st.load_preview().selftest()
    skipped = failed = 0
    for label, ok, detail in results:
        if label.startswith("SKIP"):
            skipped += 1
            print(label)
            continue
        print(("PASS " if ok else "FAIL ") + label + (f": {detail}" if not ok and detail else ""))
        failed += not ok
    print(f"scene tool and preview: {len(results) - skipped} checks, {failed} failed, {skipped} skipped")
    return int(failed != 0 or not all(outcomes))
