#!/usr/bin/env python3
"""Build the launcher's own admission of a WoW start, for the one it asked for itself."""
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
    args.output.parent.mkdir(parents=True, exist_ok=True)
    (args.output.parent / 'autostart-launch.inc').write_text('\n\n'.join(
        module.definition(here / 'native-entry.c', name) for name in (
            'pw_parent_stage_game_launch', 'forever_addons_refused',
            'pw_autostart_play', 'forever_title_autostart_launch')) + '\n')
    subprocess.run(shlex.split(args.cc) + [
        '-std=gnu11', '-O2', '-g', '-Wall', '-Wextra', '-Werror', '-pthread',
        '-I' + str(args.output.parent), str(here / 'test-autostart-launch.c'), '-o', str(args.output)], check=True)


if __name__ == '__main__':
    main()
