"""Check a local NRD build's machine binding with its developer probe."""

import argparse
import hashlib
import os
import re
import shutil
import subprocess
import tempfile
from pathlib import Path


def host_id():
    if os.name == 'nt':
        import winreg

        with winreg.OpenKey(winreg.HKEY_LOCAL_MACHINE, r'SOFTWARE\Microsoft\Cryptography',
                            access=winreg.KEY_READ | winreg.KEY_WOW64_64KEY) as key:
            value, kind = winreg.QueryValueEx(key, 'MachineGuid')
        if kind != winreg.REG_SZ:
            raise ValueError('MachineGuid is not a registry string')
    else:
        value = Path('/etc/machine-id').read_text(encoding='ascii')
    normalized = value.strip().replace('-', '').lower()
    if not re.fullmatch(r'[0-9a-f]{32}', normalized) or normalized == '0' * 32:
        raise ValueError('OS machine identifier is missing or invalid')
    return normalized.encode('ascii')


def receipt_key(toolchain_key, path, machine):
    return hashlib.sha256(b'\n'.join((toolchain_key, path, machine))).hexdigest().encode('ascii')


def expect_probe(probe, component, *, error=None):
    result = subprocess.run([probe, component], capture_output=True, text=True, errors='replace',
                            timeout=30, check=False)
    if error is None and result.returncode == 0:
        return
    if error is not None and result.returncode == 1 and error in result.stderr:
        return
    raise ValueError(f'unexpected probe result ({result.returncode}): {result.stdout}{result.stderr}')


def check(component, probe, toolchain_key):
    machine = host_id()
    rows = (component / 'receipt.txt').read_bytes().splitlines()
    if len(rows) < 4 or rows[0] != b'larecomp-nrd-3':
        raise ValueError('expected an NRD v3 receipt with a file inventory')
    recorded = Path(rows[2].decode('utf-8'))
    if not recorded.is_absolute() or not recorded.samefile(component):
        raise ValueError('receipt is for another install directory')
    if rows[1] != receipt_key(toolchain_key, rows[2], machine):
        raise ValueError('receipt key does not match the machine identifier read from the OS')
    print('PASS staged receipt key binds the OS machine identifier')
    expect_probe(probe, component)

    # Hold the path, toolchain key and every file hash fixed across the two probe runs.
    with tempfile.TemporaryDirectory(prefix='nrd-receipt-', dir=component.parent) as folder:
        fixture = Path(folder) / 'nrd'
        shutil.copytree(component, fixture, ignore=shutil.ignore_patterns('.build.lock'))
        receipt = fixture / 'receipt.txt'
        rows[2] = fixture.resolve().as_posix().encode('utf-8')
        rows[1] = receipt_key(toolchain_key, rows[2], machine)
        receipt.write_bytes(b'\n'.join(rows) + b'\n')
        expect_probe(probe, fixture)

        foreign = machine[:-1] + (b'e' if machine.endswith(b'f') else b'f')
        rows[1] = receipt_key(toolchain_key, rows[2], foreign)
        receipt.write_bytes(b'\n'.join(rows) + b'\n')
        expect_probe(probe, fixture, error='local component key mismatch (build or machine)')
    print('PASS loader accepts the local identity and rejects a different one at the same path')


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('component', type=Path, help='absolute path to the staged nrd directory')
    parser.add_argument('probe', type=Path, help='larecomp_nrd_component_test from the same build')
    parser.add_argument('--toolchain-key', required=True, help='key reported on the successful local build')
    args = parser.parse_args()
    if not re.fullmatch(r'[0-9a-f]{64}', args.toolchain_key):
        parser.error('--toolchain-key must be 64 lowercase hexadecimal digits')
    try:
        check(args.component.resolve(strict=True), args.probe.resolve(strict=True), args.toolchain_key.encode('ascii'))
    except (OSError, ValueError, subprocess.TimeoutExpired) as error:
        raise SystemExit(f'FAIL {error}') from error


if __name__ == '__main__':
    main()
