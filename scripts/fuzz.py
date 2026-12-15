#!/usr/bin/env python3
"""Bounded libFuzzer runs over the registered fuzz targets (ingestion readers and stateful allocator sequences),
corpus merge and minimization, and corpus replay.

Contract: docs/design/test-instruments.md. The targets are built by cmake/CrdFuzz.cmake: every configuration builds
the replay executable and its `<target>-corpus` CTest; a configuration with CRD_ENABLE_FUZZER=ON (clang; the
`linux-clang-fuzz` preset, or `linux-clang-fuzz-search` compiled -g -O1 for long searches) also builds
`<target>-libfuzzer`. This script never builds; it drives an existing build directory.

    python scripts/fuzz.py run --build build/linux-clang-fuzz --target ceir-text --seconds 600
    python scripts/fuzz.py merge --build build/linux-clang-fuzz --target ceir-text --from <working corpus>
    python scripts/fuzz.py minimize --build build/linux-clang-fuzz --target ceir-text --artifact <crash file>
    python scripts/fuzz.py replay --build build/win-debug --target all

Every run is bounded: -max_total_time, -max_len (the harness's own limit), -timeout, -rss_limit_mb and
-malloc_limit_mb, with artifacts (crash-*, timeout-*, oom-*, leak-*) written under the scratch directory and the
final statistics recorded as a JSON board. A finding enters the committed corpus only through `adopt`, after the
loader is fixed, so the replay test on every lane keeps it as a regression; an unfixed finding stays an artifact
with its owner named in the session record, never a silent skip.
"""
import argparse
import json
import os
import re
import shutil
import subprocess
import sys
import tempfile
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent

TARGETS = {
    'ceir-text': {'corpus': 'tests/execution/ceir/fuzz/corpus/text', 'executable': 'tests/ceir/fuzz/crd-fuzz-ceir-text'},
    'ceir-binary': {'corpus': 'tests/execution/ceir/fuzz/corpus/binary', 'executable': 'tests/ceir/fuzz/crd-fuzz-ceir-binary'},
    'ceir-differential': {'corpus': 'tests/execution/ceir/fuzz/corpus/differential',
                          'executable': 'tests/ceir/fuzz/crd-fuzz-ceir-differential'},
    'ckir-text': {'corpus': 'tests/gpu/kir/fuzz/corpus/text', 'executable': 'tests/kir/fuzz/crd-fuzz-ckir-text'},
    'ckir-binary': {'corpus': 'tests/gpu/kir/fuzz/corpus/binary', 'executable': 'tests/kir/fuzz/crd-fuzz-ckir-binary'},
    'perf-bundle': {'corpus': 'tests/foundation/perf/fuzz/corpus/bundle',
                    'executable': 'tests/perf/fuzz/crd-fuzz-perf-bundle'},
    'perf-flight': {'corpus': 'tests/foundation/perf/fuzz/corpus/flight',
                    'executable': 'tests/perf/fuzz/crd-fuzz-perf-flight'},
    'perf-assets': {'corpus': 'tests/foundation/perf/fuzz/corpus/assets',
                    'executable': 'tests/perf/fuzz/crd-fuzz-perf-assets'},
    'perf-capture': {'corpus': 'tests/foundation/perf/fuzz/corpus/capture',
                     'executable': 'tests/perf/fuzz/crd-fuzz-perf-capture'},
    'ceir-record': {'corpus': 'tests/execution/ceir-cook/fuzz/corpus',
                    'executable': 'tests/ceir-cook/fuzz/crd-fuzz-ceir-record'},
    'ceridc-diag': {'corpus': 'tests/tools/ceridc/fuzz/corpus',
                    'executable': 'tests/ceridc/fuzz/crd-fuzz-ceridc-diag'},
    'resources-reload': {'corpus': 'tests/assets/resources/fuzz/corpus',
                         'executable': 'tests/resources/fuzz/crd-fuzz-resources-reload'},
    'memory-allocators': {'corpus': 'tests/foundation/memory/fuzz/corpus',
                          'executable': 'tests/memory/fuzz/crd-fuzz-memory-allocators'},
    'net-negotiation': {'corpus': 'tests/foundation/net/fuzz/corpus',
                        'executable': 'tests/net/fuzz/crd-fuzz-net-negotiation'},
    'net-admission': {'corpus': 'tests/foundation/net/fuzz/corpus-admission',
                      'executable': 'tests/net/fuzz/crd-fuzz-net-admission'},
    'wire-session-control': {'corpus': 'tests/foundation/net/fuzz/corpus-wire-session-control',
                             'executable': 'tests/net/fuzz/crd-fuzz-wire-session-control'},
    'wire-test': {'corpus': 'tests/foundation/net/fuzz/corpus-wire-test',
                  'executable': 'tests/net/fuzz/crd-fuzz-wire-test'},
    'wire-delta-test': {'corpus': 'tests/foundation/net/fuzz/corpus-wire-delta-test',
                        'executable': 'tests/net/fuzz/crd-fuzz-wire-delta-test'},
    'net-delta-stream': {'corpus': 'tests/foundation/net/fuzz/corpus-delta-stream',
                         'executable': 'tests/net/fuzz/crd-fuzz-net-delta-stream'},
    'net-channel-link': {'corpus': 'tests/foundation/net/fuzz/corpus-channel-link',
                         'executable': 'tests/net/fuzz/crd-fuzz-net-channel-link'},
    'net-endpoint': {'corpus': 'tests/foundation/net/fuzz/corpus-endpoint',
                     'executable': 'tests/net/fuzz/crd-fuzz-net-endpoint'},
    'net-ice': {'corpus': 'tests/foundation/net/fuzz/corpus-ice',
                'executable': 'tests/net/fuzz/crd-fuzz-net-ice'},
    'net-ice-gather': {'corpus': 'tests/foundation/net/fuzz/corpus-ice-gather',
                       'executable': 'tests/net/fuzz/crd-fuzz-net-ice-gather'},
    'net-ice-sdp': {'corpus': 'tests/foundation/net/fuzz/corpus-ice-sdp',
                    'executable': 'tests/net/fuzz/crd-fuzz-net-ice-sdp'},
    'net-ice-host': {'corpus': 'tests/foundation/net/fuzz/corpus-ice-host',
                     'executable': 'tests/net/fuzz/crd-fuzz-net-ice-host'},
    'net-ice-relay': {'corpus': 'tests/foundation/net/fuzz/corpus-ice-relay',
                      'executable': 'tests/net/fuzz/crd-fuzz-net-ice-relay'},
    'net-netlink': {'corpus': 'tests/foundation/net/fuzz/corpus-netlink',
                    'executable': 'tests/net/fuzz/crd-fuzz-net-netlink'},
    'net-host-watch': {'corpus': 'tests/foundation/net/fuzz/corpus-host-watch',
                       'executable': 'tests/net/fuzz/crd-fuzz-net-host-watch'},
    'net-stun': {'corpus': 'tests/foundation/net/fuzz/corpus-stun',
                 'executable': 'tests/net/fuzz/crd-fuzz-net-stun'},
    'net-turn': {'corpus': 'tests/foundation/net/fuzz/corpus-turn',
                 'executable': 'tests/net/fuzz/crd-fuzz-net-turn'},
    'net-turn-client': {'corpus': 'tests/foundation/net/fuzz/corpus-turn-client',
                        'executable': 'tests/net/fuzz/crd-fuzz-net-turn-client'},
    'net-turn-host': {'corpus': 'tests/foundation/net/fuzz/corpus-turn-host',
                      'executable': 'tests/net/fuzz/crd-fuzz-net-turn-host'},
    'net-turn-stream': {'corpus': 'tests/foundation/net/fuzz/corpus-turn-stream',
                        'executable': 'tests/net/fuzz/crd-fuzz-net-turn-stream'},
    'net-http3': {'corpus': 'tests/foundation/net/fuzz/corpus-http3',
                  'executable': 'tests/net/fuzz/crd-fuzz-net-http3'},
    'net-webtransport': {'corpus': 'tests/foundation/net/fuzz/corpus-webtransport',
                         'executable': 'tests/net/fuzz/crd-fuzz-net-webtransport'},
    'net-websocket': {'corpus': 'tests/foundation/net/fuzz/corpus-websocket',
                      'executable': 'tests/net/fuzz/crd-fuzz-net-websocket'},
    'net-websocket-tunnel': {'corpus': 'tests/foundation/net/fuzz/corpus-websocket-tunnel',
                             'executable': 'tests/net/fuzz/crd-fuzz-net-websocket-tunnel'},
    'net-ingress': {'corpus': 'tests/foundation/net/fuzz/corpus-ingress',
                    'executable': 'tests/net/fuzz/crd-fuzz-net-ingress'},
    'net-hpack': {'corpus': 'tests/foundation/net/fuzz/corpus-hpack',
                  'executable': 'tests/net/fuzz/crd-fuzz-net-hpack'},
    'net-http2': {'corpus': 'tests/foundation/net/fuzz/corpus-http2',
                  'executable': 'tests/net/fuzz/crd-fuzz-net-http2'},
    'net-qpack': {'corpus': 'tests/foundation/net/fuzz/corpus-qpack',
                  'executable': 'tests/net/fuzz/crd-fuzz-net-qpack'},
    'net-quic-codec': {'corpus': 'tests/foundation/net/fuzz/corpus-quic-codec',
                       'executable': 'tests/net/fuzz/crd-fuzz-net-quic-codec'},
    'net-quic-packet': {'corpus': 'tests/foundation/net/fuzz/corpus-quic-packet',
                        'executable': 'tests/net/fuzz/crd-fuzz-net-quic-packet'},
    'net-quic-cids': {'corpus': 'tests/foundation/net/fuzz/corpus-quic-cids',
                      'executable': 'tests/net/fuzz/crd-fuzz-net-quic-cids'},
    'net-quic-ecn': {'corpus': 'tests/foundation/net/fuzz/corpus-quic-ecn',
                     'executable': 'tests/net/fuzz/crd-fuzz-net-quic-ecn'},
    'net-quic-pmtu': {'corpus': 'tests/foundation/net/fuzz/corpus-quic-pmtu',
                      'executable': 'tests/net/fuzz/crd-fuzz-net-quic-pmtu'},
    'net-quic-recovery': {'corpus': 'tests/foundation/net/fuzz/corpus-quic-recovery',
                          'executable': 'tests/net/fuzz/crd-fuzz-net-quic-recovery'},
    'net-quic-stream': {'corpus': 'tests/foundation/net/fuzz/corpus-quic-stream',
                        'executable': 'tests/net/fuzz/crd-fuzz-net-quic-stream'},
    'net-quic-stream-set': {'corpus': 'tests/foundation/net/fuzz/corpus-quic-stream-set',
                            'executable': 'tests/net/fuzz/crd-fuzz-net-quic-stream-set'},
    'net-quic-connection': {'corpus': 'tests/foundation/net/fuzz/corpus-quic-connection',
                            'executable': 'tests/net/fuzz/crd-fuzz-net-quic-connection'},
    'net-qmux': {'corpus': 'tests/foundation/net/fuzz/corpus-qmux',
                 'executable': 'tests/net/fuzz/crd-fuzz-net-qmux'},
    'net-qmux-early': {'corpus': 'tests/foundation/net/fuzz/corpus-qmux-early',
                       'executable': 'tests/net/fuzz/crd-fuzz-net-qmux-early'},
    'net-qmux-host': {'corpus': 'tests/foundation/net/fuzz/corpus-qmux-host',
                      'executable': 'tests/net/fuzz/crd-fuzz-net-qmux-host'},
    'net-quic-datagram': {'corpus': 'tests/foundation/net/fuzz/corpus-quic-datagram',
                          'executable': 'tests/net/fuzz/crd-fuzz-net-quic-datagram'},
    'net-ticket-cache': {'corpus': 'tests/foundation/net/fuzz/corpus-ticket-cache',
                         'executable': 'tests/net/fuzz/crd-fuzz-net-ticket-cache'},
    'net-state-hash': {'corpus': 'tests/foundation/net/fuzz/corpus-state-hash',
                       'executable': 'tests/net/fuzz/crd-fuzz-net-state-hash'},
    'net-congestion': {'corpus': 'tests/foundation/net/fuzz/corpus-congestion',
                       'executable': 'tests/net/fuzz/crd-fuzz-net-congestion'},
    'net-coded-frames': {'corpus': 'tests/foundation/net/fuzz/corpus-coded-frames',
                         'executable': 'tests/net/fuzz/crd-fuzz-net-coded-frames'},
    'compression-messages': {'corpus': 'tests/foundation/compression/fuzz/corpus-messages',
                             'executable': 'tests/compression/fuzz/crd-fuzz-compression-messages'},
    'crypto-capability': {'corpus': 'tests/foundation/crypto/fuzz/corpus-capability',
                          'executable': 'tests/crypto/fuzz/crd-fuzz-crypto-capability'},
    'crypto-key-store': {'corpus': 'tests/foundation/crypto/fuzz/corpus-key-store',
                         'executable': 'tests/crypto/fuzz/crd-fuzz-crypto-key-store'},
    'crypto-mls': {'corpus': 'tests/foundation/crypto/fuzz/corpus-mls',
                   'executable': 'tests/crypto/fuzz/crd-fuzz-crypto-mls'},
    'crypto-mls-commit': {'corpus': 'tests/foundation/crypto/fuzz/corpus-mls-commit',
                          'executable': 'tests/crypto/fuzz/crd-fuzz-crypto-mls-commit'},
    'crypto-mls-group': {'corpus': 'tests/foundation/crypto/fuzz/corpus-mls-group',
                         'executable': 'tests/crypto/fuzz/crd-fuzz-crypto-mls-group'},
    'crypto-mls-message': {'corpus': 'tests/foundation/crypto/fuzz/corpus-mls-message',
                           'executable': 'tests/crypto/fuzz/crd-fuzz-crypto-mls-message'},
    'crypto-mls-tree': {'corpus': 'tests/foundation/crypto/fuzz/corpus-mls-tree',
                        'executable': 'tests/crypto/fuzz/crd-fuzz-crypto-mls-tree'},
    'crypto-policy': {'corpus': 'tests/foundation/crypto/fuzz/corpus',
                      'executable': 'tests/crypto/fuzz/crd-fuzz-crypto-policy'},
    'crypto-provider': {'corpus': 'tests/foundation/crypto/fuzz/corpus-provider',
                        'executable': 'tests/crypto/fuzz/crd-fuzz-crypto-provider'},
    'crypto-tls': {'corpus': 'tests/foundation/crypto/fuzz/corpus-tls',
                   'executable': 'tests/crypto/fuzz/crd-fuzz-crypto-tls'},
    'crypto-quic': {'corpus': 'tests/foundation/crypto/fuzz/corpus-quic',
                    'executable': 'tests/crypto/fuzz/crd-fuzz-crypto-quic'},
    'comply-rules': {'corpus': 'tests/foundation/comply/fuzz/corpus/rules',
                     'executable': 'tests/comply/fuzz/crd-fuzz-comply-rules'},
    'comply-sanctions': {'corpus': 'tests/foundation/comply/fuzz/corpus/sanctions',
                         'executable': 'tests/comply/fuzz/crd-fuzz-comply-sanctions'},
    'hesap-erasure': {'corpus': 'tests/numerics/hesap-net/fuzz/corpus',
                      'executable': 'tests/hesap-net/fuzz/crd-fuzz-hesap-erasure'},
    'hesap-flexfec': {'corpus': 'tests/numerics/hesap-net/fuzz/corpus-flexfec',
                      'executable': 'tests/hesap-net/fuzz/crd-fuzz-hesap-flexfec'},
    'hesap-link': {'corpus': 'tests/numerics/hesap-net/fuzz/corpus-link',
                   'executable': 'tests/hesap-net/fuzz/crd-fuzz-hesap-link'},
    'hesap-raptorq': {'corpus': 'tests/numerics/hesap-net/fuzz/corpus-raptorq',
                       'executable': 'tests/hesap-net/fuzz/crd-fuzz-hesap-raptorq'},
    'hesap-red': {'corpus': 'tests/numerics/hesap-net/fuzz/corpus-red',
                  'executable': 'tests/hesap-net/fuzz/crd-fuzz-hesap-red'},
    'hesap-estimators': {'corpus': 'tests/numerics/hesap-net/fuzz/corpus-estimators',
                         'executable': 'tests/hesap-net/fuzz/crd-fuzz-hesap-estimators'},
    'hesap-clock': {'corpus': 'tests/numerics/hesap-net/fuzz/corpus-clock',
                    'executable': 'tests/hesap-net/fuzz/crd-fuzz-hesap-clock'},
    'hesap-motion': {'corpus': 'tests/numerics/hesap-net/fuzz/corpus-motion',
                     'executable': 'tests/hesap-net/fuzz/crd-fuzz-hesap-motion'},
    'hesap-quantize': {'corpus': 'tests/numerics/hesap-net/fuzz/corpus-quantize',
                       'executable': 'tests/hesap-net/fuzz/crd-fuzz-hesap-quantize'},
}
LIMITS = {'max_len': 65536, 'timeout': 10, 'rss_limit_mb': 2048, 'malloc_limit_mb': 256}
STAT_PATTERN = re.compile(r'^stat::(\w+):\s+(\d+)', re.MULTILINE)
ARTIFACT_PREFIXES = ('crash-', 'timeout-', 'oom-', 'leak-', 'slow-unit-')


class FuzzError(Exception):
    pass


def executable(build, target, libfuzzer):
    path = Path(build) / TARGETS[target]['executable']
    if libfuzzer:
        path = path.with_name(path.name + '-libfuzzer')
    if os.name == 'nt':
        path = path.with_suffix('.exe')
    if not path.is_file():
        kind = 'libFuzzer executable (configure with -DCRD_ENABLE_FUZZER=ON under clang)' if libfuzzer else 'replay executable'
        raise FuzzError(f'{path} does not exist: build the {kind} first')
    return path


def corpus_directory(target):
    path = ROOT / TARGETS[target]['corpus']
    if not path.is_dir():
        raise FuzzError(f'{path} is not a directory')
    return path


def targets_of(name):
    if name == 'all':
        return list(TARGETS)
    if name not in TARGETS:
        raise FuzzError(f'unknown target {name!r}; known: {", ".join(TARGETS)}')
    return [name]


def limit_arguments(limits):
    return [f'-{key}={value}' for key, value in limits.items()]


def parse_stats(text):
    return {key: int(value) for key, value in STAT_PATTERN.findall(text)}


def artifacts_in(directory):
    return sorted(path for path in Path(directory).iterdir() if path.name.startswith(ARTIFACT_PREFIXES))


def run_target(build, target, seconds, jobs, scratch, limits, extra):
    """One bounded libFuzzer run on a working copy of the committed corpus; returns the board record."""
    program = executable(build, target, libfuzzer=True)
    committed = corpus_directory(target)
    work = Path(scratch) / target
    working_corpus = work / 'corpus'
    artifacts = work / 'artifacts'
    if working_corpus.exists():
        shutil.rmtree(working_corpus)
    shutil.copytree(committed, working_corpus)
    artifacts.mkdir(parents=True, exist_ok=True)
    # A reused scratch keeps earlier findings, which this run's record does not claim (a finding written again counts:
    # libFuzzer names it by its content), and drops the earlier workers' logs, whose statistics would add up here.
    earlier = {path.name: path.stat().st_mtime_ns for path in artifacts_in(artifacts)}
    for log in work.glob('fuzz-*.log'):
        log.unlink()
    command = [str(program), str(working_corpus), f'-max_total_time={seconds}', '-print_final_stats=1',
               f'-artifact_prefix={artifacts.as_posix()}/', *limit_arguments(limits)]
    if jobs > 1:
        command += [f'-jobs={jobs}', f'-workers={jobs}']
    command += extra
    started = time.monotonic()
    result = subprocess.run(command, cwd=str(work), capture_output=True, text=True, encoding='utf-8', errors='replace')
    wall = round(time.monotonic() - started, 1)
    output = result.stdout + result.stderr
    (work / 'fuzzer.log').write_text(output, encoding='utf-8')
    stats = parse_stats(output)
    if jobs > 1:
        for log in sorted(work.glob('fuzz-*.log')):
            for key, value in parse_stats(log.read_text(encoding='utf-8', errors='replace')).items():
                stats[key] = stats.get(key, 0) + value
    record = {'target': target, 'seconds': seconds, 'wall_seconds': wall, 'exit_code': result.returncode,
              'limits': limits, 'jobs': jobs, 'corpus_before': len(list(committed.iterdir())),
              'corpus_after': len(list(working_corpus.iterdir())),
              'artifacts': [path.name for path in artifacts_in(artifacts)
                            if earlier.get(path.name) != path.stat().st_mtime_ns], 'stats': stats,
              'working_corpus': str(working_corpus), 'log': str(work / 'fuzzer.log')}
    return record


def merge_target(build, target, source):
    """libFuzzer -merge=1: add to the committed corpus only the units of `source` that add coverage."""
    program = executable(build, target, libfuzzer=True)
    committed = corpus_directory(target)
    before = {path.name for path in committed.iterdir()}
    command = [str(program), '-merge=1', str(committed), str(source), *limit_arguments(LIMITS)]
    result = subprocess.run(command, capture_output=True, text=True, encoding='utf-8', errors='replace')
    if result.returncode != 0:
        raise FuzzError(f'merge failed with exit code {result.returncode}:\n{result.stdout}{result.stderr}')
    after = {path.name for path in committed.iterdir()}
    return sorted(after - before)


def minimize_artifact(build, target, artifact, scratch, runs):
    program = executable(build, target, libfuzzer=True)
    work = Path(scratch) / target / 'minimize'
    work.mkdir(parents=True, exist_ok=True)
    command = [str(program), '-minimize_crash=1', f'-runs={runs}', f'-artifact_prefix={work.as_posix()}/',
               str(artifact), *limit_arguments(LIMITS)]
    result = subprocess.run(command, cwd=str(work), capture_output=True, text=True, encoding='utf-8', errors='replace')
    (work / 'minimize.log').write_text(result.stdout + result.stderr, encoding='utf-8')
    minimized = sorted(work.glob('minimized-*'), key=lambda path: path.stat().st_size)
    return minimized[0] if minimized else Path(artifact)


def adopt_artifact(target, artifact):
    """Copy a (minimized) artifact into the committed corpus under libFuzzer's content-hash name."""
    import hashlib
    data = Path(artifact).read_bytes()
    name = hashlib.sha1(data).hexdigest()
    destination = corpus_directory(target) / name
    destination.write_bytes(data)
    return destination


def replay_target(build, target, verbose):
    program = executable(build, target, libfuzzer=False)
    command = [str(program)] + (['--verbose'] if verbose else []) + [str(corpus_directory(target))]
    result = subprocess.run(command, capture_output=True, text=True, encoding='utf-8', errors='replace')
    return result.returncode, result.stdout + result.stderr


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('command', choices=('run', 'merge', 'minimize', 'adopt', 'replay'))
    parser.add_argument('--build', required=True, help='configured build directory')
    parser.add_argument('--target', default='all', help='target name or "all"')
    parser.add_argument('--seconds', type=int, default=600, help='run: -max_total_time per target')
    parser.add_argument('--jobs', type=int, default=1, help='run: parallel libFuzzer jobs')
    parser.add_argument('--scratch', help='run/minimize: scratch directory (default: a temporary directory)')
    parser.add_argument('--from', dest='source', help='merge: working corpus directory to merge from')
    parser.add_argument('--artifact', help='minimize/adopt: the artifact file')
    parser.add_argument('--runs', type=int, default=10000, help='minimize: -runs')
    parser.add_argument('--output', help='run: write the board records as JSON')
    parser.add_argument('--verbose', action='store_true')
    parser.add_argument('--max-len', type=int, default=LIMITS['max_len'])
    parser.add_argument('--timeout', type=int, default=LIMITS['timeout'])
    parser.add_argument('--rss-limit-mb', type=int, default=LIMITS['rss_limit_mb'])
    parser.add_argument('--malloc-limit-mb', type=int, default=LIMITS['malloc_limit_mb'])
    parser.add_argument('extra', nargs='*', help='run: extra libFuzzer flags after --')
    args = parser.parse_args(argv)
    limits = {'max_len': args.max_len, 'timeout': args.timeout, 'rss_limit_mb': args.rss_limit_mb,
              'malloc_limit_mb': args.malloc_limit_mb}
    build = Path(args.build) if os.path.isabs(args.build) else ROOT / args.build
    try:
        names = targets_of(args.target)
        if args.command == 'run':
            scratch = Path(args.scratch) if args.scratch else Path(tempfile.mkdtemp(prefix='crd-fuzz-'))
            records = []
            for name in names:
                record = run_target(build, name, args.seconds, args.jobs, scratch, limits, args.extra)
                records.append(record)
                stats = record['stats']
                print(f'{name}: exit {record["exit_code"]}, {record["wall_seconds"]} s, '
                      f'{stats.get("number_of_executed_units", 0)} executions '
                      f'({stats.get("average_exec_per_sec", 0)}/s), corpus {record["corpus_before"]} -> '
                      f'{record["corpus_after"]}, new units {stats.get("new_units_added", 0)}, '
                      f'peak rss {stats.get("peak_rss_mb", 0)} MiB, artifacts {len(record["artifacts"])}')
                for artifact in record['artifacts']:
                    print(f'  finding: {artifact}')
            if args.output:
                Path(args.output).write_text(json.dumps({'schema': 'cerid-fuzz-board/1', 'build': str(build),
                                                         'runs': records}, indent=2), encoding='utf-8')
            return 1 if any(record['artifacts'] for record in records) else 0
        if args.command == 'merge':
            if not args.source:
                raise FuzzError('merge needs --from <working corpus>')
            for name in names:
                added = merge_target(build, name, args.source)
                print(f'{name}: {len(added)} unit(s) added to the committed corpus' + (': ' + ', '.join(added) if added else ''))
            return 0
        if args.command == 'minimize':
            if len(names) != 1 or not args.artifact:
                raise FuzzError('minimize needs one --target and --artifact')
            scratch = Path(args.scratch) if args.scratch else Path(tempfile.mkdtemp(prefix='crd-fuzz-'))
            result = minimize_artifact(build, names[0], args.artifact, scratch, args.runs)
            print(f'{names[0]}: minimized artifact {result} ({result.stat().st_size} bytes)')
            return 0
        if args.command == 'adopt':
            if len(names) != 1 or not args.artifact:
                raise FuzzError('adopt needs one --target and --artifact')
            destination = adopt_artifact(names[0], args.artifact)
            print(f'{names[0]}: adopted as {destination.relative_to(ROOT).as_posix()}')
            return 0
        failed = 0
        for name in names:
            code, output = replay_target(build, name, args.verbose)
            print(f'{name}: exit {code}\n{output.strip()}')
            failed += code != 0
        return 1 if failed else 0
    except FuzzError as error:
        print(f'fuzz: {error}', file=sys.stderr)
        return 2


if __name__ == '__main__':
    sys.exit(main())
