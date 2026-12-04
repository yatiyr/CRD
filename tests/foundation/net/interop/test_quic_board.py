#!/usr/bin/env python3
"""What quic_board.py's --netem link refuses and what its checks prove (NET-PATH): the spec it accepts, the qdiscs it
installs, a run's report without the client's work time refused, and Link.check() failing a run whose trains crossed
the link whole, whose frames tbf dropped, whose datagrams missed netem, or whose drops are a queue's, not the random
loss's. No build, no namespace. Run:
python tests/foundation/net/interop/test_quic_board.py.
"""
from pathlib import Path
import argparse
import json
import sys
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parent))
import quic_board  # noqa: E402

Link = quic_board.Link


def reading(tbf_drops=0, packets=0, drops=0, qlen=0):
    """`tc -s -j qdisc show dev lo` after the link's install, tbf's drops counting its child's too (the kernel's)."""
    return Link.counters(json.dumps([
        {'kind': 'tbf', 'handle': '1:', 'packets': packets, 'drops': tbf_drops + drops, 'qlen': qlen,
         'options': {'rate': 1000000000, 'burst': 1000}},
        {'kind': 'netem', 'handle': '10:', 'parent': '1:1', 'packets': packets, 'drops': drops, 'qlen': qlen}]))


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

    def test_refusals(self):
        for spec in ('delay 10ms loss 0.1%', 'loss 1% duplicate 1% limit 9000', 'loss state 1% 10% limit 9000',
                     'loss gemodel 1% limit 9000', 'limit 9000 loss'):
            with self.subTest(spec=spec), self.assertRaises(argparse.ArgumentTypeError):
                Link(spec)

    def test_commands(self):
        commands = Link('rate 1gbit delay 10ms loss 0.1% limit 100000').commands()
        self.assertEqual(commands[1][:9], ['tc', 'qdisc', 'replace', 'dev', 'lo', 'root', 'handle', '1:', 'tbf'])
        self.assertEqual(commands[2][-8:], ['rate', '1gbit', 'delay', '10ms', 'loss', '0.1%', 'limit', '100000'])
        self.assertEqual(commands[2][5:7], ['parent', '1:1'])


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


class Check(unittest.TestCase):
    link = Link('delay 10ms loss 0.1% limit 100000')
    before = reading(packets=500, drops=3)

    def test_split_link_passes(self):
        # 750,000 datagrams, 744 dropped at random, 12 still queued, 5 port-unreachable answers after an end exited.
        self.link.check('arm', self.before, reading(packets=500 + 749261, drops=3 + 744, qlen=12),
                        ends(750000, 749244), True)

    def test_whole_trains_fail(self):
        # tbf passed trains of six whole: netem counts their datagrams, but a receiver reads each train in one message.
        with self.assertRaisesRegex(AssertionError, 'the client received .* trains crossed the link whole'):
            self.link.check('arm', self.before, reading(packets=500 + 749875, drops=3 + 125),
                            ends(750000, 749250, 124875), True)
        # An end whose receive events may join the host's messages (msquic's) proves nothing by them.
        self.link.check('arm', self.before, reading(packets=500 + 749261, drops=3 + 744),
                        ends(750000, 749256, 124876), False)

    def test_bucket_drops_fail(self):
        with self.assertRaisesRegex(AssertionError, 'over its 2000-byte bucket'):
            self.link.check('arm', self.before, reading(tbf_drops=4, packets=500 + 749256, drops=3 + 744),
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


if __name__ == '__main__':
    unittest.main()
