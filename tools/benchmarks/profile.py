#!/usr/bin/env python3
"""Check profiler records and compare enabled and disabled instrumentation."""

import csv
import json
import os
from pathlib import Path
import shlex
import shutil
import statistics
import subprocess
import tempfile

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]


def main():
    compiler = shlex.split(os.environ.get('CXX') or shutil.which('clang++') or 'g++')
    with tempfile.TemporaryDirectory(prefix='kirx-profile-') as directory:
        work = Path(directory)
        binaries = {}
        for enabled in (0, 1):
            binary = work / (f'profile-{enabled}' + ('.exe' if os.name == 'nt' else ''))
            subprocess.run([*compiler, '-std=c++23', '-O2', '-DNDEBUG', '-fno-exceptions',
                            '-pthread', f'-DKIRX_PROFILE={enabled}', '-I', ROOT / 'runtime/include',
                            HERE / 'profile.cpp', '-o', binary], check=True)
            binaries[enabled] = binary
        samples = {0: [], 1: []}
        for i in range(11):
            for enabled in ((0, 1) if i % 2 == 0 else (1, 0)):
                result = subprocess.check_output([binaries[enabled]], cwd=work, text=True)
                elapsed, checksum = map(int, result.split())
                if checksum != 124716:
                    raise SystemExit('incorrect profiler workload result')
                if i:
                    samples[enabled].append(elapsed)
        with (work / 'frames.csv').open(newline='') as stream:
            rows = list(csv.DictReader(stream))
        names = {row['name'] for row in rows}
        if not {'frame', 'allocate', 'free', 'cow', 'update', 'worker'} <= names:
            raise SystemExit('missing profiler events')
        if len({row['thread'] for row in rows}) < 2:
            raise SystemExit('worker thread was not recorded')
        if any(int(row['dropped']) for row in rows):
            raise SystemExit('unexpected dropped profiler events')
        if sum(row['name'] == 'allocate' for row in rows) != 1000:
            raise SystemExit('incorrect allocation count')
        if sum(row['name'] == 'free' for row in rows) != 1000:
            raise SystemExit('incorrect free count')
        if max(int(row['peak_bytes']) for row in rows) != 64 or int(rows[-1]['live_bytes']):
            raise SystemExit('incorrect peak or remaining memory')
        print(json.dumps({'disabled_ns': statistics.median(samples[0]),
                          'enabled_ns': statistics.median(samples[1]),
                          'events': len(rows),
                          'binary_bytes': {str(k): v.stat().st_size for k, v in binaries.items()}},
                         indent=2))


if __name__ == '__main__':
    main()
