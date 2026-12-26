#!/usr/bin/env python3
"""Build the real supervisor background start on the host."""
import argparse
from pathlib import Path
import shlex
import subprocess

from importlib.util import module_from_spec, spec_from_file_location


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('--wine', type=Path, required=True)
    parser.add_argument('--output', type=Path, required=True)
    parser.add_argument('--cc', default='cc')
    args = parser.parse_args()
    here = Path(__file__).resolve().parent
    spec = spec_from_file_location('surface_test', here / 'build-desktop-surface-test.py')
    module = module_from_spec(spec)
    spec.loader.exec_module(module)
    args.output.parent.mkdir(parents=True, exist_ok=True)
    source = here / 'runtime-parent.c'
    functions = module.definition(args.wine / 'include/wine/ps5_title.h', 'wine_ps5_title_spawn',
                                  structure=True) + '\n\n'
    functions += '\n\n'.join(module.definition(source, name) for name in (
        'random_id', 'occupied_slots', 'spawn_command', 'is_chromium_subprocess',
        'reserve_spawn_slot', 'kill_slot')) + '\n\n'
    functions += module.definition(source, 'pw_kill_request', structure=True) + '\n\n'
    functions += '\n\n'.join(module.definition(source, name) for name in (
        'kill_slot_thread', 'kill_slots_parallel', 'kill_occupied_slots',
        'pw_supervisor_wait_children', 'pw_supervisor_end_children',
        'pw_supervisor_quiesce_children', 'reap_slot', 'reap_children', 'pw_supervisor_init',
        'start_child')) + '\n\n'
    functions += module.definition(source, 'background_start', structure=True) + '\n\n'
    functions += '\n\n'.join(module.definition(source, name) for name in (
        'background_start_thread', 'start_child_in_background', 'pw_supervisor_spawn',
        'pw_supervisor_terminate', 'pw_supervisor_shutdown'))
    (args.output.parent / 'supervisor-background.inc').write_text(functions + '\n')
    command = shlex.split(args.cc) + [
        '-std=gnu11', '-O2', '-g', '-Wall', '-Wextra', '-Werror', '-pthread',
        '-I' + str(args.output.parent),
        str(here / 'test-supervisor-background.c'), str(here / 'protocol.c'),
        str(here / '../localproc/psmkit-io.c'),
        '-o', str(args.output)]
    subprocess.run(command, check=True)


if __name__ == '__main__':
    main()
