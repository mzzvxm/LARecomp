"""Check the Windows version and date check on small made-up programs."""
from __future__ import annotations

import struct
import sys
import tempfile
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import package

WHEN = 1700000000
FIXED_INFO = 0xFEEF04BD
def _pad4(data: bytes) -> bytes:
    return data + b"\0" * (-len(data) % 4)
def _block(key: str, value: bytes = b"", value_type: int = 0, children: bytes = b"") -> bytes:
    key_bytes = (key + "\0").encode("utf-16le")
    value_length = len(value) // 2 if value_type else len(value)
    body = key_bytes + b"\0" * (-(6 + len(key_bytes)) % 4) + value
    body += b"\0" * (-(6 + len(body)) % 4) + children
    total = 6 + len(body) + (-(6 + len(body)) % 4)
    return struct.pack("<HHH", total, value_length, value_type) + body + b"\0" * (total - 6 - len(body))
def _version_info(strings: dict[str, str], numbers: tuple[int, int, int, int]) -> bytes:
    ms, ls = (numbers[0] << 16) | numbers[1], (numbers[2] << 16) | numbers[3]
    fixed = struct.pack("<13I", FIXED_INFO, 0x00010000, ms, ls, ms, ls, 0x3F, 0, 0x40004, 1, 0, 0, 0)
    items = b"".join(_block(k, (v + "\0").encode("utf-16le"), value_type=1) for k, v in strings.items())
    table = _block("040904b0", children=items, value_type=1)
    info = _block("StringFileInfo", children=table, value_type=1)
    translation = _block("Translation", struct.pack("<HH", 0x409, 1200))
    var = _block("VarFileInfo", children=translation, value_type=1)
    return _block("VS_VERSION_INFO", fixed, children=info + var)
def _resource(version_data: bytes) -> bytes:
    header = struct.pack("<IIHHHH", 0, 0, 0, 0, 0, 1)
    tree = header + struct.pack("<II", 16, 0x80000000 | 24)
    tree += header + struct.pack("<II", 1, 0x80000000 | 48)
    tree += header + struct.pack("<II", 0x409, 72)
    return _pad4(tree + struct.pack("<4I", 0x1000 + 88, len(version_data), 1200, 0) + version_data)
def _program(version_data: bytes | None, timestamp: int = WHEN) -> bytes:
    resource = _resource(version_data) if version_data is not None else b""
    raw_size = len(resource) + (-len(resource)) % 0x200
    image = bytearray(0x80)
    image[:2] = b"MZ"
    struct.pack_into("<I", image, 0x3C, 0x80)
    image += b"PE\0\0" + struct.pack("<HHIIIHH", 0x8664, 1 if resource else 0, timestamp, 0, 0, 240, 0x22)
    optional = bytearray(240)
    struct.pack_into("<H", optional, 0, 0x20B)
    struct.pack_into("<I", optional, 108, 16)
    if resource:
        struct.pack_into("<II", optional, 112 + 16, 0x1000, len(resource))
    image += optional + b".rsrc\0\0\0" + struct.pack("<IIII", len(resource), 0x1000, raw_size, 0x200)
    image += b"\0" * (0x200 - len(image))
    return bytes(image + resource + b"\0" * (raw_size - len(resource)))
def _strings(**overrides: str) -> dict[str, str]:
    values = {"CompanyName": "LARecomp Team", "FileDescription": "LARecomp relay server", "FileVersion": "1.0.10",
              "InternalName": "larecomp_relay_server", "OriginalFilename": "larecomp_relay_server.exe",
              "ProductName": "LARecomp", "ProductVersion": "1.0.10"}
    values.update(overrides)
    return values

class PackageDetailsTest(unittest.TestCase):
    def setUp(self) -> None:
        self.temp = tempfile.TemporaryDirectory()
        self.addCleanup(self.temp.cleanup)
    def program(self, data: bytes, name: str = "larecomp_relay_server.exe") -> Path:
        path = Path(self.temp.name) / name
        path.write_bytes(data)
        return path
    def fails(self, data: bytes, expected: str) -> None:
        with self.assertRaises(SystemExit) as caught:
            package.check_windows_details(self.program(data), "1.0.10", WHEN)
        self.assertIn(expected, str(caught.exception))
    def test_version_numbers(self) -> None:
        self.assertEqual([package.version_numbers(v) for v in ("1.0.10", "2.3", "ebe0a5e95", "0.0.0-test", "70000.0.0")],
                         [(1, 0, 10, 0), (2, 3, 0, 0), (0, 0, 0, 0), (0, 0, 0, 0), (0, 0, 0, 0)])
    def test_accepts_details(self) -> None:
        for name, description in package.DESCRIPTIONS.items():
            with self.subTest(name=name):
                path = self.program(_program(_version_info(_strings(FileDescription=description), (1, 0, 10, 0))),
                                    name + ".exe")
                self.assertIn("version 1.0.10", package.check_windows_details(path, "1.0.10", WHEN))
        strings = _strings(FileVersion="ebe0a5e95", ProductVersion="ebe0a5e95")
        path = self.program(_program(_version_info(strings, (0, 0, 0, 0))))
        self.assertIn("ebe0a5e95", package.check_windows_details(path, "ebe0a5e95", WHEN))
    def test_fails_without_details(self) -> None:
        with self.assertRaises(SystemExit) as caught:
            package.check_windows_details(self.program(_program(None)), "1.0.10", WHEN)
        self.assertIn("no version details", str(caught.exception))
    def test_fails_with_missing_description(self) -> None:
        strings = _strings()
        del strings["FileDescription"]
        self.fails(_program(_version_info(strings, (1, 0, 10, 0))), "missing version details: FileDescription")
    def test_fails_with_wrong_values(self) -> None:
        self.fails(_program(_version_info(_strings(CompanyName="Someone Else"), (1, 0, 10, 0))), "company")
        self.fails(_program(_version_info(_strings(FileDescription="LARecomp master server"), (1, 0, 10, 0))),
                   "description")
        self.fails(_program(_version_info(_strings(FileVersion="1.0.9", ProductVersion="1.0.9"), (1, 0, 9, 0))),
                   "expected '1.0.10'")
        self.fails(_program(_version_info(_strings(), (1, 0, 10, 0)), WHEN + 60), "does not match source commit time")
if __name__ == "__main__":
    unittest.main()
