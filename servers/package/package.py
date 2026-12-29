"""Pack the built online servers into the download for one platform.

Usage: python package.py --platform windows|linux --version 1.0.3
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
import struct
import subprocess
import sys
import tarfile
import zipfile
from pathlib import Path

PROGRAMS = ("larecomp_relay_server", "larecomp_master_server", "larecomp_rmr_server")
DESCRIPTIONS = {
    "larecomp_relay_server": "LARecomp relay server",
    "larecomp_master_server": "LARecomp master server",
    "larecomp_rmr_server": "LARecomp Rate My Ride and leaderboards server",
}
COMPANY = "LARecomp Team"
PRODUCT = "LARecomp"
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


def version_numbers(version: str) -> tuple[int, int, int, int]:
    """The leading dotted digits of the version text, padded to four numbers."""
    match = re.match(r"^[0-9]+(?:\.[0-9]+)*", version)
    numbers = [int(part) for part in match.group(0).split(".")[:4]] if match else []
    if not numbers or max(numbers) > 65535:
        return (0, 0, 0, 0)
    numbers.extend([0] * (4 - len(numbers)))
    return (numbers[0], numbers[1], numbers[2], numbers[3])

def _utc(seconds: int) -> str:
    return dt.datetime.fromtimestamp(seconds, dt.UTC).strftime("%Y-%m-%d %H:%M:%S UTC")

def _u16(data: bytes, offset: int) -> int:
    return struct.unpack_from("<H", data, offset)[0]

def _u32(data: bytes, offset: int) -> int:
    return struct.unpack_from("<I", data, offset)[0]

def _rva_file_offset(rva: int, size: int, sections: list[tuple[int, int, int, int]]) -> int:
    for virtual_address, virtual_size, raw_offset, raw_size in sections:
        if virtual_address <= rva < virtual_address + virtual_size:
            delta = rva - virtual_address
            if delta + size <= raw_size:
                return raw_offset + delta
    raise ValueError(f"RVA 0x{rva:x} is outside the sections")

def _utf16_string(data: bytes, offset: int, end: int) -> tuple[str, int]:
    stop = offset
    while stop + 2 <= end and data[stop:stop + 2] != b"\0\0":
        stop += 2
    if stop + 2 > end:
        raise ValueError("unterminated version string")
    return data[offset:stop].decode("utf-16le", "replace"), stop + 2

def _version_block(data: bytes, offset: int, limit: int) -> tuple[str, bytes, list]:
    length, value_length, value_type = struct.unpack_from("<HHH", data, offset)
    end = offset + length
    if length < 6 or end > limit:
        raise ValueError("bad version block length")
    key, after_key = _utf16_string(data, offset + 6, end)
    pos = (after_key + 3) & ~3
    value_size = value_length * 2 if value_type == 1 else value_length
    value = data[pos:pos + value_size]
    pos = (pos + value_size + 3) & ~3
    children = []
    while pos + 6 <= end and _u16(data, pos):
        child = _version_block(data, pos, end)
        children.append(child)
        pos = (pos + _u16(data, pos) + 3) & ~3
    return key, value, children

def _read_version_info(data: bytes) -> tuple[dict[str, str], tuple]:
    key, value, children = _version_block(data, 0, len(data))
    if key != "VS_VERSION_INFO":
        raise ValueError("unexpected version block")
    fixed: tuple = (None, None)
    if len(value) >= 52:
        signature, _structure, file_ms, file_ls, product_ms, product_ls = struct.unpack_from("<6I", value)
        if signature == 0xFEEF04BD:
            fixed = ((file_ms >> 16, file_ms & 0xFFFF, file_ls >> 16, file_ls & 0xFFFF),
                     (product_ms >> 16, product_ms & 0xFFFF, product_ls >> 16, product_ls & 0xFFFF))
    strings: dict[str, str] = {}

    def walk(block: tuple) -> None:
        name, _value, children = block
        if name == "StringFileInfo":
            for table in children:
                for item in table[2]:
                    item_name, item_value, _ = item
                    strings[item_name] = item_value.decode("utf-16le", "replace").split("\0", 1)[0]
            return
        for child in children:
            walk(child)

    walk((key, value, children))
    return strings, fixed

def windows_details(path: Path) -> tuple[int, dict[str, str], tuple]:
    data = path.read_bytes()
    if len(data) < 0x40 or data[:2] != b"MZ":
        raise ValueError("not a Windows program")
    pe = _u32(data, 0x3C)
    if pe + 24 > len(data) or data[pe:pe + 4] != b"PE\0\0":
        raise ValueError("not a Windows program")
    timestamp = _u32(data, pe + 8)
    sections_count, optional_size = _u16(data, pe + 6), _u16(data, pe + 20)
    optional = pe + 24
    if optional + optional_size > len(data):
        raise ValueError("truncated optional header")
    magic = _u16(data, optional)
    if magic not in (0x10B, 0x20B):
        raise ValueError("unknown optional header")
    directories = optional + (96 if magic == 0x10B else 112)
    if directories + 24 > optional + optional_size:
        raise ValueError("no resource directory")
    resource_rva = _u32(data, directories + 16)
    resource_size = _u32(data, directories + 20)
    sections = []
    for index in range(sections_count):
        offset = optional + optional_size + index * 40
        if offset + 40 > len(data):
            raise ValueError("truncated section table")
        virtual_size, virtual_address, raw_size, raw_offset = struct.unpack_from("<4I", data, offset + 8)
        sections.append((virtual_address, max(virtual_size, raw_size), raw_offset, raw_size))
    if not resource_rva or not resource_size:
        return timestamp, {}, (None, None)
    root = _rva_file_offset(resource_rva, resource_size, sections)
    def entries(relative: int) -> list[tuple[int, int]]:
        at = root + relative
        if at + 16 > len(data):
            raise ValueError("truncated resource directory")
        named, ids = _u16(data, at + 12), _u16(data, at + 14)
        count = named + ids
        if at + 16 + count * 8 > len(data):
            raise ValueError("truncated resource directory")
        return [(_u32(data, at + 16 + i * 8), _u32(data, at + 20 + i * 8)) for i in range(count)]

    strings, fixed = {}, (None, None)
    for kind, kind_target in entries(0):
        if kind != 16 or not kind_target & 0x80000000:
            continue
        for _name, name_target in entries(kind_target & 0x7FFFFFFF):
            if not name_target & 0x80000000:
                continue
            for _language, language_target in entries(name_target & 0x7FFFFFFF):
                if language_target & 0x80000000:
                    continue
                entry = root + language_target
                if entry + 16 > len(data):
                    raise ValueError("truncated resource entry")
                data_rva, data_size = _u32(data, entry), _u32(data, entry + 4)
                data_offset = _rva_file_offset(data_rva, data_size, sections)
                parsed_strings, parsed_fixed = _read_version_info(data[data_offset:data_offset + data_size])
                strings.update(parsed_strings)
                fixed = parsed_fixed if fixed == (None, None) else fixed
    return timestamp, strings, fixed

def check_windows_details(path: Path, version: str, when: int) -> str:
    try:
        timestamp, strings, fixed = windows_details(path)
    except (OSError, ValueError, struct.error) as error:
        sys.exit(f"{path.name}: cannot read version details: {error}")
    if not strings and fixed == (None, None):
        sys.exit(f"{path.name}: no version details")
    required = ("CompanyName", "ProductName", "FileDescription", "FileVersion", "ProductVersion")
    missing = [key for key in required if not strings.get(key)]
    if missing:
        sys.exit(f"{path.name}: missing version details: {', '.join(missing)}")
    program = path.stem if path.suffix.lower() == ".exe" else path.name
    description = DESCRIPTIONS.get(program)
    if description is None:
        sys.exit(f"{path.name}: no expected description for this program")
    expected = {"CompanyName": COMPANY, "ProductName": PRODUCT, "FileDescription": description,
                "FileVersion": version, "ProductVersion": version}
    labels = {"CompanyName": "company", "ProductName": "product", "FileDescription": "description"}
    for key, want in expected.items():
        if strings[key] != want:
            sys.exit(f"{path.name}: {labels.get(key, key)} is {strings[key]!r}, expected {want!r}")
    numbers = version_numbers(version)
    if fixed != (numbers, numbers):
        sys.exit(f"{path.name}: version numbers are {fixed}, expected {(numbers, numbers)}")
    if timestamp != when:
        sys.exit(f"{path.name}: build date {_utc(timestamp)} does not match source commit time {_utc(when)}")
    return f"{path.name}: {description}, version {version}, built {_utc(when)}"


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


def collect(args: argparse.Namespace, commit: str, when: int) -> list[tuple[str, bytes, int]]:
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
        if windows:
            print(check_windows(path, readobj))
            print(check_windows_details(path, args.version, when))
        else:
            print(check_linux(path))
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
    entries = collect(args, commit, when)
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
