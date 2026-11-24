#!/usr/bin/env python3
"""Copy the pinned media baseline into a fresh existing-harness HTTP tree."""
import argparse
import hashlib
import json
import re
from pathlib import Path
import shutil

HERE = Path(__file__).resolve().parent
MEDIA = HERE.parent

def sha(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()

def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('output', type=Path, help='new directory; emits http/, cases.json and identity.json')
    parser.add_argument('--name', default='firefox54-media-baseline')
    args = parser.parse_args()
    assert re.fullmatch(r"[A-Za-z][A-Za-z0-9_-]{0,63}", args.name)
    manifest = json.loads((HERE / 'firefox54-media-fixtures.json').read_text())
    assert manifest['schema'] == 1 and manifest['repetitions'] == 3 and manifest['warmups'] == 1
    paths = [HERE / 'firefox54-media.html', HERE / 'firefox54-media-fixtures.json']
    for fixture in manifest['fixtures']:
        path = MEDIA / fixture['name']
        assert path.name == fixture['name']
        assert path.stat().st_size == fixture['bytes'] and sha(path) == fixture['sha256'], path
        paths.append(path)
    args.output.mkdir(parents=True, exist_ok=False)
    identity = {}
    for source in paths:
        relative = source.relative_to(MEDIA)
        target = args.output / 'http/tests/dom/media/test' / relative
        target.parent.mkdir(parents=True, exist_ok=True)
        shutil.copyfile(source, target)
        identity[str(target.relative_to(args.output / 'http'))] = sha(source)
    case = {'name': args.name, 'kind': 'assertions',
            'path': '/tests/dom/media/test/benchmarks/firefox54-media.html',
            'prefs': {'media.autoplay.enabled': True, 'media.test.dumpDebugInfo': True}}
    (args.output / 'cases.json').write_text(json.dumps([case], indent=2) + '\n')
    (args.output / 'identity.json').write_text(json.dumps({'files': identity,
        'warmups': 1, 'repetitions': 3, 'expected_assertions': 11,
        'scope': 'Audio offline decode and video-only lifecycle baseline. Native identity/backend/admission supplied by outer private harness; no native run claimed by preparation.'}, indent=2) + '\n')
    print(args.output / 'cases.json')

if __name__ == '__main__':
    main()
