"""Unpack a server download and start each program on 127.0.0.1 only.

Usage: python smoke.py --archive FILE --version 1.0.3 --work EMPTY_DIR

The relay runs first without a settings file (it must say it is unlisted), then
with the example copied to server.toml. Each program must answer its status,
and stop on Ctrl+C with exit code 0. Nothing is announced to any server list.
"""

from __future__ import annotations

import argparse
import json
import shutil
import signal
import socket
import subprocess
import sys
import tarfile
import time
import urllib.request
import zipfile
from pathlib import Path

WINDOWS = sys.platform == "win32"
# A console of its own takes the Ctrl+C, so this script never gets it.
SEND_CTRL_C = (
    "import ctypes,sys\n"
    "k=ctypes.windll.kernel32\n"
    "k.FreeConsole()\n"
    "assert k.AttachConsole(int(sys.argv[1]))\n"
    "k.SetConsoleCtrlHandler(None,True)\n"
    "assert k.GenerateConsoleCtrlEvent(0,0)\n"
)
STARTER = (
    "import ctypes,signal,subprocess,sys\n"
    "ctypes.windll.kernel32.SetConsoleCtrlHandler(None,False)\n"
    "p=subprocess.Popen(sys.argv[1:])\n"
    "signal.signal(signal.SIGINT,signal.SIG_IGN)\n"
    "sys.exit(p.wait())\n"
)


def free_port(*extra: int) -> int:
    """A port whose number (and number + extra) is free on 127.0.0.1, UDP and TCP."""
    for port in range(41000, 42000, 7):
        sockets = []
        try:
            for number in (port, *(port + e for e in extra)):
                for kind in (socket.SOCK_DGRAM, socket.SOCK_STREAM):
                    s = socket.socket(socket.AF_INET, kind)
                    sockets.append(s)
                    s.bind(("127.0.0.1", number))
            return port
        except OSError:
            continue
        finally:
            for s in sockets:
                s.close()
    sys.exit("no free port")


def fetch(url: str) -> str:
    opener = urllib.request.build_opener(urllib.request.ProxyHandler({}))
    with opener.open(url, timeout=3) as reply:
        return reply.read().decode("utf-8", "replace")


def start(program: Path, port: int, log: Path) -> subprocess.Popen:
    command = [str(program), "--bind", "127.0.0.1", "--port", str(port)]
    flags = 0
    if WINDOWS:
        # The starter turns Ctrl+C back on in case whoever started this script
        # had it off; the program inherits that and the starter's console.
        command = [sys.executable, "-c", STARTER, *command]
        flags = subprocess.CREATE_NO_WINDOW
    with open(log, "wb") as out:
        return subprocess.Popen(command, stdout=out, stderr=subprocess.STDOUT,
                                stdin=subprocess.DEVNULL, cwd=program.parent, creationflags=flags)


def stop(process: subprocess.Popen) -> int:
    if WINDOWS:
        subprocess.run([sys.executable, "-c", SEND_CTRL_C, str(process.pid)], check=True,
                       creationflags=subprocess.CREATE_NO_WINDOW)
    else:
        process.send_signal(signal.SIGINT)
    return process.wait(timeout=20)


def serve(program: Path, port: int, url: str, log: Path, meanwhile=None) -> tuple[str, str]:
    process = start(program, port, log)
    try:
        for _ in range(100):
            if process.poll() is not None:
                sys.exit(f"{program.name} exited {process.returncode}:\n{log.read_text(errors='replace')}")
            try:
                body = fetch(url)
                break
            except OSError:
                time.sleep(0.1)
        else:
            sys.exit(f"{program.name}: no answer from {url}\n{log.read_text(errors='replace')}")
        if meanwhile:
            meanwhile(process)
        code = stop(process)
    finally:
        if process.poll() is None:
            process.kill()
            process.wait()
    text = log.read_text(errors="replace")
    if code != 0:
        sys.exit(f"{program.name}: exit code {code} on Ctrl+C\n{text}")
    return body, text


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--archive", required=True)
    parser.add_argument("--version", required=True)
    parser.add_argument("--work", required=True)
    args = parser.parse_args()
    work = Path(args.work).resolve() / "unpacked here"
    work.mkdir(parents=True)  # refuses a folder that was used before
    archive = Path(args.archive)
    if archive.suffix == ".zip":
        with zipfile.ZipFile(archive) as z:
            z.extractall(work)
    else:
        with tarfile.open(archive) as t:
            t.extractall(work, filter="data") if hasattr(tarfile, "data_filter") else t.extractall(work)
    [folder] = work.iterdir()
    suffix = ".exe" if WINDOWS else ""
    logs = work.parent

    relay = folder / f"larecomp_relay_server{suffix}"
    port = free_port(1)
    status_url = f"http://127.0.0.1:{port + 1}/status"
    for name in ("first", "example"):
        if name == "example":
            shutil.copyfile(folder / "server.toml.example", folder / "server.toml")
        body, log = serve(relay, port, status_url, logs / f"relay-{name}.log")
        status = json.loads(body)
        assert status["version"] == args.version, body
        assert "unlisted (no master in server.toml)" in log, log
        assert "master announce: sending" not in log, log
        assert f"listening on 127.0.0.1:{port}" in log, log
        print(f"relay ({name} start): {body}")

    for program, path in (("larecomp_master_server", "/status"), ("larecomp_rmr_server", "/rmr/v1")):
        port = free_port()
        body, log = serve(folder / (program + suffix), port, f"http://127.0.0.1:{port}{path}",
                          logs / f"{program}.log")
        assert args.version in body or args.version in log, body + log
        print(f"{program}: answered {body.strip()[:300]}")
    print("SMOKE PASS")
    return 0


if __name__ == "__main__":
    sys.exit(main())
