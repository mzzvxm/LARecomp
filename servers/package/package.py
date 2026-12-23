"""Pack the built online servers into the download for one platform.

Usage: python package.py --platform windows|linux --version 1.0.0
           --source CHECKOUT --bin-dir BUILD_DIR --out-dir DIR

CHECKOUT is the checkout the programs were built from (the licences come from
it). README.txt and the example settings are taken from the checkout of this
script. The script refuses programs that need more than a clean system has, then writes the
archive and its .sha256 file. The same inputs give the same archive bytes.
"""

from __future__ import annotations

import argparse
import datetime as dt
import gzip
import hashlib
import io
import re
import shutil
import subprocess
import sys
import tarfile
import zipfile
from pathlib import Path

PROGRAMS = ("larecomp_relay_server", "larecomp_master_server", "larecomp_rmr_server")
# Ubuntu 22.04 has glibc 2.35, Debian 12 has 2.36.
GLIBC_LIMIT = (2, 35)
# Imports that need a redistributable or a toolchain's own runtime.
BAD_DLL = re.compile(r"(vcruntime|msvcp|msvcr\d|ucrtbase|api-ms-win-crt|concrt|libc\+\+|libstdc\+\+|libgcc|libwinpthread)", re.IGNORECASE)
# Debian and Ubuntu ship the licence of the linked-in C++ libraries, with the
# runtime library exception, in one of these.
GCC_COPYRIGHT = ("/usr/share/doc/gcc-12-base/copyright", "/usr/share/doc/libstdc++6/copyright")
MSVC_NOTE = """The Windows programs include the Microsoft Visual C++ runtime library, linked
in under the redistribution terms of Microsoft Visual Studio.
"""


def run(*command: str) -> str:
    return subprocess.run(command, check=True, capture_output=True, text=True).stdout


def check_windows(path: Path, readobj: str) -> str:
    dlls = re.findall(r"^\s*Name:\s*(\S+\.dll)\s*$", run(readobj, "--coff-imports", str(path)), re.MULTILINE | re.IGNORECASE)
    if not dlls:
        sys.exit(f"{path.name}: no imports read")
    bad = [name for name in dlls if BAD_DLL.search(name)]
    if bad:
        sys.exit(f"{path.name}: needs a redistributable: {', '.join(bad)}")
    return f"{path.name}: imports {', '.join(sorted(dlls, key=str.lower))}"


def check_linux(path: Path) -> str:
    needed = re.findall(r"\(NEEDED\).*\[(.+?)\]", run("readelf", "-d", "-W", str(path)))
    bad = [name for name in needed if name.startswith(("libstdc++", "libgcc", "libc++"))]
    if not needed or bad:
        sys.exit(f"{path.name}: unexpected libraries: {needed}")
    versions = [tuple(map(int, v.split("."))) for v in
                re.findall(r"GLIBC_(\d+(?:\.\d+)+)", run("readelf", "-V", "-W", str(path)))]
    if not versions:
        sys.exit(f"{path.name}: no GLIBC version read")
    newest = max(versions)
    text = ".".join(map(str, newest))
    if newest > GLIBC_LIMIT:
        sys.exit(f"{path.name}: needs GLIBC {text}, more than {'.'.join(map(str, GLIBC_LIMIT))}")
    return f"{path.name}: needs GLIBC {text}; libraries {', '.join(needed)}"


def text_bytes(text: str, windows: bool) -> bytes:
    text = text.replace("\r\n", "\n")
    return (text.replace("\n", "\r\n") if windows else text).encode("utf-8")


def collect(args: argparse.Namespace, commit: str) -> list[tuple[str, bytes, int]]:
    windows = args.platform == "windows"
    source = Path(args.source)
    here = Path(__file__).resolve().parent

    def text(path: Path) -> bytes:
        return text_bytes(path.read_text(encoding="utf-8"), windows)

    readme = (here / "README.txt").read_text(encoding="utf-8").replace("{VERSION}", args.version)
    entries = [
        ("README.txt", text_bytes(readme, windows), 0o644),
        ("SOURCE.txt", text_bytes(
            f"LARecomp online servers {args.version}, built from commit {commit}.\n"
            f"Source code: https://github.com/mzzvxm/LARecomp/tree/{commit}\n"
            "Build steps: servers/README.md there.\n", windows), 0o644),
        ("server.toml.example",
         text(here.parents[1] / "src/mc_engine/online/relay_server/server.toml.example"), 0o644),
        ("LICENSE", text(source / "LICENSE"), 0o644),
        ("LICENSE-ADDITIONAL-TERMS.md", text(source / "LICENSE-ADDITIONAL-TERMS.md"), 0o644),
        ("NOTICE", text(source / "NOTICE"), 0o644),
        ("licenses/monocypher.txt", text(source / "thirdparty/monocypher/LICENCE.md"), 0o644),
        ("licenses/sqlite.txt", text(source / "LICENSES/sqlite_public_domain.txt"), 0o644),
    ]
    if windows:
        entries.append(("licenses/microsoft-c-runtime.txt", text_bytes(MSVC_NOTE, windows), 0o644))
    else:
        found = [Path(p) for p in ([args.gcc_copyright] if args.gcc_copyright else GCC_COPYRIGHT)
                 if Path(p).is_file()]
        if not found:
            sys.exit("the licence of the GCC runtime libraries was not found (--gcc-copyright)")
        entries.append(("licenses/gcc-runtime-libraries.txt", text(found[0]), 0o644))
    readobj = ""
    if windows:
        readobj = args.readobj or shutil.which("llvm-readobj") or ""
        if not readobj:
            sys.exit("llvm-readobj was not found (--readobj)")
    for name in PROGRAMS:
        path = Path(args.bin_dir) / (name + (".exe" if windows else ""))
        print(check_windows(path, readobj) if windows else check_linux(path))
        entries.append((path.name, path.read_bytes(), 0o755))
    return sorted(entries)


def write_zip(out: Path, top: str, entries: list[tuple[str, bytes, int]], when: int) -> None:
    stamp = dt.datetime.fromtimestamp(when, dt.UTC).timetuple()[:6]
    with zipfile.ZipFile(out, "w") as archive:
        for name, data, mode in entries:
            info = zipfile.ZipInfo(f"{top}/{name}", stamp)
            info.create_system = 3
            info.external_attr = (0o100000 | mode) << 16
            info.compress_type = zipfile.ZIP_DEFLATED
            archive.writestr(info, data)


def write_tar(out: Path, top: str, entries: list[tuple[str, bytes, int]], when: int) -> None:
    def info(name: str, mode: int) -> tarfile.TarInfo:
        item = tarfile.TarInfo(name)
        item.mode, item.mtime, item.uname, item.gname = mode, when, "root", "root"
        return item

    folders = {top} | {f"{top}/{n.rsplit('/', 1)[0]}" for n, _, _ in entries if "/" in n}
    buffer = io.BytesIO()
    with tarfile.open(fileobj=buffer, mode="w", format=tarfile.USTAR_FORMAT) as archive:
        for folder in sorted(folders):
            item = info(folder, 0o755)
            item.type = tarfile.DIRTYPE
            archive.addfile(item)
        for name, data, mode in entries:
            item = info(f"{top}/{name}", mode)
            item.size = len(data)
            archive.addfile(item, io.BytesIO(data))
    with open(out, "wb") as raw, gzip.GzipFile(filename="", mode="wb", fileobj=raw, mtime=0) as packed:
        packed.write(buffer.getvalue())


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--platform", choices=("windows", "linux"), required=True)
    parser.add_argument("--version", required=True)
    parser.add_argument("--source", required=True)
    parser.add_argument("--bin-dir", required=True)
    parser.add_argument("--out-dir", required=True)
    parser.add_argument("--readobj", help="llvm-readobj (Windows)")
    parser.add_argument("--gcc-copyright", help="licence file of the GCC runtime (Linux)")
    args = parser.parse_args(argv)
    if not re.fullmatch(r"[0-9A-Za-z][0-9A-Za-z._-]{0,39}", args.version):
        sys.exit("the version may hold letters, digits, dots, dashes and underscores")

    commit = run("git", "-C", args.source, "rev-parse", "HEAD").strip()
    when = int(run("git", "-C", args.source, "log", "-1", "--format=%ct").strip())
    windows = args.platform == "windows"
    top = f"LARecomp-Servers-{args.version}-{'Windows' if windows else 'Linux'}-x64"
    entries = collect(args, commit)
    out_dir = Path(args.out_dir)
    out_dir.mkdir(parents=True, exist_ok=True)
    out = out_dir / (top + (".zip" if windows else ".tar.gz"))
    (write_zip if windows else write_tar)(out, top, entries, when)
    digest = hashlib.sha256(out.read_bytes()).hexdigest()
    (out_dir / (out.name + ".sha256")).write_bytes(f"{digest}  {out.name}\n".encode())
    print(f"{out}\nsha256 {digest}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
