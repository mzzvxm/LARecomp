"""Check contributor-tool paths without running a compiler or creating a dump."""
import contextlib
import importlib.util
import io
import os
from pathlib import Path
import re
import subprocess
import sys
import tempfile
from unittest.mock import patch

ROOT = Path(__file__).resolve().parent.parent
PROGRAMS = ('tools/check_lfg_xcheck.py', 'tools/check_settings_dump.py',
            'documentation/contract/cpp/mutation_check.py', 'tools/check_rt_hit_identity.py')
READERS = ('tools/check_settings_ui_lints.py', 'tools/lfg_drift.py')
EXAMPLES = ('tools/gbuffer_materials/census_merge.py', 'tools/host_helpers_extract.py',
            'tools/race_line_extract.py', 'tools/pipelines/run_misses.py')


def require(condition, message):
    if not condition:
        raise AssertionError(message)


def load(relative):
    spec = importlib.util.spec_from_file_location('path_defaults_' + Path(relative).stem, ROOT / relative)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


def under_temp(path):
    return Path(path).resolve().is_relative_to(Path(tempfile.gettempdir()).resolve())


def machine_path(text):
    return re.search(r'(?i)(?<![A-Za-z0-9_\\])[a-z]:[\\/]+|/(?:home|users|root)/|~[/\\]', text)


def parse(module, name, extra=()):
    return module.parse_args((['--base', 'HEAD'] if name.endswith('check_rt_hit_identity.py') else []) + list(extra))


def main():
    with tempfile.TemporaryDirectory() as tmp:
        folder = Path(tmp)
        explicit, environment, path_hit = (folder / name for name in ('explicit.exe', 'environment.exe', 'path.exe'))
        dxc_dir = folder / 'dxc'
        dxc_dir.mkdir()
        suffix = '.exe' if os.name == 'nt' else ''
        for path in (explicit, environment, path_hit, dxc_dir / ('dxc' + suffix)):
            path.write_bytes(b'')
            path.chmod(0o755)
        env = {'PATH': '', 'LARECOMP_CLANG': str(environment), 'LARECOMP_DXC_DIR': str(dxc_dir),
               'LARECOMP_SDK_INSTALL': 'env-sdk', 'LARECOMP_SDK_SOURCE': 'env-source'}
        with patch.dict(os.environ, env, clear=True):
            modules = {name: load(name) for name in PROGRAMS}
            for name, module in modules.items():
                is_dxc = name.endswith('check_rt_hit_identity.py')
                option, attribute = ('--dxc', 'dxc') if is_dxc else ('--clang', 'clang')
                expected_env = str(dxc_dir / ('dxc' + suffix)) if is_dxc else str(environment)
                require(getattr(parse(module, name, [option, str(explicit)]), attribute) == str(explicit), name + ': option precedence')
                def which(value):
                    if value in ('clang++', 'dxc'):
                        return str(path_hit)
                    return value if Path(value).is_file() else None
                with patch.object(module.shutil, 'which', side_effect=which):
                    require(getattr(parse(module, name), attribute) == expected_env, name + ': environment must beat PATH')
                    with patch.dict(os.environ, {'LARECOMP_CLANG': '', 'LARECOMP_DXC_DIR': ''}):
                        require(getattr(parse(module, name), attribute) == str(path_hit), name + ': PATH fallback')
                    with contextlib.redirect_stderr(io.StringIO()) as err:
                        try:
                            parse(module, name, [option, ''])
                        except SystemExit as exc:
                            require(exc.code == 2 and option in err.getvalue(), name + ': empty option error')
                        else:
                            raise AssertionError(name + ': empty option fell back to environment or PATH')
                    if not is_dxc:
                        with patch.dict(os.environ, {'LARECOMP_CLANG': str(folder / 'missing-clang')}), \
                             contextlib.redirect_stderr(io.StringIO()) as err:
                            try:
                                parse(module, name)
                            except SystemExit as exc:
                                require(exc.code == 2 and option in err.getvalue(), name + ': invalid environment error')
                            else:
                                raise AssertionError(name + ': invalid environment fell back to PATH')
                with contextlib.redirect_stderr(io.StringIO()) as err:
                    try:
                        parse(module, name, [option, str(folder / 'missing.exe')])
                    except SystemExit as exc:
                        require(exc.code == 2 and option in err.getvalue(), name + ': missing-program message')
                    else:
                        raise AssertionError(name + ': accepted a missing program')
                print('PASS', name, 'option, environment, PATH and missing error')

            driver = modules['tools/check_lfg_xcheck.py']
            dump = modules['tools/check_settings_dump.py']
            rt = modules['tools/check_rt_hit_identity.py']
            for platform, filename in (('nt', 'dxc.exe'), ('posix', 'dxc')):
                expected = os.path.join(str(dxc_dir), filename)
                def dxc_which(value):
                    return value if value == expected else (str(path_hit) if value == 'dxc' else None)
                with patch.object(rt.os, 'name', platform), patch.object(rt.shutil, 'which', side_effect=dxc_which):
                    require(rt.parse_args(['--base', 'HEAD']).dxc == expected, platform + ': DXC filename')
            for bad_option, bad_dir in ((str(folder / 'missing-dxc'), str(dxc_dir)), (None, str(folder / 'missing-dir')), ('', str(dxc_dir))):
                with patch.dict(os.environ, {'LARECOMP_DXC_DIR': bad_dir}), \
                     patch.object(rt.shutil, 'which', side_effect=lambda value: str(path_hit) if value == 'dxc' else
                                  (value if value and Path(value).is_file() else None)), \
                     contextlib.redirect_stderr(io.StringIO()) as err:
                    try:
                        rt.parse_args(['--base', 'HEAD'] + ([] if bad_option is None else ['--dxc', bad_option]))
                    except SystemExit as exc:
                        require(exc.code == 2 and '--dxc' in err.getvalue(), 'invalid DXC selection must not fall back to PATH')
                        if bad_option is None:
                            require(bad_dir in err.getvalue(), 'missing DXC directory must be named')
                    else:
                        raise AssertionError('invalid DXC selection fell back to PATH')
            readers = [load(name) for name in READERS]
            paths = (dump.DEFAULT_OUT, driver.DUMP_DIR, driver.parse_args([]).out, *(reader.DEFAULT for reader in readers))
            require(all(under_temp(path) for path in paths), 'default output and dump paths must be under the system temp folder')
            require(driver.DUMP_DIR == dump.DEFAULT_OUT, 'driver and producer dump folders differ')
            require(all(reader.DEFAULT == os.path.join(dump.DEFAULT_OUT, 'settings-ui.json') for reader in readers), 'reader and producer dump paths differ')
            toml = str(ROOT / 'thirdparty' / 'tomlplusplus' / 'include')
            require(driver.TOML == dump.TOML == dump.parse_args([]).toml == toml, 'tomlplusplus must come from the repository')
            args = dump.parse_args(['--sdk', 'option-sdk', '--sdk-source', 'option-source', '--alloc', 'option-stub'])
            require((args.sdk, args.alloc) == ('option-sdk', 'option-stub'), 'SDK or alloc option precedence')
            args = dump.parse_args([])
            require((args.sdk, args.alloc) == ('env-sdk', os.path.join('env-source', 'cmake', 'rexglue_host_alloc_stub.cpp')), 'SDK environment fallback')
            require(dump.parse_args(['--sdk-source', 'option-source']).alloc == os.path.join('option-source', 'cmake', 'rexglue_host_alloc_stub.cpp'), 'SDK source option precedence')
            require(dump.parse_args(['--out', 'option-output']).out == 'option-output', 'output option precedence')
            with patch.dict(os.environ, {'LARECOMP_SDK_INSTALL': '', 'LARECOMP_SDK_SOURCE': ''}):
                for options, expected in (([], '--sdk'), (['--sdk', 'some-sdk'], '--sdk-source')):
                    with contextlib.redirect_stderr(io.StringIO()) as err:
                        try:
                            dump.parse_args(options)
                        except SystemExit as exc:
                            require(exc.code == 2 and expected in err.getvalue(), 'missing SDK error should name ' + expected)
                        else:
                            raise AssertionError('accepted a missing SDK path')
            args = driver.parse_args(['--sdk', 'option-sdk', '--sdk-source', 'option-source'])
            require((args.sdk, args.sdk_source) == ('option-sdk', 'option-source'), 'driver SDK options')
            args = driver.parse_args([])
            require((args.sdk, args.sdk_source) == ('env-sdk', 'env-source'), 'driver SDK environment fallback')

            class FoundDump(Exception):
                pass
            def fake_run(argv, **_kwargs):
                if any(str(part).endswith('check_settings_dump.py') for part in argv):
                    raise FoundDump(argv)
                return 0, '0 failed'
            for clang_option, selected in ((['--clang', str(explicit)], str(explicit)), ([], str(environment))):
                arguments = ['driver', '--out', str(folder / 'out'), *clang_option, '--sdk', 'option-sdk', '--sdk-source', 'option-source']
                with patch.object(sys, 'argv', arguments), patch.object(driver, 'run', side_effect=fake_run), \
                     patch.object(driver, 'compile_run', return_value=(0, '0 failed')), contextlib.redirect_stdout(io.StringIO()):
                    try:
                        driver.main()
                    except FoundDump as exc:
                        command = exc.args[0]
                        require(command[command.index('--sdk') + 1] == 'option-sdk' and command[command.index('--sdk-source') + 1] == 'option-source', 'driver must forward SDK options')
                        require(command[command.index('--clang') + 1] == selected, 'driver must forward its compiler')
                    else:
                        raise AssertionError('driver did not invoke dump producer')

            empty_out = folder / 'no-build' / 'bin'
            result = subprocess.run([sys.executable, '-I', '-B', str(ROOT / PROGRAMS[0]), '--skip-build', '--out', str(empty_out)],
                                    capture_output=True, text=True)
            require(result.returncode == 2 and '--skip-build' in result.stderr and 'previous build' in result.stderr and
                    'Traceback' not in result.stderr, 'missing previous build must give a plain error')
            empty_out.mkdir(parents=True)
            for program in ('ui_expr_test', 'export_test', 'fleet_test', 'ui_xcheck_vectors'):
                (empty_out / (program + '.exe')).write_bytes(b'')
            fixture_dir = folder / 'fixture'
            fixture_dir.mkdir()
            with patch.object(driver, 'DUMP_DIR', str(fixture_dir)), patch.object(sys, 'argv', ['driver', '--skip-build', '--out', str(empty_out)]), \
                 patch.object(driver, 'run', side_effect=fake_run), patch.object(driver, 'compile_run', return_value=(0, '0 failed')), \
                 contextlib.redirect_stdout(io.StringIO()):
                with contextlib.redirect_stderr(io.StringIO()) as err:
                    require(driver.main() == 2 and 'fixture.exe' in err.getvalue(), 'missing reused dump program must be named')
                (fixture_dir / 'fixture.exe').write_bytes(b'')
                for program in ('ui_expr_test', 'export_test', 'fleet_test', 'ui_xcheck_vectors'):
                    binary = empty_out / (program + '.exe')
                    binary.unlink()
                    with contextlib.redirect_stderr(io.StringIO()) as err:
                        require(driver.main() == 2 and binary.name in err.getvalue(), 'missing reused program must be named')
                    binary.mkdir()
                    with contextlib.redirect_stderr(io.StringIO()) as err:
                        require(driver.main() == 2 and binary.name in err.getvalue(), 'a directory is not a reusable program')
                    binary.rmdir()
                    binary.write_bytes(b'')
                try:
                    driver.main()
                except FoundDump:
                    pass
                else:
                    raise AssertionError('retry with existing build did not reach dump producer')

            for name in READERS:
                missing = str(folder / 'explicit-dump.json')
                result = subprocess.run([sys.executable, '-I', '-B', str(ROOT / name), missing], capture_output=True, text=True)
                require(result.returncode != 0 and 'explicit-dump.json' in result.stderr, name + ': positional override')
            for sample in ('Q:' + chr(92) + 'private', 'q:/private', '/' + 'home/user', '/' + 'Users/user', '~' + '/folder'):
                require(machine_path(sample), 'machine-specific path scan missed an absolute path')
            for name in (*PROGRAMS, *READERS, *EXAMPLES):
                source = (ROOT / name).read_text(encoding='utf-8')
                if name == 'tools/check_rt_hit_identity.py':
                    source = re.sub(r'^DEFAULT_SPIRV_BIN = .*$', '', source, flags=re.M)
                if name == 'tools/pipelines/run_misses.py':
                    source = source.replace(r'C:\\x\\assets\\mcla_pipelines.bin', '<synthetic path>')
                require(not machine_path(source), name + ': machine-specific path')
            print('PASS temporary defaults, repository includes, SDK and compiler forwarding, retry and machine-path scan')
    return 0


if __name__ == '__main__':
    sys.exit(main())
