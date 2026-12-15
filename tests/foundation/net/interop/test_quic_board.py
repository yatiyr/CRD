#!/usr/bin/env python3
"""What quic_board.py's --netem link refuses and what its checks prove (NET-PATH): the spec it accepts, the setup it
installs and the setups install() refuses, a run's report without the client's work time refused, and Link.check()
failing a run whose trains crossed the link whole, whose datagrams lo's ingress or its redirect dropped, whose
datagrams missed netem, or whose drops are a queue's, not the random loss's; --cross's pairs, each end run and checked
as its own program, with the sleeps and system time columns; --host-buffer's arm; --turn's arms, their checks and
relay table; and the arms' order reversed every other round; a link's table, read from each run (a lossless one's
too). No build, no namespace. Run: python tests/foundation/net/interop/test_quic_board.py.
"""
from pathlib import Path
import argparse
import contextlib
import io
import json
import re
import sys
import unittest
from unittest import mock

sys.path.insert(0, str(Path(__file__).resolve().parent))
import quic_board  # noqa: E402

Link = quic_board.Link


def reading(own_drops=0, packets=0, drops=0, qlen=0, redirect_drops=0):
    """`tc -s -j qdisc show` and `tc -s -j filter show dev lo ingress` after the link's install: lo's ingress, its
    redirect to the ifb and the ifb's netem, whose packets and drops the ingress and the redirect counted first."""
    entered = packets + drops + qlen + own_drops + redirect_drops
    qdiscs = [{'kind': 'noqueue', 'handle': '0:', 'dev': 'lo', 'root': True, 'packets': 0, 'drops': 0, 'qlen': 0},
              {'kind': 'ingress', 'handle': 'ffff:', 'dev': 'lo', 'packets': entered, 'drops': own_drops, 'qlen': 0},
              {'kind': 'netem', 'handle': '10:', 'dev': 'ifb0', 'root': True, 'packets': packets, 'drops': drops,
               'qlen': qlen}]
    filters = [{'parent': 'ffff:', 'kind': 'matchall'},
               {'parent': 'ffff:', 'kind': 'matchall', 'options': {'handle': 1, 'actions': [
                   {'order': 1, 'kind': 'mirred', 'mirred_action': 'redirect', 'to_dev': 'ifb0',
                    'stats': {'packets': entered - own_drops, 'drops': redirect_drops, 'qlen': 0}}]}}]
    return Link.counters(json.dumps(qdiscs), json.dumps(filters))


def setup(segments=1, ifb_root='netem', ingress=True, to_dev='ifb0'):
    """What install() reads back: lo's link, every qdisc (a netem on another device among them) and lo's ingress
    filters."""
    lo = [{'ifname': 'lo', 'mtu': 65536, 'gso_max_size': 65536, 'gso_max_segs': segments}]
    qdiscs = [{'kind': 'noqueue', 'dev': 'lo', 'root': True}, {'kind': 'netem', 'dev': 'ifb1', 'root': True}]
    qdiscs += [{'kind': ifb_root, 'dev': 'ifb0', 'root': True}] if ifb_root else []
    qdiscs += [{'kind': 'ingress', 'dev': 'lo', 'parent': 'ffff:fff1'}] if ingress else []
    filters = [{'parent': 'ffff:', 'kind': 'matchall', 'options': {'actions': [
        {'kind': 'mirred', 'mirred_action': 'redirect', 'direction': 'egress', 'to_dev': to_dev}]}}]
    return json.dumps(lo), json.dumps(qdiscs), json.dumps(filters if ingress else [])


def ends(sent, received=None, messages=None):
    """The two ends' reports: `sent` datagrams between them, the client sending a tenth (its ACKs)."""
    received = sent if received is None else received
    messages = received if messages is None else messages
    return ({'datagrams_sent': str(sent // 10), 'datagrams_received': str(received - received // 10),
             'receive_messages': str(messages - messages // 10)},
            {'datagrams_sent': str(sent - sent // 10), 'datagrams_received': str(received // 10),
             'receive_messages': str(messages // 10)})


class Spec(unittest.TestCase):
    def test_loss_forms(self):
        self.assertEqual(Link('delay 10ms limit 100000').loss, 0.0)
        self.assertAlmostEqual(Link('delay 10ms loss 0.1% limit 100000').loss, 0.001)
        self.assertAlmostEqual(Link('loss random 2% 25% limit 9000 rate 1gbit').loss, 0.02)

    def test_delay_forms(self):
        self.assertEqual(Link('loss 1% limit 9000').delay, 0.0)
        for spec, delay in (('delay 10ms limit 9000', 0.01), ('delay 250us 50us limit 9000', 250e-6),
                            ('limit 9000 delay 1.5s', 1.5)):
            with self.subTest(spec=spec):
                self.assertAlmostEqual(Link(spec).delay, delay)

    def test_refusals(self):
        for spec in ('delay 10ms loss 0.1%', 'loss 1% duplicate 1% limit 9000', 'loss state 1% 10% limit 9000',
                     'loss gemodel 1% limit 9000', 'limit 9000 loss', 'delay 10msec limit 9000', 'delay ms limit 9000',
                     'limit 9000 delay'):
            with self.subTest(spec=spec), self.assertRaises(argparse.ArgumentTypeError):
                Link(spec)

    def test_commands(self):
        commands = Link('rate 1gbit delay 10ms loss 0.1% limit 100000').commands()
        self.assertEqual(commands[0], ['ip', 'link', 'set', 'lo', 'up', 'gso_max_segs', '1'])
        self.assertEqual(commands[1], ['ip', 'link', 'add', 'ifb0', 'type', 'ifb'])
        self.assertEqual(commands[4][-4:], ['egress', 'redirect', 'dev', 'ifb0'])
        self.assertEqual(commands[5][:9], ['tc', 'qdisc', 'add', 'dev', 'ifb0', 'root', 'handle', '10:', 'netem'])
        self.assertEqual(commands[5][-8:], ['rate', '1gbit', 'delay', '10ms', 'loss', '0.1%', 'limit', '100000'])

    def test_setup_proven(self):
        Link.prove(*setup())
        for broken, cause in ((setup(segments=64), 'trains of 64 datagrams whole'),
                              (setup(ifb_root='tbf'), 'no netem root on ifb0'),
                              (setup(ingress=False), 'no netem root on ifb0'),
                              (setup(ifb_root=None), 'no netem root on ifb0'),
                              (setup(to_dev='ifb1'), 'redirects nothing to ifb0')):
            with self.subTest(cause=cause), self.assertRaisesRegex(SystemExit, cause):
                Link.prove(*broken)

    def test_failed_command_named(self):
        ran = mock.Mock(returncode=0, stderr='')
        failed = mock.Mock(returncode=2, stderr='Error: Unknown device type.\n')
        refused = '`ip link add ifb0 type ifb` failed: Error: Unknown device type.'
        with mock.patch.object(quic_board.subprocess, 'run', side_effect=[ran, failed]) as run, \
                self.assertRaisesRegex(SystemExit, refused):
            Link('delay 10ms limit 100000').install()
        self.assertEqual(run.call_count, 2)


class Help(unittest.TestCase):
    def test_help_formats(self):
        # argparse substitutes %-style fields into help: an undoubled % in --netem's example broke --help.
        self.assertIn("loss 0.1% limit 100000'", ' '.join(quic_board.parser().format_help().split()))


class Report(unittest.TestCase):
    arm = quic_board.Arm('msquic', 'board', group=False)

    def ends(self, work_ns='250000000'):
        common = {'connections': '1', 'established': '1', 'cipher': 'aes128', 'version': '1', 'group': 'unreported'}
        common.update({key: '7' for key in quic_board.COUNTS})
        client = dict(common, bytes_sent='4096')
        if work_ns is not None:
            client['work_ns'] = work_ns
        return client, dict(common, bytes_received='4096')

    def check(self, reports):
        quic_board.check(self.arm, (0, 0), reports, 1, 4096, False, 1, '')

    def test_work_time_kept(self):
        self.check(self.ends())

    def test_work_time_required(self):
        # The wall is the client's work time: a client that reports none, or none taken, fails the run.
        for work_ns in (None, '0', 'soon'):
            with self.subTest(work_ns=work_ns), self.assertRaisesRegex(AssertionError, 'work_ns'):
                self.check(self.ends(work_ns))


def report(own, connections=1):
    """One end's report as a run with `connections` connections and one burst leaves it: crd-net's program (`own`)
    with its group, loop, levels and trims, or msquic's without."""
    report = {'connections': str(connections), 'established': str(connections), 'cipher': 'aes128', 'version': '1',
              'group': quic_board.GROUP if own else 'unreported'}
    report.update({key: '7' for key in quic_board.COUNTS})
    if own:
        report.update({key: '3' for key in quic_board.OWN + quic_board.LEVELS})
        report.update(exchanges=str(connections), due='0', missed='0', probe_least_ns='0', idle_most_ns='0')
    return report


def row(own_server, own_client, sleeps, system):
    """A bulk slope as board() keeps it: (CPU both, server, client, wall, counts, peaks, levels) per byte; `system` in
    seconds per MiB."""
    counts = {(role, key): 1 / quic_board.MIB for role in ('client', 'server') for key in quic_board.COUNTS}
    for role, own in (('server', own_server), ('client', own_client)):
        counts.update({(role, key): 1 / quic_board.MIB for key in (quic_board.OWN if own else ())})
        counts[(role, 'sleeps')] = sleeps[role] / quic_board.MIB
        counts[(role, 'system')] = system[role] / quic_board.MIB
    levels = {(role, key): 1 for role in ('client', 'server') for key in quic_board.LEVELS}
    return 2e-9, 1e-9, 1e-9, 1e-9, counts, (1, 1), levels


class Trims(unittest.TestCase):
    arm = quic_board.Arm('crd-net', 'crd', offload=True, trims=True)

    @staticmethod
    def counts(due):
        return {(role, key): value for role in ('server', 'client')
                for key, value in (('trimmed', due), ('allocations', due), ('due', due))}

    def test_a_long_gap_never_due_names_each_runs_probe_period_and_idle(self):
        tries = [{(role, key): value for role in ('server', 'client')
                  for key, value in (('probe_least_ns', probe), ('idle_most_ns', 301_000_000))}
                 for probe in (52_700_000, 61_000_000, 55_500_000)]
        expected = ('in 3 runs the server began no burst 300 ms apart with its trim due \\(run 1: probe period 52.7 '
                    'ms at least, idle 301.0 ms at most; run 2: probe period 61.0 ms .*; run 3: probe period 55.5 ms')
        with self.assertRaisesRegex(AssertionError, expected):
            quic_board.check_allocations(self.arm, 300, (20, 300), self.counts(0), tries)
        quic_board.check_allocations(self.arm, 300, (20, 300), self.counts(1), tries[:1])

    def test_a_trim_reporting_end_owes_what_decided_due(self):
        client = dict(report(True), bytes_sent='4096', work_ns='9')
        del client['idle_most_ns']
        with self.assertRaisesRegex(AssertionError, 'the client reported idle_most_ns=None'):
            quic_board.check(self.arm, (0, 0), (client, dict(report(True), bytes_received='4096')), 1, 4096, False,
                             1, '')


class Crossed(unittest.TestCase):
    cerid = quic_board.Arm('crd-net', 'crd', offload=True, trims=True)
    msquic = quic_board.Arm('msquic', 'msq', group=False)
    cerid_client = quic_board.Arm('msquic server, crd-net client', 'crd', offload=True, trims=True, server=msquic)
    msquic_client = quic_board.Arm('crd-net server, msquic client', 'msq', group=False, server=cerid)

    def test_each_end_its_own_program(self):
        for arm, server, client in ((self.cerid_client, 'msq', 'crd'), (self.msquic_client, 'crd', 'msq')):
            for role, program in (('server', server), ('client', client)):
                command = arm.command(role, 4433, 1, 1, 4096, 65536, False)
                with self.subTest(arm=arm.name, role=role):
                    self.assertEqual(command[0], program)
                    self.assertEqual('--group' in command, program == 'crd')
                    self.assertEqual(command[command.index('--offload') + 1] if '--offload' in command else None,
                                     '1' if program == 'crd' else None)

    def test_own_only_when_both_ends_are_cerid(self):
        self.assertTrue(self.cerid.own())
        for arm in (self.msquic, self.cerid_client, self.msquic_client):
            with self.subTest(arm=arm.name):
                self.assertFalse(arm.own())

    def test_each_end_checked_as_its_program(self):
        quic_board.check(self.cerid_client, (0, 0), (dict(report(True), bytes_sent='4096', work_ns='9'),
                                                    dict(report(False), bytes_received='4096')), 1, 4096, False, 1, '')
        quic_board.check(self.msquic_client, (0, 0), (dict(report(False), bytes_sent='4096', work_ns='9'),
                                                     dict(report(True), bytes_received='4096')), 1, 4096, False, 1, '')
        # crd-net's end still owes its own reports in a crossed pair, and msquic's end is not held to them.
        client = dict(report(True), bytes_sent='4096', work_ns='9', exchanges='0')
        with self.assertRaisesRegex(AssertionError, 'the client did 0 exchanges'):
            quic_board.check(self.cerid_client, (0, 0), (client, dict(report(False), bytes_received='4096')), 1, 4096,
                             False, 1, '')
        server = dict(report(True), bytes_received='4096', group='unreported')
        with self.assertRaisesRegex(AssertionError, 'the server negotiated group=unreported'):
            quic_board.check(self.msquic_client, (0, 0), (dict(report(False), bytes_sent='4096', work_ns='9'), server),
                             1, 4096, False, 1, '')

    def test_guarded_ends_proven_guarded(self):
        guarded = quic_board.Arm('crd-net, guarded', 'crd', offload=True, trims=True, guarded=2)
        reach = {'guarded': '1', 'consent_refused': '0', 'multiplexed': '5', 'foreign': '0'}

        def ends(**changed):
            client = dict(report(True), bytes_sent='4096', work_ns='9', **reach)
            server = dict(report(True), bytes_received='4096', **dict(reach, **changed))
            return client, server

        quic_board.check(guarded, (0, 0), ends(), 1, 4096, False, 1, '')
        # An end whose connection ran free, lost a datagram to consent, carried no STUN, dropped a foreign datagram,
        # or reported none of it fails the run.
        for key, value in (('guarded', '0'), ('consent_refused', '1'), ('multiplexed', '0'), ('foreign', '2'),
                           ('guarded', None)):
            changed = {key: value} if value is not None else {}
            client, server = ends(**changed)
            if value is None:
                del server[key]
            with self.subTest(key=key, value=value), \
                    self.assertRaisesRegex(AssertionError, f'the server reported {key}='):
                quic_board.check(guarded, (0, 0), (client, server), 1, 4096, False, 1, '')
        # An unguarded arm is not held to them.
        quic_board.check(self.cerid, (0, 0), (dict(report(True), bytes_sent='4096', work_ns='9'),
                                              dict(report(True), bytes_received='4096')), 1, 4096, False, 1, '')

    def test_watched_ends_proven_watching(self):
        watched = quic_board.Arm('crd-net, guarded and watched', 'crd', offload=True, trims=True, guarded=2, watch=True)
        reach = {'guarded': '1', 'consent_refused': '0', 'multiplexed': '5', 'foreign': '0', 'watching': '1',
                 'watch_reads': '1', 'bases_lost': '0'}

        def ends(**changed):
            client = dict(report(True), bytes_sent='4096', work_ns='9', **reach)
            client['wait_handles'] = client['waits']
            server = dict(report(True), bytes_received='4096', **reach)
            server['wait_handles'] = server['waits']
            server.update(changed)
            return client, server

        quic_board.check(watched, (0, 0), ends(), 1, 4096, False, 1, '')
        # An end whose watch took no notices (its handle in no wait), never read, lost its base, or reported none of
        # it fails the run.
        for key, value in (('watching', '0'), ('watch_reads', '0'), ('bases_lost', '1'), ('watching', None)):
            client, server = ends(**({key: value} if value is not None else {}))
            if value is None:
                del server[key]
            with self.subTest(key=key, value=value), \
                    self.assertRaisesRegex(AssertionError, f'the server reported {key}='):
                quic_board.check(watched, (0, 0), (client, server), 1, 4096, False, 1, '')
        # An end that left the watch's handle out of any wait, never waited, or reported no such count fails the run.
        for changed in ({'wait_handles': '0'}, {'waits': '0', 'wait_handles': '0'}, {'wait_handles': None}):
            client, server = ends(**{key: value for key, value in changed.items() if value is not None})
            if changed.get('wait_handles', '') is None:
                del server['wait_handles']
            with self.subTest(changed=changed), self.assertRaisesRegex(AssertionError, 'the server waited'):
                quic_board.check(watched, (0, 0), (client, server), 1, 4096, False, 1, '')
        # A guarded arm without the watch is not held to them.
        guarded = quic_board.Arm('crd-net, guarded', 'crd', offload=True, trims=True, guarded=2)
        quic_board.check(guarded, (0, 0), ends(watching='0', watch_reads='0'), 1, 4096, False, 1, '')

    def test_watched_arm_beside_the_guarded_one(self):
        arms = self.arms_of('--workload', 'bytes', '--guarded', '2', '--watch')
        self.assertEqual(list(arms), ['crd-net', 'crd-net, guarded', 'crd-net, guarded and watched',
                                      'crd-net, no offload'])
        for name, arm in arms.items():
            for role in ('server', 'client'):
                with self.subTest(arm=name, role=role):
                    command = arm.command(role, 4433, 1, 1, 4096, 65536, False)
                    self.assertEqual('--watch' in command, name == 'crd-net, guarded and watched')
                    if '--watch' in command:
                        self.assertEqual(command[command.index('--watch') + 1], '1')
                        self.assertEqual(command[command.index('--guarded') + 1], '2')
        with self.assertRaises(SystemExit), contextlib.redirect_stderr(io.StringIO()):
            self.arms_of('--workload', 'bytes', '--watch')

    def test_open_sockets_proven_in_every_wait(self):
        arm = quic_board.Arm('crd-net', 'crd', offload=True, trims=True, open_sockets=2)

        def ends(**changed):
            client = dict(report(True), bytes_sent='4096', work_ns='9', wait_sockets='9')
            server = dict(report(True), bytes_received='4096', **dict({'wait_sockets': '9'}, **changed))
            return client, server

        quic_board.check(arm, (0, 0), ends(), 1, 4096, False, 1, '')
        # An end whose waits saw only its own socket (the one socket's wait), saw an idle socket closed, never waited,
        # or reported none of it fails the run.
        for changed in ({'wait_sockets': '3'}, {'wait_sockets': '8'}, {'waits': '0', 'wait_sockets': '0'},
                        {'wait_sockets': None}):
            client, server = ends(**{key: value for key, value in changed.items() if value is not None})
            if changed.get('wait_sockets', '') is None:
                del server['wait_sockets']
            with self.subTest(changed=changed), self.assertRaisesRegex(AssertionError, 'the server waited'):
                quic_board.check(arm, (0, 0), (client, server), 1, 4096, False, 1, '')
        # An arm without them is not held to the count.
        quic_board.check(self.cerid, (0, 0), (dict(report(True), bytes_sent='4096', work_ns='9'),
                                              dict(report(True), bytes_received='4096')), 1, 4096, False, 1, '')

    def test_timestamped_ends_proven_unrefused(self):
        arm = quic_board.Arm('crd-net, timestamped', 'crd', offload=True, trims=True, receive_timestamps=32)

        def ends(client_changed=None, server_changed=None):
            client = dict(report(True), bytes_sent='4096', work_ns='9', timed='40', timestamps_refused='0')
            server = dict(report(True), bytes_received='4096', timed='0', timestamps_refused='0')
            client.update(client_changed or {})
            server.update(server_changed or {})
            return client, server

        quic_board.check(arm, (0, 0), ends(), 1, 4096, False, 1, '')
        # An end that refused a report, or reported neither count, and a client that sent bytes with none of its
        # packets timed, fail the run.
        for name, changed, message in (('server', {'timestamps_refused': '1'}, 'the server refused 1'),
                                       ('client', {'timestamps_refused': '3'}, 'the client refused 3'),
                                       ('server', {'timed': ''}, 'the server reported timed=None'),
                                       ('client', {'timestamps_refused': ''}, 'the client reported timed=40'),
                                       ('client', {'timed': '0'}, 'none of its packets was timed')):
            client, server = ends(changed if name == 'client' else None, changed if name == 'server' else None)
            with self.subTest(name=name, changed=changed), self.assertRaisesRegex(AssertionError, message):
                quic_board.check(arm, (0, 0), (client, server), 1, 4096, False, 1, '')
        # A client that sent no bytes owes no timed packet, and an arm that does not ask is not held to the counts.
        quic_board.check(arm, (0, 0), ends({'timed': '0', 'bytes_sent': '0'}, {'bytes_received': '0'}), 1, 0, False,
                         1, '')
        quic_board.check(self.cerid, (0, 0), (dict(report(True), bytes_sent='4096', work_ns='9'),
                                              dict(report(True), bytes_received='4096')), 1, 4096, False, 1, '')

    def test_sleeps_column_and_waits_rows(self):
        arms = [self.cerid, self.msquic, self.cerid_client, self.msquic_client]
        owns = {self.cerid.name: (True, True), self.msquic.name: (False, False),
                self.cerid_client.name: (False, True), self.msquic_client.name: (True, False)}
        results = {(arm.name, 'bytes'): [row(*owns[arm.name], {'server': 6000 + index, 'client': 400 + index},
                                             {'server': (150 + index) / 1e6, 'client': (1400 + index) / 1e6})]
                   for index, arm in enumerate(arms)}
        text = quic_board.table(arms, results, {'bytes': (1, 2)})
        bulk, _, waits = text.partition('client waits')
        self.assertIn('server sleeps per MiB | client sleeps per MiB | server system us per MiB | '
                      'client system us per MiB |', bulk)
        for index, arm in enumerate(arms):
            with self.subTest(arm=arm.name):
                cells = rf'\| {6000 + index:,.1f} \| {400 + index:.1f} \| {150 + index} \| {1400 + index:,} \|\n'
                self.assertRegex(bulk, rf'\| {re.escape(arm.name)} \|[^\n]* ' + cells)
                self.assertEqual(f'| {arm.name} |' in waits, arm is self.cerid)

    def test_every_other_round_reversed(self):
        arms = [self.cerid, self.msquic, self.cerid_client, self.msquic_client]
        taken = []

        def slope(arm, *_):
            taken.append(arm.name)
            return row(True, True, {'server': 1, 'client': 1}, {'server': 1e-6, 'client': 1e-6})

        with mock.patch.object(quic_board, 'slope', slope), contextlib.redirect_stderr(io.StringIO()):
            results = quic_board.board(arms, 3, {'bytes': (1, 2)}, 1, 65536, 4096, (20, 300))
        names = [arm.name for arm in arms]
        self.assertEqual(taken, names + names[::-1] + names)
        for name in names:
            with self.subTest(arm=name):
                self.assertEqual(len(results[(name, 'bytes')]), 3)

    def test_cross_needs_msquic(self):
        argv = sys.argv
        sys.argv = ['quic_board.py', '--cerid', 'crd', '--cross']
        try:
            with self.assertRaises(SystemExit) as refused, contextlib.redirect_stderr(io.StringIO()):
                quic_board.main()
        finally:
            sys.argv = argv
        self.assertEqual(refused.exception.code, 2)

    def test_cross_with_asking_pairs_the_asking_server(self):
        argv = sys.argv
        boards = []

        def board(arms, *_):
            boards.append(arms)
            raise AssertionError('stop')

        sys.argv = ['quic_board.py', '--cerid', 'crd', '--msquic', 'msq', '--cross', '--ack-frequency']
        try:
            with mock.patch.object(quic_board, 'board', board), contextlib.redirect_stdout(io.StringIO()):
                quic_board.main()
        finally:
            sys.argv = argv
        arms = {arm.name: arm for arm in boards[0]}
        plain, asked = arms['crd-net server, msquic client'], arms['crd-net server asking, msquic client']
        for arm, asks in ((plain, False), (asked, True)):
            with self.subTest(arm=arm.name):
                server = arm.command('server', 4433, 1, 1, 4096, 65536, False)
                client = arm.command('client', 4433, 1, 1, 4096, 65536, False)
                self.assertEqual((server[0], client[0]), ('crd', 'msq'))
                self.assertEqual('--ack-frequency' in server, asks)
                self.assertNotIn('--ack-frequency', client)
                self.assertFalse(arm.own())

    def test_host_buffer_arm_keeps_the_hosts_default(self):
        argv = sys.argv
        boards = []

        def board(arms, *_):
            boards.append(arms)
            raise AssertionError('stop')

        sys.argv = ['quic_board.py', '--cerid', 'crd', '--host-buffer']
        try:
            with mock.patch.object(quic_board, 'board', board), contextlib.redirect_stdout(io.StringIO()):
                quic_board.main()
        finally:
            sys.argv = argv
        arms = {arm.name: arm for arm in boards[0]}
        for name, keeps in (('crd-net', False), ("crd-net, host's buffer", True)):
            for role in ('server', 'client'):
                with self.subTest(arm=name, role=role):
                    command = arms[name].command(role, 4433, 1, 1, 4096, 65536, False)
                    self.assertEqual(command[-2:] == ['--receive-buffer', '0'], keeps)
                    self.assertEqual('--receive-buffer' in command, keeps)

    def arms_of(self, *flags):
        argv = sys.argv
        boards = []

        def board(arms, *_):
            boards.append(arms)
            raise AssertionError('stop')

        sys.argv = ['quic_board.py', '--cerid', 'crd'] + list(flags)
        try:
            with mock.patch.object(quic_board, 'board', board), contextlib.redirect_stdout(io.StringIO()):
                quic_board.main()
        finally:
            sys.argv = argv
        return {arm.name: arm for arm in boards[0]}

    def version_of(self, arm, role):
        command = arm.command(role, 4433, 1, 1, 4096, 65536, False)
        return command[command.index('--congestion-version') + 1] if '--congestion-version' in command else None

    def test_timestamped_arm_asks_at_both_ends(self):
        arms = self.arms_of('--workload', 'bytes', '--receive-timestamps')
        self.assertEqual(list(arms), ['crd-net', 'crd-net, timestamped', 'crd-net, no offload'])
        for name, arm in arms.items():
            for role in ('server', 'client'):
                with self.subTest(arm=name, role=role):
                    command = arm.command(role, 4433, 1, 1, 4096, 65536, False)
                    asks = name == 'crd-net, timestamped'
                    self.assertEqual('--receive-timestamps' in command, asks)
                    if asks:
                        self.assertEqual(command[command.index('--receive-timestamps') + 1], '32')

    def test_version_arms_pair_one_program(self):
        arms = self.arms_of('--cerid-version', '13', '--baseline-version', '12')
        self.assertEqual(list(arms), ['crd-net', 'crd-net baseline', 'crd-net, no offload'])
        for name, version in (('crd-net', '13'), ('crd-net baseline', '12'), ('crd-net, no offload', '13')):
            for role in ('server', 'client'):
                with self.subTest(arm=name, role=role):
                    self.assertEqual(self.version_of(arms[name], role), version)
                    self.assertEqual(arms[name].command(role, 4433, 1, 1, 4096, 65536, False)[0], 'crd')
        self.assertTrue(arms['crd-net baseline'].trims)

    def test_version_arm_of_another_build_and_the_programs_own(self):
        arms = self.arms_of('--baseline', 'old', '--baseline-version', '12')
        self.assertIsNone(self.version_of(arms['crd-net'], 'client'))
        self.assertEqual(self.version_of(arms['crd-net baseline'], 'client'), '12')
        self.assertEqual(arms['crd-net baseline'].program, 'old')
        self.assertFalse(arms['crd-net baseline'].trims)
        self.assertNotIn('crd-net baseline', self.arms_of())

    def test_baseline_plain_arm_follows_the_programs_own(self):
        # The baseline build's arm without offloads sits beside crd-net's, so a round runs the two in turn.
        arms = self.arms_of('--baseline', 'old', '--baseline-plain')
        self.assertEqual(list(arms), ['crd-net', 'crd-net baseline', 'crd-net, no offload',
                                      'crd-net baseline, no offload'])
        plain = arms['crd-net baseline, no offload']
        self.assertEqual(plain.program, 'old')
        self.assertFalse(plain.offload)
        self.assertFalse(plain.trims)
        self.assertNotIn('crd-net baseline, no offload', self.arms_of('--baseline', 'old'))
        with self.assertRaises(SystemExit), contextlib.redirect_stderr(io.StringIO()):
            self.arms_of('--baseline-plain')

    def test_guarded_arm_only_on_its_own_ends(self):
        # The guarded arm passes its sessions to both ends; no other arm does, a baseline build least of all (an
        # older program refuses the switch).
        arms = self.arms_of('--workload', 'bytes', '--guarded', '3', '--baseline', 'old')
        self.assertEqual(list(arms), ['crd-net', 'crd-net, guarded', 'crd-net baseline', 'crd-net, no offload'])
        for name, arm in arms.items():
            for role in ('server', 'client'):
                with self.subTest(arm=name, role=role):
                    command = arm.command(role, 4433, 1, 1, 4096, 65536, False)
                    guarded = name == 'crd-net, guarded'
                    self.assertEqual('--guarded' in command, guarded)
                    if guarded:
                        self.assertEqual(command[command.index('--guarded') + 1], '3')
                        self.assertEqual(command[0], 'crd')
        self.assertNotIn('crd-net, guarded', self.arms_of('--workload', 'bytes'))

    def test_baseline_guarded_arm_runs_the_baseline_build_guarded(self):
        arms = self.arms_of('--workload', 'bytes', '--guarded', '3', '--baseline', 'old', '--baseline-guarded')
        self.assertEqual(list(arms), ['crd-net', 'crd-net, guarded', 'crd-net baseline, guarded', 'crd-net baseline',
                                      'crd-net, no offload'])
        pair = arms['crd-net baseline, guarded']
        for role in ('server', 'client'):
            with self.subTest(role=role):
                command = pair.command(role, 4433, 1, 1, 4096, 65536, False)
                self.assertEqual(command[0], 'old')
                self.assertEqual(command[command.index('--guarded') + 1], '3')
                self.assertNotIn('--guarded', arms['crd-net baseline'].command(role, 4433, 1, 1, 4096, 65536, False))
        self.assertFalse(pair.trims)
        for flags in (('--workload', 'bytes', '--guarded', '3', '--baseline-guarded'),
                      ('--workload', 'bytes', '--baseline', 'old', '--baseline-guarded')):
            with self.subTest(flags=flags), self.assertRaises(SystemExit), \
                    contextlib.redirect_stderr(io.StringIO()):
                self.arms_of(*flags)

    def test_free_slots_on_this_trees_arms_alone(self):
        arms = self.arms_of('--workload', 'bytes', '--guarded', '2', '--baseline', 'old', '--baseline-guarded',
                            '--free-slots', '3')
        for name, arm in arms.items():
            for role in ('server', 'client'):
                with self.subTest(arm=name, role=role):
                    command = arm.command(role, 4433, 1, 1, 4096, 65536, False)
                    own = 'baseline' not in name
                    self.assertEqual('--free-slots' in command, own)
                    if own:
                        self.assertEqual(command[command.index('--free-slots') + 1], '3')
        self.assertNotIn('--free-slots', self.arms_of()['crd-net'].command('client', 4433, 1, 1, 4096, 65536, False))
        with self.assertRaises(SystemExit), contextlib.redirect_stderr(io.StringIO()):
            self.arms_of('--free-slots', '4')

    def test_relay_paths_on_the_guarded_arms_alone(self):
        arms = self.arms_of('--workload', 'bytes', '--guarded', '2', '--baseline', 'old', '--baseline-guarded',
                            '--relay-paths')
        for name, arm in arms.items():
            for role in ('server', 'client'):
                with self.subTest(arm=name, role=role):
                    command = arm.command(role, 4433, 1, 1, 4096, 65536, False)
                    guarded = 'guarded' in name
                    self.assertEqual('--relay-paths' in command, guarded)
                    if guarded:
                        self.assertEqual(command[command.index('--relay-paths') + 1], '1')
        plain = self.arms_of('--workload', 'bytes', '--guarded', '2')['crd-net, guarded']
        self.assertNotIn('--relay-paths', plain.command('client', 4433, 1, 1, 4096, 65536, False))
        with self.assertRaises(SystemExit), contextlib.redirect_stderr(io.StringIO()):
            self.arms_of('--workload', 'bytes', '--relay-paths')

    def test_turn_arms_relay_one_end_through_their_own_server(self):
        arms = self.arms_of('--workload', 'bytes', '--guarded', '2', '--turn')
        turned = ('crd-net, relayed', 'crd-net, relayed without trains', 'crd-net, relayed without DF',
                  'crd-net, allocated', 'crd-net, server relays')
        self.assertEqual(list(arms), ['crd-net', 'crd-net, guarded', *turned, 'crd-net, no offload'])
        signalled = 'a=candidate:1 1 UDP 16777215 127.0.0.1 40000 typ relay raddr 127.0.0.1 rport 40001'
        for name, only, df in zip(turned, ('1', '1', '1', '0', '1'), ('1', '1', '0', '1', '1')):
            arm = arms[name]
            # The control arm's server reads a datagram a slot; every other joins trains.
            self.assertEqual(arm.turn_command(), ['crd', '--role', 'turn', '--port', '0'] +
                             (['--coalesce', '0'] if name == 'crd-net, relayed without trains' else []))
            client = arm.command('client', 4433, 1, 1, 4096, 65536, False, turn_port=3478, candidate=signalled)
            server = arm.command('server', 0, 1, 1, 4096, 65536, False, turn_port=3478)
            relaying, direct = (server, client) if name == 'crd-net, server relays' else (client, server)
            with self.subTest(arm=name):
                self.assertEqual(relaying[relaying.index('--turn'):relaying.index('--turn') + 6],
                                 ['--turn', '3478', '--relay-only', only, '--relay-df', df])
                self.assertNotIn('--turn', direct)
                # Only a relaying server's client is told its candidate; a relaying client learns the server's host
                # candidate from --port.
                self.assertEqual(client[client.index('--peer-candidate') + 1] if '--peer-candidate' in client else None,
                                 signalled if name == 'crd-net, server relays' else None)
                self.assertNotIn('--peer-candidate', server)
                for command in (client, server):
                    self.assertEqual(command[command.index('--guarded') + 1], '2')
                    self.assertEqual(command[command.index('--relay-paths') + 1], '1')
        # No other arm has a TURN server, the plain guarded one included.
        self.assertTrue(all(arm.turn is None for name, arm in arms.items() if name not in turned))
        self.assertNotIn('--relay-paths', arms['crd-net, guarded'].command('client', 4433, 1, 1, 4096, 65536, False))
        self.assertIn('crd-net, relayed', self.arms_of('--workload', 'bursts', '--guarded', '1', '--turn'))
        with self.assertRaises(SystemExit), contextlib.redirect_stderr(io.StringIO()):
            self.arms_of('--workload', 'bytes', '--turn')

    def test_baseline_turn_arms_beside_this_trees(self):
        # Each of the baseline build's TURN arms follows this tree's, so a round runs the two in turn.
        arms = self.arms_of('--workload', 'bytes', '--guarded', '2', '--turn', '--baseline', 'old', '--baseline-turn')
        turned = [name for name in arms if arms[name].turn]
        self.assertEqual(turned, [f'crd-net{side}, {turn}' for turn in quic_board.TURNS
                                  for side in ('', ' baseline')])
        for turn in quic_board.TURNS:
            ours, theirs = arms[f'crd-net, {turn}'], arms[f'crd-net baseline, {turn}']
            with self.subTest(turn=turn):
                self.assertEqual((ours.program, theirs.program), ('crd', 'old'))
                self.assertEqual(ours.turn, theirs.turn)
                self.assertEqual(theirs.turn_command()[:3], ['old', '--role', 'turn'])
                self.assertEqual(theirs.free_slots, 0)
                self.assertFalse(theirs.trims)
        self.assertNotIn('crd-net baseline, relayed', self.arms_of('--workload', 'bytes', '--guarded', '2', '--turn',
                                                                   '--baseline', 'old'))
        for flags in (('--guarded', '2', '--baseline', 'old'), ('--guarded', '2', '--turn')):
            with self.subTest(flags=flags), self.assertRaises(SystemExit), \
                    contextlib.redirect_stderr(io.StringIO()):
                self.arms_of('--workload', 'bytes', '--baseline-turn', *flags)

    def test_turn_runs_proven_where_their_arm_says(self):
        turn = {'received': '90', 'sent': '88', 'send_dropped': '0', 'truncated': '0', 'trains': '6',
                'relays_opened': '1'}
        relayed = quic_board.Arm('crd-net, relayed', 'crd', offload=True, guarded=2, relay_paths=True, turn='relayed')
        control = quic_board.Arm('crd-net, relayed without trains', 'crd', offload=True, guarded=2, relay_paths=True,
                                 turn='relayed without trains')
        unprobed = quic_board.Arm('crd-net, relayed without DF', 'crd', offload=True, guarded=2, relay_paths=True,
                                  turn='relayed without DF')
        allocated = quic_board.Arm('crd-net, allocated', 'crd', offload=True, guarded=2, relay_paths=True,
                                   turn='allocated')
        server_relays = quic_board.Arm('crd-net, server relays', 'crd', offload=True, guarded=2, relay_paths=True,
                                       turn='server relays')
        through = {'relay_df': '1', 'relayed_path': '1', 'relayed_wrapped': '40', 'relayed_indicated': '2',
                   'relayed_probes': '5', 'relayed_dropped': '0', 'relayed_quic': '30'}
        held = dict(through, relayed_probes='0', relay_df='0')
        beside = {'relay_df': '0', 'relayed_path': '0', 'relayed_wrapped': '0', 'relayed_indicated': '0',
                  'relayed_probes': '0', 'relayed_dropped': '0', 'relayed_quic': '0'}
        # (client, server): the relaying end's report, and the other end's, which relays nothing.
        quic_board.check_turn(relayed, 0, turn, (through, beside), '')
        quic_board.check_turn(control, 0, dict(turn, trains='0'), (through, beside), '')
        quic_board.check_turn(unprobed, 0, turn, (held, beside), '')
        quic_board.check_turn(server_relays, 0, turn, (beside, through), '')
        # The control's server joined a train with its coalescing off.
        with self.assertRaisesRegex(AssertionError, 'joined 6 trains with its coalescing off'):
            quic_board.check_turn(control, 0, turn, (through, beside), '')
        quic_board.check_turn(allocated, 0, turn, (beside, beside), '')
        # A relayed run that went direct, sent nothing as ChannelData, heard nothing through the relay, dropped a
        # datagram, or probed where its arm says it may not or never where it should; a direct one that relayed
        # anything; or an end that reported none of it. The relaying end is the server in `server relays`, whose
        # client relays nothing: a run whose relaying went to the other end fails on both.
        for arm, role, ends, key, value in ((relayed, 'client', (through, beside), 'relayed_path', '0'),
                                            (relayed, 'client', (through, beside), 'relayed_wrapped', '0'),
                                            (relayed, 'client', (through, beside), 'relayed_quic', '0'),
                                            (relayed, 'client', (through, beside), 'relayed_dropped', '1'),
                                            (relayed, 'client', (through, beside), 'relayed_probes', '0'),
                                            (relayed, 'server', (through, beside), 'relayed_quic', '3'),
                                            (relayed, 'server', (through, beside), 'relayed_path', None),
                                            (control, 'client', (through, beside), 'relayed_probes', '0'),
                                            (unprobed, 'client', (held, beside), 'relayed_probes', '3'),
                                            (unprobed, 'client', (held, beside), 'relayed_wrapped', '0'),
                                            (allocated, 'client', (beside, beside), 'relayed_path', '1'),
                                            (allocated, 'client', (beside, beside), 'relayed_wrapped', '3'),
                                            (allocated, 'client', (beside, beside), 'relayed_indicated', '1'),
                                            (allocated, 'client', (beside, beside), 'relayed_quic', '2'),
                                            (allocated, 'client', (beside, beside), 'relayed_dropped', None),
                                            (server_relays, 'server', (beside, through), 'relayed_path', '0'),
                                            (server_relays, 'server', (beside, through), 'relayed_wrapped', '0'),
                                            (server_relays, 'server', (beside, through), 'relayed_quic', '0'),
                                            (server_relays, 'server', (beside, through), 'relayed_probes', '0'),
                                            (server_relays, 'server', (beside, through), 'relayed_dropped', '2'),
                                            (server_relays, 'client', (beside, through), 'relayed_path', '1'),
                                            (server_relays, 'client', (beside, through), 'relayed_wrapped', '7'),
                                            (server_relays, 'client', (beside, through), 'relayed_indicated', '1'),
                                            (server_relays, 'client', (beside, through), 'relayed_probes', '1'),
                                            (server_relays, 'client', (beside, through), 'relayed_quic', None)):
            index = 0 if role == 'client' else 1
            changed = dict(ends[index], **({key: value} if value is not None else {}))
            if value is None:
                del changed[key]
            reports = (changed, ends[1]) if index == 0 else (ends[0], changed)
            with self.subTest(arm=arm.name, role=role, key=key, value=value), \
                    self.assertRaisesRegex(AssertionError, f'the {role} reported {key}='):
                quic_board.check_turn(arm, 0, dict(turn, trains='0') if arm is control else turn, reports, '')
        # The arm's relaying run seen from the wrong end: a client relaying where its server should.
        with self.assertRaisesRegex(AssertionError, 'the server reported relay_df=0'):
            quic_board.check_turn(server_relays, 0, turn, (through, beside), '')
        # An allocation whose DONT-FRAGMENT went otherwise than its arm asked: refused (a host that cannot set DF) or
        # taken without DF, or not reported; and a direct end reporting one.
        for arm, role, ends, value in ((relayed, 'client', (through, beside), '0'),
                                       (unprobed, 'client', (held, beside), '1'),
                                       (relayed, 'client', (through, beside), None),
                                       (server_relays, 'server', (beside, through), '0'),
                                       (server_relays, 'client', (beside, through), '1')):
            index = 0 if role == 'client' else 1
            changed = dict(ends[index], relay_df=value) if value is not None else \
                {key: ends[index][key] for key in ends[index] if key != 'relay_df'}
            reports = (changed, ends[1]) if index == 0 else (ends[0], changed)
            with self.subTest(arm=arm.name, role=role, relay_df=value), \
                    self.assertRaisesRegex(AssertionError, f'the {role} reported relay_df={value}'):
                quic_board.check_turn(arm, 0, turn, reports, '')
        # A TURN server that failed, opened no relay, truncated a datagram or reported none of its counters.
        for changed, pattern in (({'relays_opened': '0'}, 'opened 0 relayed sockets'),
                                 ({'truncated': '1'}, 'truncated 1 datagrams'),
                                 ({'sent': 'x'}, 'the TURN server reported sent=x'),
                                 ({'trains': ''}, 'the TURN server reported trains=')):
            with self.subTest(changed=changed), self.assertRaisesRegex(AssertionError, pattern):
                quic_board.check_turn(relayed, 0, dict(turn, **changed), (through, beside), '')
        with self.assertRaisesRegex(AssertionError, 'the TURN server failed'):
            quic_board.check_turn(relayed, 256, turn, (through, beside), '')

    def test_signalled_candidates_are_sdp_lines(self):
        relays = quic_board.Arm('crd-net, server relays', 'crd', offload=True, guarded=1, relay_paths=True,
                                turn='server relays')
        line = 'a=candidate:1 1 UDP 2130706431 127.0.0.1 40000 typ host'
        self.assertEqual(quic_board.candidate_of(relays, 'client', f'  {line}\n'), line)
        for printed in ('port=40000\n', '', 'candidate:1 1 UDP 2130706431 127.0.0.1 40000 typ host\n'):
            with self.subTest(printed=printed), self.assertRaisesRegex(AssertionError, 'the client signalled'):
                quic_board.candidate_of(relays, 'client', printed)

    def test_relay_table_reads_the_turn_arms_alone(self):
        relayed = quic_board.Arm('crd-net, relayed', 'crd', offload=True, guarded=2, relay_paths=True, turn='relayed')
        counts = {('turn', 'cpu'): 0.5 / quic_board.MIB, ('turn', 'received'): 800 / quic_board.MIB,
                  ('turn', 'sent'): 790 / quic_board.MIB, ('turn', 'send_dropped'): 0.0,
                  ('turn', 'trains'): 25 / quic_board.MIB}
        results = {('crd-net, relayed', 'bytes'): [(1.5 / quic_board.MIB, 0, 0, 0, counts)]}
        self.assertEqual(quic_board.relay_table([self.cerid], results), [])
        lines = quic_board.relay_table([self.cerid, relayed], results)
        self.assertEqual(lines[2], '| crd-net, relayed | 2.0 | 0.5 | 800 | 790 | 0.0 | 25.0 |')
        # A relay that carried nothing reads idle, not its CPU slope's noise.
        idle = {**counts, ('turn', 'received'): 0.0, ('turn', 'sent'): 0.0, ('turn', 'trains'): 0.0}
        lines = quic_board.relay_table([relayed], {('crd-net, relayed', 'bytes'): [(1.5 / quic_board.MIB, 0, 0, 0,
                                                                                  idle)]})
        self.assertEqual(lines[2], '| crd-net, relayed | idle | 0.5 | 0 | 0 | 0.0 | 0.0 |')

    def test_open_sockets_on_every_cerid_arm_the_baseline_included(self):
        arms = self.arms_of('--workload', 'bytes', '--baseline', 'old', '--baseline-plain', '--open-sockets', '1',
                            '--free-slots', '2', '--msquic', 'ms', '--cross')
        for name, arm in arms.items():
            for role in ('server', 'client'):
                with self.subTest(arm=name, role=role):
                    command = arm.command(role, 4433, 1, 1, 4096, 65536, False)
                    own = arm.end(role).offload is not None
                    self.assertEqual('--open-sockets' in command, own)
                    if own:
                        self.assertEqual(command[command.index('--open-sockets') + 1], '1')
        self.assertTrue(arms['crd-net baseline'].open_sockets and arms['crd-net baseline, no offload'].open_sockets)
        self.assertEqual(arms['msquic'].open_sockets, 0)
        self.assertNotIn('--open-sockets', self.arms_of()['crd-net'].command('client', 4433, 1, 1, 4096, 65536, False))
        for flags in (('--open-sockets', '4'), ('--open-sockets', '2', '--free-slots', '2'),
                      ('--workload', 'bytes', '--open-sockets', '1', '--guarded', '2')):
            with self.subTest(flags=flags), self.assertRaises(SystemExit), \
                    contextlib.redirect_stderr(io.StringIO()):
                self.arms_of(*flags)

    def test_guarded_needs_one_connection(self):
        for workload in ('all', 'handshakes', 'memory'):
            with self.subTest(workload=workload), self.assertRaises(SystemExit), \
                    contextlib.redirect_stderr(io.StringIO()):
                self.arms_of('--workload', workload, '--guarded', '1')
        self.assertIn('crd-net, guarded', self.arms_of('--workload', 'bursts', '--guarded', '1'))


class Check(unittest.TestCase):
    link = Link('delay 10ms loss 0.1% limit 100000')
    before = reading(packets=500, drops=3)

    def test_split_link_passes(self):
        # 750,000 datagrams, 744 dropped at random, 12 still queued, 5 port-unreachable answers after an end exited.
        self.assertEqual(self.link.check('arm', self.before, reading(packets=500 + 749261, drops=3 + 744, qlen=12),
                                         ends(750000, 749244), True), 744)

    def test_whole_trains_fail(self):
        # Trains of six crossed whole: netem counts their datagrams, but a receiver reads each train in one message.
        with self.assertRaisesRegex(AssertionError, 'the client received .* trains crossed the link whole'):
            self.link.check('arm', self.before, reading(packets=500 + 749875, drops=3 + 125),
                            ends(750000, 749250, 124875), True)
        # An end whose receive events may join the host's messages (msquic's) proves nothing by them.
        self.link.check('arm', self.before, reading(packets=500 + 749261, drops=3 + 744),
                        ends(750000, 749256, 124876), False)

    def test_drops_before_netem_fail(self):
        for drops in ({'own_drops': 4}, {'redirect_drops': 4}):
            with self.subTest(**drops), self.assertRaisesRegex(AssertionError, 'dropped 4 datagrams before netem'):
                self.link.check('arm', self.before, reading(packets=500 + 749252, drops=3 + 744, **drops),
                                ends(750000, 749252), True)

    def test_missed_datagrams_fail(self):
        with self.assertRaisesRegex(AssertionError, 'datagrams that missed the link'):
            self.link.check('arm', self.before, reading(packets=500 + 699300, drops=3 + 700), ends(750000, 749250),
                            True)

    def test_queue_drops_fail(self):
        with self.assertRaisesRegex(AssertionError, 'its limit overflowed'):
            self.link.check('arm', self.before, reading(packets=500 + 748800, drops=3 + 1200), ends(750000, 748800),
                            True)

    def test_too_few_drops_fail(self):
        with self.assertRaisesRegex(AssertionError, 'too few for its loss'):
            self.link.check('arm', self.before, reading(packets=500 + 749900, drops=3 + 100), ends(750000, 749900),
                            True)

    def test_lossless_link_drops_nothing(self):
        lossless = Link('rate 1gbit delay 10ms limit 100000')
        lossless.check('arm', reading(), reading(packets=1000), ends(1000), True)
        with self.assertRaisesRegex(AssertionError, 'its limit overflowed'):
            lossless.check('arm', reading(), reading(packets=999, drops=1), ends(1000, 999), True)

    def test_too_many_packets_fail(self):
        with self.assertRaisesRegex(AssertionError, 'packets the ends did not send'):
            self.link.check('arm', self.before, reading(packets=500 + 1500, drops=3), ends(1000), True)


class Lossy(unittest.TestCase):
    # sqrt(1.5 / 1.5%) = 10 data datagrams a 20 ms round trip: 500 datagrams a second, 1 MiB/s at 2,097 bytes each.
    link = Link('rate 1gbit delay 10ms loss 1.5% limit 100000')
    cerid = quic_board.Arm('crd-net', 'crd', offload=True, trims=True)
    msquic = quic_board.Arm('msquic', 'msq', group=False)
    other = quic_board.Arm('a client reporting no sender', 'msq', group=False)

    @staticmethod
    def results(arm, walls, sender):
        """Three rounds at 4 and 32 MiB, each run's datagrams 2,097 bytes of data, the server's a quarter of the
        client's; at the larger size netem drops 300, and the client reports `sender` (its reductions, declared and
        spurious losses: a fifth of each at the smaller size)."""
        rows = []
        for small, large in walls:
            runs = []
            for amount, wall, sent, drops, scale in ((4 * quic_board.MIB, small, 2000, 40, 5),
                                                     (32 * quic_board.MIB, large, 16000, 300, 1)):
                counts = {('client', 'datagrams_sent'): sent, ('server', 'datagrams_sent'): sent // 4,
                          ('link', 'drops'): drops}
                counts.update({('client', key): value // scale for key, value in sender.items()})
                runs.append((amount, wall, counts))
            rows.append(row(arm.own(), arm.own(), {'server': 1, 'client': 1}, {'server': 1e-6, 'client': 1e-6}) +
                        (tuple(runs),))
        return rows

    def test_each_run_read_on_its_own(self):
        arms = [self.cerid, self.msquic, self.other]
        # The middle round's slope would read 7 MiB/s (28 MiB in 4 s); the table reads each run's own rate.
        results = {(self.cerid.name, 'bytes'): self.results(self.cerid, ((2, 16), (4, 8), (8, 32)),
                                                            {'reductions': 180, 'window': 30720,
                                                             'smoothed_rtt_ns': 21500000}),
                   (self.msquic.name, 'bytes'): self.results(self.msquic, ((1, 4), (0.5, 8), (1, 8)),
                                                             {'reductions': 120, 'lost': 236, 'spurious': 3,
                                                              'window': 102400, 'smoothed_rtt_ns': 24000000}),
                   (self.other.name, 'bytes'): self.results(self.other, ((4, 32),) * 3, {})}
        text = quic_board.table(arms, results, {'bytes': (4 * quic_board.MIB, 32 * quic_board.MIB)}, self.link)
        self.assertIn('| arm, per run (median of rounds) | MiB per wall second at 4 MiB | at 32 MiB | over the '
                      'response function, smaller | larger | data losses, larger | sender reductions per data loss, '
                      "larger | sender's declared losses, larger | spurious, larger | sender window at the close, KiB, "
                      'larger | sender smoothed RTT at the close, ms, larger |', text)
        # 240 of the 300 drops are data (the client's 16,000 of 20,000 datagrams): 180 reductions are 0.75 a loss.
        self.assertIn('| crd-net | 1.00 | 2.00 | 1.00 | 2.00 | 240 | 0.75 | n/a | n/a | 30.0 | 21.5 |', text)
        self.assertIn('| msquic | 4.00 | 4.00 | 4.00 | 4.00 | 240 | 0.50 | 236 | 3 | 100.0 | 24.0 |', text)
        self.assertIn('| a client reporting no sender | 1.00 | 1.00 | 1.00 | 1.00 | 240 | n/a | n/a | n/a | n/a | '
                      'n/a |', text)
        # The bulk table's wall cell, the least-CPU round's slope, reads n/a over a lossy link.
        bulk = r'\| crd-net \|(?: [^|\n]+ \|){4} (\S+) \| 1\.00 \|'
        self.assertEqual(re.search(bulk, text)[1], 'n/a')
        # A lossless link keeps the slope and reads each sender's window and RTT at the close, where its slow start
        # left them, against no response function (its drops, which the link check fails on a real board, still
        # count); no link has no such table.
        text = quic_board.table(arms, results, {'bytes': (1, 2)}, None)
        self.assertNotIn('per run', text)
        self.assertNotEqual(re.search(bulk, text)[1], 'n/a')
        lossless = Link('rate 1gbit delay 10ms limit 100000')
        text = quic_board.table(arms, results, {'bytes': (1, 2)}, lossless)
        self.assertNotEqual(re.search(bulk, text)[1], 'n/a')
        self.assertIn('| crd-net | 1.00 | 2.00 | n/a | n/a | 240 | 0.75 | n/a | n/a | 30.0 | 21.5 |', text)
        self.assertIn('| msquic | 4.00 | 4.00 | n/a | n/a | 240 | 0.50 | 236 | 3 | 100.0 | 24.0 |', text)

    def test_levels_kept_where_reported(self):
        # msquic's server reports no levels and a client of another build no `spurious`: absent, not 0.
        client, server = {'reductions': '7', 'window': '30720', 'lost': '9'}, {'datagrams_sent': '5'}
        self.assertEqual(quic_board.reported((client, server), quic_board.LEVELS + quic_board.SENDER),
                         {('client', 'reductions'): 7, ('client', 'window'): 30720, ('client', 'lost'): 9})

    def test_no_delay_no_response(self):
        counts = {('client', 'datagrams_sent'): 900, ('server', 'datagrams_sent'): 100, ('link', 'drops'): 10,
                  ('client', 'reductions'): 9}
        self.assertEqual(quic_board.link_run(quic_board.MIB, 0.5, counts, Link('loss 1% limit 9000')),
                         (2.0, None, 9.0, 1.0, None, None, None, None))


if __name__ == '__main__':
    unittest.main()
