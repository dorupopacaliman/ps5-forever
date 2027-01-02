#!/usr/bin/env python3
"""Build the launcher's own input code (title/main.c) with the real menu, for the
update question and the WoW start that come by themselves."""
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
    title = here / '../../title'
    spec = spec_from_file_location('surface_test', here / 'build-desktop-surface-test.py')
    module = module_from_spec(spec)
    spec.loader.exec_module(module)
    args.output.parent.mkdir(parents=True, exist_ok=True)
    (args.output.parent / 'update-offer.inc').write_text('\n\n'.join(module.definition(title / 'main.c', name) for name in (
        'autostart_stop', 'title_desktop_update_offer', 'physical_input_neutral', 'end_draining', 'on_input', 'update_offer_frame',
        'autostart_frame')) + '\n')
    subprocess.run(shlex.split(args.cc) + [
        '-std=gnu11', '-O2', '-g', '-Wall', '-Wextra', '-Werror', '-pthread',
        '-DFOREVER_VERSION="12.34.56"',
        '-I' + str(args.output.parent), str(here / 'test-update-offer.c'), str(title / 'forever-menu.c'),
        str(title / 'pointer.c'),
        '-o', str(args.output)], check=True)


if __name__ == '__main__':
    main()
