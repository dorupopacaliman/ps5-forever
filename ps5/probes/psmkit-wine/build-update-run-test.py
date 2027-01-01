#!/usr/bin/env python3
"""Build the launcher's side of an update for the host, to run with the real helper."""
import argparse
from importlib.util import module_from_spec, spec_from_file_location
from pathlib import Path
import shlex
import subprocess


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('--output', type=Path, required=True)
    parser.add_argument('--cc', default='cc')
    args = parser.parse_args()
    here = Path(__file__).resolve().parent
    spec = spec_from_file_location('surface_test', here / 'build-desktop-surface-test.py')
    module = module_from_spec(spec)
    spec.loader.exec_module(module)
    source = here / 'native-entry.c'
    functions = [module.definition(source, 'forever_request', structure=True)]
    functions += [module.definition(source, name) for name in (
        'forever_request_canceled', 'pw_addon_worker_get_u32', 'pw_addon_worker_put_u32',
        'pw_writebroker_transfer')]
    functions.append('static struct forever_request forever_update_installing = {PTHREAD_MUTEX_INITIALIZER, 0, -1};')
    functions += [module.definition(source, name) for name in ('pw_update_marked', 'pw_update_u64', 'forever_update_whole', 'pw_update_run', 'pw_update_finish')]
    args.output.parent.mkdir(parents=True, exist_ok=True)
    (args.output.parent / 'update-run.inc').write_text('\n\n'.join(functions) + '\n')
    subprocess.run(shlex.split(args.cc) + [
        '-std=gnu11', '-O2', '-g', '-Wall', '-Wextra', '-Werror', '-pthread',
        '-I' + str(args.output.parent), str(here / 'test-update-run.c'),
        '-o', str(args.output)], check=True)


if __name__ == '__main__':
    main()
