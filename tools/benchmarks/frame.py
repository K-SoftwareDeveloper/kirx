#!/usr/bin/env python3
"""Export the KIRX frame kernels and compare them with the fixed C++ baseline."""

import argparse
import json
import os
from pathlib import Path
import platform
import shlex
import shutil
import subprocess
import tempfile
import time

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('kirx', type=lambda p: Path(p).resolve())
    parser.add_argument('--frames', type=int, default=600)
    parser.add_argument('--require-target', action='store_true')
    args = parser.parse_args()
    if not 10 <= args.frames <= 1000000:
        parser.error('--frames must be between 10 and 1000000')
    cxx = shlex.split(os.environ.get('CXX') or shutil.which('clang++') or 'g++')
    flags = ['-std=c++23', '-O2', '-DNDEBUG', '-pthread']
    with tempfile.TemporaryDirectory(prefix='kirx-frame-') as directory:
        work = Path(directory)
        generated = work / 'generated'
        binary = work / ('frame.exe' if os.name == 'nt' else 'frame')
        subprocess.run([args.kirx, 'export-cpp', HERE / 'frame.kirx', '-o', generated],
                       check=True, cwd=work)
        start = time.perf_counter()
        subprocess.run([*cxx, *flags, '-I', ROOT / 'runtime/include', '-I', generated,
                        HERE / 'frame.cpp', generated / 'main.cpp', '-o', binary],
                       check=True, cwd=work)
        build_ms = (time.perf_counter() - start) * 1000
        run = subprocess.run([binary, str(args.frames)], capture_output=True, text=True)
        if run.returncode not in (0, 4):
            raise SystemExit(run.stderr or f'frame benchmark failed ({run.returncode})')
        result = json.loads(run.stdout)
        result.update(machine=platform.platform(), cpu=platform.processor(),
                      logical_cpus=os.cpu_count(), flags=flags,
                      compiler=subprocess.check_output([*cxx, '--version'], text=True).splitlines()[0],
                      kirx=subprocess.check_output([args.kirx, '--version'], text=True).strip(),
                      binary_bytes=binary.stat().st_size, build_ms=round(build_ms, 3))
        print(json.dumps(result, indent=2))
        if run.returncode:
            raise SystemExit(run.returncode)
        if args.require_target and not result['target_90_percent']:
            raise SystemExit(5)


if __name__ == '__main__':
    main()
