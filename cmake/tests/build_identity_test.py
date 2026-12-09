"""Check generated identities in a source archive and a Git checkout."""

import os
import subprocess
import tempfile
from pathlib import Path

GENERATOR = Path(__file__).resolve().parents[1] / 'BuildIdentity.cmake'


def main():
    env = dict(os.environ, SOURCE_DATE_EPOCH='0', GIT_CONFIG_NOSYSTEM='1', GIT_CONFIG_GLOBAL=os.devnull)
    with tempfile.TemporaryDirectory() as temp:
        checkout = Path(temp)
        header = checkout / 'identity.h'

        def run(*command, check=True):
            return subprocess.run(command, cwd=checkout, env=env, capture_output=True, text=True, check=check)

        def generate(*options, check=True):
            return run('cmake', f'-DLARECOMP_BUILD_ID_OUTPUT={header}', *options, '-P', str(GENERATOR), check=check)

        def expect(label, commit, *options):
            generate(*options)
            text = header.read_text(encoding='utf-8')
            assert f'#define LARECOMP_BUILD_ID "{label} - 1970-01-01"' in text, text
            assert f'#define LARECOMP_BUILD_COMMIT_FULL "{commit}"' in text, text
            header.unlink()

        expect('DEV - 00000000', '0' * 40)
        override = 'abcdef01' * 5
        expect('PREVIEW - abcdef01', override, '-DLARECOMP_BUILD_CHANNEL=PREVIEW', f'-DLARECOMP_BUILD_COMMIT={override.upper()}')
        expect('v1.2.3 - 00000000', '0' * 40, '-DLARECOMP_RELEASE_VERSION=1.2.3')
        for option in ('BUILD_CHANNEL=preview', 'RELEASE_VERSION=v1.2.3', 'BUILD_COMMIT=abcdef01'):
            assert generate(f'-DLARECOMP_{option}', check=False).returncode != 0, option

        run('git', 'init', '--quiet')
        run('git', '-c', 'user.name=Fixture', '-c', 'user.email=fixture@example.invalid', 'commit', '--allow-empty', '-m', 'Fixture')
        commit = run('git', 'rev-parse', 'HEAD').stdout.strip()
        expect(f'DEV - {commit[:8]}', commit)
        (checkout / 'edit.txt').touch()
        expect(f'DEV - {commit[:8]}+dirty', commit)
    print('Build identity checks passed')


if __name__ == '__main__':
    main()
