#!/usr/bin/env python3
"""Compare incremental builds and clean builds in isolated game-like projects."""

import argparse
import json
import os
from pathlib import Path
import shutil
import statistics
import subprocess
import tempfile
import time

from measure import invoke


def fixture(root, modules):
    src = root / 'src'
    src.mkdir(parents=True)
    (root / 'kirx.toml').write_text('[package]\nname = "game_bench"\nversion = "0.1.0"\n')
    (root / 'level.bin').write_bytes(bytes([7, 8, 9]))
    (src / 'world.kirx').write_text(
        'public struct Position {\n    int x = 1;\n    int y = 2;\n}\n')
    imports = ['import std.io;', 'import world;']
    calls = []
    for i in range(modules):
        name = f'system{i}'
        imports.append(f'import {name};')
        calls.append(f'    total += {name}.tick(p);')
        (src / f'{name}.kirx').write_text(
            'import world;\npublic int tick(world.Position p) {\n'
            f'    return p.x + p.y + {i};\n}}\n')
    (src / 'main.kirx').write_text('\n'.join(imports + [
        '', 'int main() {', '    world.Position p = world.Position{};',
        '    List<u8> level = io.read_bytes("level.bin").unwrap();',
        '    int total = int(level[0]);', *calls, '    println(total);',
        '    return 0;', '}', '']))


def snapshot(root):
    paths = {}
    for directory in (root / 'target/gen', root / 'target/release/cmake'):
        for path in directory.rglob('*'):
            if path.is_file() and path.suffix in ('.cpp', '.hpp', '.o', '.obj', '.pch', '.gch'):
                paths[str(path.relative_to(root))] = path.stat().st_mtime_ns
    return paths


def build_and_run(root, kirx, env):
    start = time.perf_counter_ns()
    phases, _ = invoke([kirx, 'build', '--release'], root, env)
    executable = root / 'target/release' / ('game_bench.exe' if os.name == 'nt' else 'game_bench')
    output = subprocess.check_output([executable], cwd=root, env=env, text=True)
    phases['edit_to_exit_ms'] = (time.perf_counter_ns() - start) / 1000000
    return phases, output


def edit(root, kind):
    if kind == 'asset':
        (root / 'level.bin').write_bytes(bytes([11, 8, 9]))
        return
    if kind == 'implementation':
        path = root / 'src/system0.kirx'
        before, after = 'p.x + p.y + 0', 'p.x + p.y + 1'
    else:
        path = root / 'src/world.kirx'
        before, after = 'int y = 2;', 'int y = 3;\n    int z = 4;'
    source = path.read_text()
    if source.count(before) != 1:
        raise RuntimeError(f'edit marker not unique in {path}')
    path.write_text(source.replace(before, after))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('kirx', type=lambda p: Path(p).resolve())
    parser.add_argument('--modules', type=int, default=24)
    parser.add_argument('--repeats', type=int, default=3)
    parser.add_argument('--pch', action='store_true')
    args = parser.parse_args()
    if not 2 <= args.modules <= 256 or args.repeats < 1:
        parser.error('use 2–256 modules and at least one repetition')
    env = dict(os.environ, KIRX_BUILD_TIMING='1', KIRX_LANG='en',
               KIRX_PCH='1' if args.pch else '0')
    samples = {}
    with tempfile.TemporaryDirectory(prefix='kirx-incremental-') as directory:
        for kind in ('implementation', 'public_type', 'asset'):
            samples[kind] = []
            for repeat in range(args.repeats):
                root = Path(directory) / f'{kind}-{repeat}'
                fixture(root, args.modules)
                _, original = build_and_run(root, args.kirx, env)
                before = snapshot(root)
                edit(root, kind)
                phases, actual = build_and_run(root, args.kirx, env)
                after = snapshot(root)
                changed = sorted(name for name in before.keys() | after.keys()
                                 if before.get(name) != after.get(name))
                clean = root.with_name(root.name + '-clean')
                shutil.copytree(root, clean, ignore=shutil.ignore_patterns('target'))
                clean_phases, expected = build_and_run(clean, args.kirx, env)
                if actual != expected or actual == original:
                    raise SystemExit(f'{kind}: output mismatch or edit had no effect')
                if kind == 'asset' and changed:
                    raise SystemExit(f'asset edit unexpectedly rebuilt {changed}')
                samples[kind].append({'incremental_ms': phases,
                                      'clean_ms': clean_phases,
                                      'rebuilt': changed, 'output_equal': True})
    medians = {kind: statistics.median(r['incremental_ms']['edit_to_exit_ms'] for r in runs)
               for kind, runs in samples.items()}
    print(json.dumps({'modules': args.modules, 'pch': args.pch,
                      'median_edit_to_exit_ms': medians,
                      'implementation_under_3s': medians['implementation'] <= 3000,
                      'samples': samples}, indent=2))


if __name__ == '__main__':
    main()
