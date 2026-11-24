#!/usr/bin/env python3
"""Prepare separate paused-frame and opt-in AV1 cases for the existing harness."""
import argparse
import hashlib
import json
from pathlib import Path
import shutil

HERE = Path(__file__).resolve().parent


def sha(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('output', type=Path, help='new directory; never overwrites a kit')
    args = parser.parse_args()
    manifest = json.loads((HERE / 'firefox54-video-pixels-fixtures.json').read_text())
    assert manifest['schema'] == 1 and manifest['repetitions'] == 3 and manifest['warmups'] == 1
    paths = [HERE / 'firefox54-video-pixels.html', HERE / 'firefox54-video-pixels-fixtures.json']
    for fixture in manifest['fixtures']:
        assert Path(fixture['name']).name == fixture['name']
        source = (HERE if fixture['name'] == 'av1.mp4' else HERE.parent) / fixture['name']
        assert source.stat().st_size == fixture['bytes'] and sha(source) == fixture['sha256'], source
        paths.append(source)
    args.output.mkdir(parents=True, exist_ok=False)
    identity = {}
    for source in paths:
        target = args.output / 'http/tests/dom/media/test' / source.relative_to(HERE.parent)
        target.parent.mkdir(parents=True, exist_ok=True)
        shutil.copyfile(source, target)
        identity[str(target.relative_to(args.output / 'http'))] = sha(source)
    path = '/tests/dom/media/test/benchmarks/firefox54-video-pixels.html'
    prefs = {'media.autoplay.enabled': True, 'media.test.dumpDebugInfo': True}
    cases = [{'name': 'firefox54-video-pixels-v1', 'kind': 'assertions', 'path': path,
              'prefs': prefs},
             {'name': 'firefox54-av1-pixels-v1', 'kind': 'assertions', 'path': path + '?av1=1',
              'prefs': dict(prefs, **{'media.av1.enabled': True})}]
    (args.output / 'cases.json').write_text(json.dumps(cases, indent=2) + '\n')
    (args.output / 'identity.json').write_text(json.dumps({'files': identity,
        'expected_assertions': {'firefox54-video-pixels-v1': 5, 'firefox54-av1-pixels-v1': 2},
        'measured_samples': 15, 'warmups': 1, 'repetitions': 3,
        'scope': 'Paused post-seek Canvas RGBA repeatability plus EOS/reset. AV1 is explicitly opt-in. Actual decoder backend/native artifact evidence supplied by outer harness; no native run claimed by preparation.'}, indent=2) + '\n')
    print(args.output / 'cases.json')


if __name__ == '__main__':
    main()
