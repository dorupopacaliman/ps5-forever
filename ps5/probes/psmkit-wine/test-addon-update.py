#!/usr/bin/env python3
"""Run test-update-run with the real helper and a small release of its own, both
as a whole and in parts, with the index that release/package.py makes."""
import hashlib
from pathlib import Path
import random
import subprocess
import sys
import tempfile
import zipfile

sys.dont_write_bytecode = True
sys.path.insert(0, str(Path(__file__).resolve().parents[2] / 'release'))
from package import write_index

runner, worker = sys.argv[1:]
PARAMETERS = b'{"titleId": "PPSA99030"}'
noise = random.Random(1).randbytes
same = {f'wine-title/{i}.dll': noise(300000) for i in range(20)}
same.update({f'wine-title/one-of-the-many-small-files-{i}': b'small' for i in range(60)})
old = {**same, 'eboot.bin': b'old', 'game.bin': noise(3 << 20), 'sce_sys/param.json': PARAMETERS}
new = {**same, 'eboot.bin': b'new', 'game.bin': noise(3 << 20), 'sce_sys/param.json': PARAMETERS + b'\n',
       'wine-title/new/added.dll': b'added'}


def run(way):
    with tempfile.TemporaryDirectory(prefix='forever-update-run-') as name:
        root = Path(name).resolve()
        for path, data in old.items():
            (root / 'app' / path).parent.mkdir(parents=True, exist_ok=True)
            (root / 'app' / path).write_bytes(data)
        (root / 'mounted').symlink_to(root / 'app')
        (root / 'mount.lnk').write_text(str(root / 'app'))
        with zipfile.ZipFile(root / 'archive.zip', 'w', zipfile.ZIP_DEFLATED) as archive:
            for path, data in new.items():
                archive.writestr('PPSA99030/' + path, data)
        write_index(root / 'archive.zip')[0].rename(root / 'index')
        given = root / ('index' if way == 'parts' else 'archive.zip')
        digest = hashlib.sha256(given.read_bytes()).hexdigest()
        subprocess.run([runner, worker, str(root), digest, way], check=True)
        for path, data in new.items():
            assert (root / 'app' / path).read_bytes() == data, path


for way in ('whole', 'parts'):
    run(way)
