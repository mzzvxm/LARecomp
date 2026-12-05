"""Check tool path precedence without invoking a compiler or creating a dump."""
import contextlib
import importlib.util
import io
import os
from pathlib import Path
import subprocess
import sys
import tempfile
from unittest.mock import patch

ROOT = Path(__file__).resolve().parent.parent


def load(relative):
    spec = importlib.util.spec_from_file_location('path_defaults_' + Path(relative).stem, ROOT / relative)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


def main():
    with tempfile.TemporaryDirectory() as tmp:
        folder = Path(tmp)
        explicit = folder / 'explicit.exe'
        environment = folder / 'environment.exe'
        dxc_dir = folder / 'dxc'
        dxc_dir.mkdir()
        for path in (explicit, environment, dxc_dir / 'dxc.exe'):
            path.write_bytes(b'')
        env = {'PATH': '', 'LARECOMP_CLANG': str(environment),
               'LARECOMP_DXC_DIR': str(dxc_dir), 'LARECOMP_SDK_INSTALL': 'env-sdk',
               'LARECOMP_SDK_SOURCE': 'env-source'}
        with patch.dict(os.environ, env, clear=True):
            for name in ('tools/check_lfg_xcheck.py', 'tools/check_settings_dump.py',
                         'documentation/contract/cpp/mutation_check.py'):
                module = load(name)
                assert module.parse_args(['--clang', str(explicit)]).clang == str(explicit), name
                assert module.parse_args([]).clang == str(environment), name
                with contextlib.redirect_stderr(io.StringIO()) as err:
                    try:
                        module.parse_args(['--clang', str(folder / 'missing.exe')])
                        raise AssertionError(name + ' accepted a missing compiler')
                    except SystemExit as exc:
                        assert exc.code == 2 and '--clang' in err.getvalue(), name
                print('PASS', name, 'clang precedence and missing error')

            dump = load('tools/check_settings_dump.py')
            args = dump.parse_args(['--sdk', 'option-sdk', '--sdk-source', 'option-source'])
            assert args.sdk == 'option-sdk'
            assert args.alloc == os.path.join('option-source', 'cmake', 'rexglue_host_alloc_stub.cpp')
            args = dump.parse_args([])
            assert args.sdk == 'env-sdk'
            assert args.alloc == os.path.join('env-source', 'cmake', 'rexglue_host_alloc_stub.cpp')
            assert dump.parse_args(['--alloc', 'option-stub']).alloc == 'option-stub'
            assert dump.parse_args(['--out', 'option-output']).out == 'option-output'
            with patch.dict(os.environ, {'LARECOMP_SDK_INSTALL': '', 'LARECOMP_SDK_SOURCE': ''}):
                for argv, option in (([], '--sdk'), (['--sdk', 'some-sdk'], '--sdk-source')):
                    with contextlib.redirect_stderr(io.StringIO()) as err:
                        try:
                            dump.parse_args(argv)
                            raise AssertionError('accepted a missing SDK path')
                        except SystemExit as exc:
                            assert exc.code == 2 and option in err.getvalue()

            rt = load('tools/check_rt_hit_identity.py')
            assert rt.parse_args(['--base', 'HEAD', '--dxc', str(explicit)]).dxc == str(explicit)
            assert rt.parse_args(['--base', 'HEAD']).dxc == str(dxc_dir / 'dxc.exe')
            with contextlib.redirect_stderr(io.StringIO()) as err:
                try:
                    rt.parse_args(['--base', 'HEAD', '--dxc', str(folder / 'missing.exe')])
                    raise AssertionError('accepted a missing dxc')
                except SystemExit as exc:
                    assert exc.code == 2 and '--dxc' in err.getvalue()
            print('PASS tools/check_rt_hit_identity.py dxc precedence and missing error')

            ui = load('tools/check_settings_ui_lints.py')
            drift = load('tools/lfg_drift.py')
            assert ui.DEFAULT == drift.DEFAULT == os.path.join(dump.DEFAULT_OUT, 'settings-ui.json')
            for name in ('tools/check_settings_ui_lints.py', 'tools/lfg_drift.py'):
                missing = str(folder / 'explicit-dump.json')
                result = subprocess.run([sys.executable, '-I', '-B', str(ROOT / name), missing],
                                        capture_output=True, text=True)
                assert result.returncode != 0 and 'explicit-dump.json' in result.stderr, name
            print('PASS settings dump paths, SDK precedence, and reader overrides')

            # A PATH lookup is tried only after both the option and environment are absent.
            for name, executable in (('tools/check_lfg_xcheck.py', 'clang++'),
                                     ('tools/check_settings_dump.py', 'clang++'),
                                     ('documentation/contract/cpp/mutation_check.py', 'clang++'),
                                     ('tools/check_rt_hit_identity.py', 'dxc')):
                module = load(name)
                def which(value):
                    return str(environment) if value == executable else (value if value == str(environment) else None)
                with patch.dict(os.environ, {'LARECOMP_CLANG': '', 'LARECOMP_DXC_DIR': ''}), \
                     patch.object(module.shutil, 'which', side_effect=which):
                    args = module.parse_args(['--base', 'HEAD'] if executable == 'dxc' else [])
                    assert (args.dxc if executable == 'dxc' else args.clang) == str(environment), name
            print('PASS program PATH fallback')
    return 0


if __name__ == '__main__':
    sys.exit(main())
