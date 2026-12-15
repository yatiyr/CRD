#!/usr/bin/env python3
"""The QUIC transport budget board (NET-PATH): crd-net against msquic, each against itself on the loopback.

Each arm is one implementation's board program as server and client (cerid_quic_board.cpp, msquic_quic_board.c), in
their own processes over real UDP, with equal settings: QUIC v1, AES-128-GCM, secp256r1, the server's Ed25519
certificate pinned by the client, CUBIC, one stream's first receive window `window` and the connection's 16 of them,
the stream's window tuned up to the connection's (crd-net's send buffer too: from `window`, grown when it held the
stream). Three workloads every arm runs, and a fourth only crd-net's program has:

  handshakes  a client runs `connections` connections, `parallel` under way at once, each writing an empty stream
              with a FIN, which the server answers with its FIN, and closing once that came: the answer follows both
              ends' handshake, which a close at the client's own completion would not wait for
  bytes       one connection, the client writes `bytes` bytes and a FIN on one stream from a prefilled buffer, the
              server counts and drops them and answers with its FIN
  memory      the handshakes' connections, `parallel` started at once, but the client holds each open, idle, once its
              FIN came, and closes them all once every one's has (--hold): every end must report that all
              `connections` were live at once (`peak_live`); the cost is each end's peak resident set (os.wait4's
              ru_maxrss) per held connection, an idle established one with its stream's buffers as its exchange left
              them
  bursts      one connection, the client writes `burst_bytes` and a FIN on a new stream `bursts` times, `gap` apart
              (from the answer's FIN to the next stream), and the server answers each with its FIN: at a gap past three
              PTOs an idle connection gives back what it grew (its closed streams' buffers, its sent-packet tables) and
              takes it again for the next burst; at a gap below, it keeps them. Each end reports, after the second
              burst, the bursts it began with its stream buffers given back (`trimmed`) and the `allocations` its
              connection took: at the short gap no burst may begin trimmed, and the allocations stay below one per
              burst (a kept buffer may still grow to its high-water mark late); at the long one each end begins every
              burst trimmed that it began idle past twice three probe timeouts (`due`; none `missed`), in one of three
              runs at least one, and retakes at least one allocation per burst it began trimmed, for the arms built
              from this tree. The retake's cost is the long gap's CPU per burst over the short's, each round, and
              with --baseline (a build without the trim) that difference over the baseline's

The driver measures each process's user and system CPU time from outside (os.wait4); the client reports its wall time,
from its first connection's start to its last one's work done (`work_ns`): the closing periods after it (three probe
timeouts each, RFC 9000 section 10.2) grow with the round trip a transfer leaves behind and carry no work. Each
workload runs at two sizes, and the cost is the slope between them, (cost at the larger minus cost at the smaller) over
the difference in work, so process start, credential set-up and thread pools cancel. CPU is summed over both ends:
on the loopback the receiver's kernel work is billed to whichever process runs, so one end's share is not comparable.
Each end also reports its datagrams and the messages that carried them each way (a message is one datagram or one
segmented or coalesced train, which the host's stack carries as one buffer): the bulk table gives them per MiB, from the
same slope, so the kernel's share of a byte's cost reads as datagrams per message and datagrams per acknowledgement (the
server sends almost nothing but ACKs), beside each end's sleeps per MiB (os.wait4's ru_nvcsw: waits that blocked, every
thread's; on the loopback the sender pays each wake of a sleeping receiver) and each end's system time per MiB (its
ru_stime, the kernel's work billed to it, the other end's receive path among it). crd-net's ends also report their
loop's waits for the next event (how many, those their timeout ended, the time asked and taken), per MiB in a third
table: an end idle while the other works is wall time the CPU columns do not show, with the sending client's
congestion controller as it closed at the larger size: the host turn it measured and the train cap it learned.
`--netem` shapes the loopback with a tc netem qdisc (rate, delay, loss, limit) in a network namespace of the board's
own, a real kernel path of that rate and round trip, whose loss and limit act on datagrams, not trains (Link), as each
run's qdisc counters prove. Over a link one more table reads each bulk run on its own (a lossy run sees too few
losses for the slope's difference of two runs): its wall rate at each size, over the AIMD response function (a lossy
link's), its losses of data, its sender's reductions per data loss, window and smoothed RTT at the close (msquic's
client also reports the packets it declared lost and the spurious ones, from its connection statistics), each the
median of the rounds; on a lossless link the window and RTT at the close are where each sender's slow start left
them, its flight bounded by the window or by its data running out (2026-12-06).
`--sent-packets` sets crd-net's sent-packet storage on its arms, and `--fixed-windows` holds their stream windows and
send buffers at `--window` (they tune by default); msquic has no such switch, and doubles a stream's window while the
stream drains it within a smoothed RTT, up to the connection's 16 windows (stream_recv.c), so a fixed row holds
crd-net's ends alone. `--baseline` adds another build's crd-quic-board as its own offload arm, for a before and after on
one host; `--cerid-version` and `--baseline-version` run crd-net's arms and the baseline's at a congestion interface
version (CongestionPolicy::version; without --baseline the baseline arm is --cerid's own program), so one program's
two versions pair with no build or layout between them; `--ack-frequency` adds an offload arm whose ends ask each
other for their acknowledgement frequency (draft-ietf-quic-ack-frequency-14); `--receive-timestamps` adds an offload
arm whose ends ask each other for 32 receive timestamps an ACK frame (draft-ietf-quic-receive-ts-04), and each end must
report none of the other's reports refused by section 7.3's bound, and a client that sent bytes some of its packets
timed (S73, NET-STD, 2026-12-15); `--cross` adds two crossed pairs, each
implementation's server with the other's client, which show how a pair's summed cost moves with each end;
`--guarded N` adds an offload arm whose crd-net ends share their sockets with STUN and run ICE first, N sessions an end,
the last paired, and guard the connection by RFC 7675 consent (QuicHost::guard_paths): every datagram asks for consent,
the first past the N - 1 sessions that never pair, and each end must report its connection guarded, no datagram
refused, STUN carried and nothing foreign (bytes and bursts, one connection; NET-REACH, 2026-12-07), and with
`--baseline-guarded` the baseline build's guarded arm beside it (a build that has `--guarded`); `--free-slots N` gives
each end of every arm of this tree's program (no baseline arm) N closed sockets after its own, free slots its loop looks
at once a turn (S84 decision 7; NET-REACH, 2026-12-12); `--open-sockets N` gives each crd-net end of every arm, a
baseline build's included (it must have the switch), N more idle open sockets in its set, so each wait is the set's own
on N + 1 sockets, and each such end must report that every wait saw them open (NET-REACH, 2026-12-13);
`--relay-paths` has each guarded arm's QUIC hosts take their IceHost as their relay, holding no allocation, so their
direct datagrams take a relay header's room (QuicHost::relay_paths; S92, 2026-12-13); `--watch` adds, beside the
guarded arm, the same arm whose IceHosts watch the host's addresses on the host's own notices, so each wait of its loop
is the set's wait on its socket and the watch's handle, and each end must report the notices taken, a read, and no
base lost (IoLoop::wait; NET-REACH, 2026-12-15); `--turn` adds two guarded
arms whose QUIC hosts take their IceHost as their relay, each with a TURN server of its own (crd-quic-board's `turn`
role, S85's server on the loopback, a third process whose CPU the relay table reads per MiB), its client relaying
through it: `relayed`, a relay-only client whose allocation the server lets send with DF, whose connection runs on the
relayed pair as ChannelData and searches its path MTU by Send indications carrying DONT-FRAGMENT; `relayed without
DF`, the same without DONT-FRAGMENT, its path held unprobed at the size both legs carry; `relayed without trains`,
`relayed` through a server whose sockets read a datagram a slot (`--coalesce 0`, the control of its coalesced
receives, which must join no train; 2026-12-14); `allocated`, a client
that offers its host candidate too, whose connection runs on the direct pair beside the allocation; and `server
relays`, the server relay-only with DONT-FRAGMENT and the client direct, the driver carrying each end's candidate to the
other as an SDP line (the server's relayed one to the client's command, the client's host one to the server's input),
so the client's bulk reaches the server unwrapped from its relay (each run proves which end relays: the path's socket,
the datagrams wrapped and unwrapped, the probes, none dropped, a relay opened and nothing truncated, and nothing
relayed at the other end; NET-REACH, 2026-12-14), and with `--baseline-turn` the baseline build's TURN arms, each
beside this tree's (a build that has `--turn`; a relayed path's before and after in one run, 2026-12-14); `--workload`
runs one workload alone. The arms run
interleaved, `rounds` times, every other round in reverse order, and the board keeps each arm's best round and its
median. Every run must report every connection established, every byte delivered, and AES-128-GCM and version 1 on
every connection; crd-net also reports its group (msquic's handshake information leaves the group out; its OpenSSL
list puts secp256r1 first).
"""
WORKLOADS = ('handshakes', 'bytes', 'memory', 'bursts')
import argparse
import json
import math
import os
import statistics
import subprocess
import sys
import tempfile
import threading

SEED = '11' * 32
RUN_SECONDS = 600
GROUP = 'secp256r1'
MIB = 1 << 20
COUNTS = ('datagrams_sent', 'send_messages', 'datagrams_received', 'receive_messages')
WAITS = ('waits', 'wait_timeouts', 'wait_asked_ns', 'wait_ns')  # crd-net's loop only
OWN = WAITS + ('exchanges', 'allocations', 'trimmed')  # crd-net's program only
TRIMS = ('due', 'missed')  # crd-net's program from this tree (Arm.trims)
MEASURES = 3  # runs a bursts row may take for each end to begin a burst with its trim due
# What decided `due` at an end (crd-net's program from this tree): the least probe period a counted burst began with and
# the longest idle before one, levels read at the larger size, named in a failure
IDLE = ('probe_least_ns', 'idle_most_ns')
# crd-net's controller as it closed, read at the larger size, not a slope
LEVELS = ('host_turn_ns', 'train_cap', 'window', 'slow_start_threshold', 'reductions', 'smoothed_rtt_ns')
# msquic's client also reports its sender's packets declared lost (less the spurious) and the spurious ones, as it
# reports `reductions`, `window` and `smoothed_rtt_ns`: levels, counted where an end reports them
SENDER = ('lost', 'spurious')
# A TURN arm's server (crd-quic-board's `turn` role): its datagrams received, sent and dropped, truncated, its relays
TURN_COUNTS = ('received', 'sent', 'send_dropped', 'truncated', 'trains', 'relays_opened')
# A guarded end's relaying: its allocation's DONT-FRAGMENT, its connection's relayed socket, its IceHost's
# relayed counts
RELAYED = ('relay_df', 'relayed_path', 'relayed_wrapped', 'relayed_indicated', 'relayed_probes', 'relayed_dropped',
           'relayed_quic')
# A TURN arm's relaying: a relay-only client with DONT-FRAGMENT, the same through a server whose sockets join no trains
# (the control of its coalesced receives), a relay-only client without DONT-FRAGMENT, a client offering its host
# candidate beside the allocation, or a relay-only server with DONT-FRAGMENT and a direct client
TURNS = ('relayed', 'relayed without trains', 'relayed without DF', 'allocated', 'server relays')
SERVER_RELAYS = 'server relays'
CANDIDATE = 'a=candidate:'  # an SDP candidate line (RFC 8839 section 5.1), as an end signals it
MAX_WINDOW = 1 << 32  # kCongestionMaxWindow: a slow start threshold that slow start has not set
NETNS = 'CRD_QUIC_BOARD_NETNS'  # set in the network namespace --netem runs the board in


class Link:
    """--netem's link, the namespace's loopback. Its datagrams reach netem one by one: lo segments each train (one GSO
    buffer, many datagrams) in software as it leaves (gso_max_segs 1), and its ingress redirects every datagram to an
    ifb device whose root is the netem qdisc, which shapes each as a link does. netem on lo's egress would take a train
    as one packet, ahead of segmentation: its loss would drop the whole train and its limit count trains (a token
    bucket in front split only trains over its bucket, so a pair of small probes crossed whole, 2026-12-06). install()
    proves the setup as the host holds it and check() every run from the counters and the ends' receive messages."""
    IFB = 'ifb0'
    SIGMAS = 6  # netem's drops stay this many standard deviations of a binomial draw from its random loss

    def __init__(self, spec):
        words = spec.split()
        refuse = argparse.ArgumentTypeError
        if 'limit' not in words:
            raise refuse("give netem's limit: on this link it counts datagrams, so set it above the path's flight")
        if 'duplicate' in words:
            raise refuse('the link check counts each datagram once: netem duplicate is not supported')
        self.spec, self.loss, self.delay = spec, 0.0, 0.0
        if 'delay' in words:
            # Each way: the ifb's netem takes both directions' datagrams.
            value = ''.join(words[words.index('delay') + 1:][:1])
            unit = next((unit for unit in ('us', 'ms', 's') if value.endswith(unit)), '')
            number = value[:len(value) - len(unit)]
            if not unit or not number.replace('.', '', 1).isdigit():
                raise refuse(f"give netem's delay in s, ms or us, not delay {value}")
            self.delay = float(number) * {'us': 1e-6, 'ms': 1e-3, 's': 1.0}[unit]
        if 'loss' in words:
            value = words[words.index('loss') + 1:][:2]
            value = value[1:] if value[:1] == ['random'] else value
            if not value or not value[0].rstrip('%').replace('.', '', 1).isdigit():
                raise refuse(f'the link check needs a random loss in percent, not loss {" ".join(value)}')
            self.loss = float(value[0].rstrip('%')) / 100

    def commands(self):
        ifb = self.IFB
        return [['ip', 'link', 'set', 'lo', 'up', 'gso_max_segs', '1'],
                ['ip', 'link', 'add', ifb, 'type', 'ifb'],
                ['ip', 'link', 'set', ifb, 'up', 'mtu', '65536'],  # lo's: the ifb refuses no frame lo carries
                ['tc', 'qdisc', 'add', 'dev', 'lo', 'handle', 'ffff:', 'ingress'],
                ['tc', 'filter', 'add', 'dev', 'lo', 'parent', 'ffff:', 'matchall', 'action', 'mirred', 'egress',
                 'redirect', 'dev', ifb],
                ['tc', 'qdisc', 'add', 'dev', ifb, 'root', 'handle', '10:', 'netem'] + self.spec.split()]

    def install(self):
        for command in self.commands():
            done = subprocess.run(command, capture_output=True, text=True)
            if done.returncode != 0:
                raise SystemExit(f"the link's `{' '.join(command)}` failed: {done.stderr.strip()}")
        show = lambda *command: subprocess.run(command, check=True, capture_output=True, text=True).stdout
        self.prove(show('ip', '-d', '-j', 'link', 'show', 'dev', 'lo'), show('tc', '-j', 'qdisc', 'show'),
                   show('tc', '-j', 'filter', 'show', 'dev', 'lo', 'ingress'))

    @classmethod
    def prove(cls, lo, qdiscs, filters):
        """The setup as `ip -d -j link show dev lo`, `tc -j qdisc show` and `tc -j filter show dev lo ingress` read
        it: lo segments every train, its ingress redirects every datagram to the ifb, and the ifb's root is netem."""
        segments = json.loads(lo)[0].get('gso_max_segs')
        if segments != 1:
            raise SystemExit(f'lo sends trains of {segments} datagrams whole: netem would take each as one packet')
        roots = {qdisc.get('dev'): qdisc['kind'] for qdisc in json.loads(qdiscs) if qdisc.get('root')}
        kinds = {qdisc['kind'] for qdisc in json.loads(qdiscs)}
        if roots.get(cls.IFB) != 'netem' or 'ingress' not in kinds:
            raise SystemExit(f"the link has no netem root on {cls.IFB} behind lo's ingress: {sorted(kinds)}")
        redirects = [action for rule in json.loads(filters) for action in rule.get('options', {}).get('actions', [])
                     if action.get('kind') == 'mirred' and action.get('mirred_action') == 'redirect' and
                     action.get('to_dev') == cls.IFB]
        if not redirects:
            raise SystemExit(f"lo's ingress redirects nothing to {cls.IFB}")

    @staticmethod
    def counters(qdiscs, filters):
        """`tc -s -j qdisc show`'s counters by qdisc kind, and its redirect's (`tc -s -j filter show dev lo
        ingress`) as `mirred`."""
        keys = ('packets', 'drops', 'qlen')
        found = {qdisc['kind']: {key: qdisc[key] for key in keys} for qdisc in json.loads(qdiscs)}
        for rule in json.loads(filters):
            for action in rule.get('options', {}).get('actions', []):
                if action.get('kind') == 'mirred':
                    found['mirred'] = {key: action['stats'][key] for key in keys}
        return found

    def read(self):
        show = lambda *command: subprocess.run(command, check=True, capture_output=True, text=True).stdout
        return self.counters(show('tc', '-s', '-j', 'qdisc', 'show'),
                             show('tc', '-s', '-j', 'filter', 'show', 'dev', 'lo', 'ingress'))

    def check(self, name, before, after, reports, messages):
        """The run between two readings, whose ends reported `reports`: where their receive messages are the host's
        (`messages`: crd-net's program; an msquic receive event may join several), each end received every datagram on
        its own (the loopback has no GRO, so a message of several datagrams is a train that crossed the link whole;
        netem's packet counter counts a train's datagrams, its drop counter the train), netem took every datagram the
        ends sent (packets sent, dropped or still queued), nothing before it dropped any (lo's ingress, the redirect),
        and netem's drops are its random loss's, not its limit's. A few packets more may come: the kernel's
        port-unreachable answers to datagrams that arrive after an end exited. Returns netem's drops."""
        for role, report in zip(('client', 'server'), reports if messages else ()):
            datagrams, received = int(report['datagrams_received']), int(report['receive_messages'])
            if received != datagrams:
                raise AssertionError(f'{name}: the {role} received {datagrams} datagrams in {received} messages: '
                                     'trains crossed the link whole')
        delta = {kind: {key: after[kind][key] - before[kind][key] for key in after[kind]} for kind in after}
        netem, own = delta['netem'], delta['ingress']['drops'] + delta['mirred']['drops']
        packets = netem['packets'] + netem['drops'] + netem['qlen']
        datagrams = sum(int(report['datagrams_sent']) for report in reports)
        if own:
            raise AssertionError(f"{name}: the link dropped {own} datagrams before netem (lo's ingress or its "
                                 f'redirect to {self.IFB})')
        if not datagrams <= packets <= datagrams + 64 + datagrams // 1000:
            cause = 'datagrams that missed the link' if packets < datagrams else 'packets the ends did not send'
            raise AssertionError(f'{name}: netem took {packets} packets for {datagrams} datagrams: {cause}')
        expected = self.loss * packets
        if abs(netem['drops'] - expected) > self.SIGMAS * math.sqrt(expected * (1 - self.loss)):
            cause = 'its limit overflowed; raise it' if netem['drops'] > expected else 'too few for its loss'
            raise AssertionError(f'{name}: netem dropped {netem["drops"]} of {packets} packets, not about '
                                 f'{expected:.0f} ({self.loss:.4%}): {cause}')
        return netem['drops']


class Arm:
    def __init__(self, name, program, offload=None, group=True, trims=False, sent_packets=0, fixed=False,
                 ack_frequency=False, server=None, host_buffer=False, version=0, guarded=0, free_slots=0,
                 open_sockets=0, relay_paths=False, turn=None, watch=False, receive_timestamps=0):
        self.name = name
        self.program = program
        self.offload = offload  # None: the program has no switch, and is not crd-net's
        self.group = group      # the program takes --group and reports it
        self.trims = trims      # built from this tree: its idle connection gives back what it grew
        self.sent_packets = sent_packets  # crd-net's sent-packet storage, 0 for the engine's
        self.fixed = fixed      # crd-net's stream window and send buffer stay at --window
        self.ack_frequency = ack_frequency  # crd-net's ends ask each other (draft-ietf-quic-ack-frequency-14)
        self.server = server    # a crossed pair's server, another implementation's arm; None: this one's program
        self.host_buffer = host_buffer  # crd-net's sockets keep the host's default receive buffer, not its most
        self.version = version  # crd-net's congestion interface version, 0 for the program's
        self.guarded = guarded  # crd-net's ICE sessions on each end's socket shared with STUN, 0 for a plain socket
        self.free_slots = free_slots  # closed sockets after each crd-net end's open ones in its set
        self.open_sockets = open_sockets  # idle open sockets after each crd-net end's own in its set
        self.relay_paths = relay_paths  # a guarded end's QUIC host takes its IceHost as its relay
        self.turn = turn  # None, or the arm's TURN use: one of TURNS
        self.watch = watch  # a guarded end's IceHost watches the host's addresses, its handle in each wait
        self.receive_timestamps = receive_timestamps  # crd-net's ends ask for that many an ACK frame, 0 for none

    def end(self, role):
        """The arm whose program and settings run `role`."""
        return self.server if role == 'server' and self.server is not None else self

    def own(self):
        """Both ends are crd-net's program: its loop's waits and its trims are reported at each end."""
        return self.offload is not None and self.end('server').offload is not None

    def relaying(self):
        """The end that relays through the arm's TURN server."""
        return 'server' if self.turn == SERVER_RELAYS else 'client'

    def command(self, role, port, connections, parallel, size, window, hold, bursts=1, gap=0, turn_port=0,
                candidate=None):
        """`role`'s command; a client of `server relays` is told the server's relayed `candidate`."""
        end = self.end(role)
        command = [end.program, '--role', role, '--port', str(port), '--seed', SEED, '--connections',
                   str(connections), '--window', str(window)]
        if role == 'client':
            command += ['--parallel', str(parallel), '--bytes', str(size)] + (['--hold', '1'] if hold else [])
            command += ['--bursts', str(bursts), '--gap', str(gap)] if bursts > 1 else []
        if end.group:
            command += ['--group', GROUP]
        if end.offload is not None:
            command += ['--offload', '1' if end.offload else '0']
        if end.sent_packets:
            command += ['--sent-packets', str(end.sent_packets)]
        if end.fixed:
            command += ['--tune', '0']
        if end.ack_frequency:
            command += ['--ack-frequency', '1']
        if end.receive_timestamps:
            command += ['--receive-timestamps', str(end.receive_timestamps)]
        if end.host_buffer:
            command += ['--receive-buffer', '0']
        if end.version:
            command += ['--congestion-version', str(end.version)]
        if end.guarded:
            command += ['--guarded', str(end.guarded)]
        if end.open_sockets:
            command += ['--open-sockets', str(end.open_sockets)]
        if end.free_slots:
            command += ['--free-slots', str(end.free_slots)]
        if end.relay_paths:
            command += ['--relay-paths', '1']
        if end.watch:
            command += ['--watch', '1']
        if end.turn and role == end.relaying():
            command += ['--turn', str(turn_port), '--relay-only', '0' if end.turn == 'allocated' else '1',
                        '--relay-df', '0' if end.turn == 'relayed without DF' else '1']
        elif end.turn == SERVER_RELAYS:
            command += ['--peer-candidate', candidate]
        return command

    def turn_command(self):
        """The arm's TURN server, on any port, its sockets joining trains but in the control arm."""
        return [self.program, '--role', 'turn', '--port', '0'] + \
            (['--coalesce', '0'] if self.turn == 'relayed without trains' else [])


def report_of(text):
    return dict(line.split('=', 1) for line in text.splitlines() if '=' in line)


def reported(reports, keys):
    """The ends' `keys` by (role, name) where an end reports them: a level an end leaves out is absent, not 0, so a
    table reads n/a for it."""
    return {(role, key): int(report[key]) for role, report in zip(('client', 'server'), reports) for key in keys
            if key in report}


def cpu_of(usage):
    return usage.ru_utime + usage.ru_stime


def run(arm, connections, parallel, size, window, hold=False, bursts=1, gap=0, link=None):
    """One server and one client of `arm`, behind the arm's TURN server where it has one: (client CPU, server CPU,
    client work seconds, counts), the counts by (role, COUNTS or OWN name, or `peak_kib`: the end's peak resident set
    in KiB), a TURN server's by ('turn', TURN_COUNTS name or `cpu`: its CPU seconds). Over a `link`, its counters
    prove it, and netem's drops are the counts' ('link', 'drops')."""
    before = link.read() if link else None
    with tempfile.TemporaryFile() as server_err, tempfile.TemporaryFile() as client_err, \
            tempfile.TemporaryFile() as turn_err:
        turn = subprocess.Popen(arm.turn_command(), stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=turn_err,
                                text=True) if arm.turn else None
        server = None
        client = None
        watchdog = threading.Timer(RUN_SECONDS, lambda: [p.kill() for p in (turn, server, client) if p is not None])
        watchdog.start()
        try:
            turn_port = 0
            if turn is not None:
                turn_port = int(port_of(arm, 'TURN server', turn.stdout.readline()))
            signalled = arm.turn == SERVER_RELAYS
            server = subprocess.Popen(arm.command('server', 0, connections, parallel, size, window, hold, bursts, gap,
                                                  turn_port),
                                      stdin=subprocess.PIPE if signalled else None, stdout=subprocess.PIPE,
                                      stderr=server_err, text=True)
            port = port_of(arm, 'server', server.stdout.readline())
            # A relaying server's relayed candidate goes to the client, and the client's host candidate to the server.
            candidate = candidate_of(arm, 'server', server.stdout.readline()) if signalled else None
            client = subprocess.Popen(arm.command('client', port, connections, parallel, size, window, hold, bursts,
                                                  gap, turn_port, candidate),
                                      stdout=subprocess.PIPE, stderr=client_err, text=True)
            if signalled:
                server.stdin.write(candidate_of(arm, 'client', client.stdout.readline()) + '\n')
                server.stdin.close()
            client_out, client_status, client_usage = reap(client)
            server_out, server_status, server_usage = reap(server)
            turn_out, turn_status, turn_usage = '', 0, None
            if turn is not None:
                turn.stdin.close()  # the TURN server ends once its input does
                turn_out, turn_status, turn_usage = reap(turn)
        except BaseException:
            for process in (turn, server, client):
                if process is not None and process.returncode is None:
                    process.kill()
            raise
        finally:
            watchdog.cancel()
        for process in (turn, server, client):
            if process is not None:
                process.stdout.close()
        detail = ''
        for name, stream in (('server', server_err), ('client', client_err), ('turn', turn_err)):
            stream.seek(0)
            detail += f'{name}: {stream.read().decode(errors="replace").strip()} '
        reports = (report_of(client_out), report_of(server_out))
        check(arm, (client_status, server_status), reports, connections, size, hold, bursts, detail)
        if turn is not None:
            check_turn(arm, turn_status, report_of(turn_out), reports, detail)
        drops = link.check(arm.name, before, link.read(), reports, messages=arm.own()) if link else 0
        counts = {(role, key): int(report.get(key, 0)) for role, report in zip(('client', 'server'), reports)
                  for key in COUNTS + OWN + TRIMS}
        counts.update(reported(reports, LEVELS + SENDER + IDLE))
        counts[('link', 'drops')] = drops
        for role, usage in (('client', client_usage), ('server', server_usage)):
            counts[(role, 'peak_kib')] = usage.ru_maxrss  # KiB on Linux
            counts[(role, 'sleeps')] = usage.ru_nvcsw  # waits that blocked, every thread's
            counts[(role, 'system')] = usage.ru_stime  # seconds
        if turn is not None:
            turn_report = report_of(turn_out)
            counts.update({('turn', key): int(turn_report[key]) for key in TURN_COUNTS})
            counts[('turn', 'cpu')] = cpu_of(turn_usage)
        return cpu_of(client_usage), cpu_of(server_usage), int(reports[0]['work_ns']) / 1e9, counts


def reap(process):
    """A process's output to its end, then its status and resource usage (os.wait4 reaps it)."""
    out = process.stdout.read()
    _, status, usage = os.wait4(process.pid, 0)
    process.returncode = 0  # reaped: never signalled or waited on again
    return out, status, usage


def port_of(arm, name, line):
    """The port a process printed first, as `port=N`."""
    first = line.strip()
    if not first.startswith('port='):
        raise AssertionError(f'{arm.name}: the {name} printed {first!r}')
    return int(first[len('port='):])


def candidate_of(arm, name, line):
    """The SDP candidate line an end signalled."""
    signalled = line.strip()
    if not signalled.startswith(CANDIDATE):
        raise AssertionError(f'{arm.name}: the {name} signalled {signalled!r}')
    return signalled


def check_turn(arm, status, report, reports, detail):
    """A TURN arm's run went where its arm says: its TURN server ended well, opened a relayed socket and truncated
    nothing; a relay-only end's connection on the relayed socket, its QUIC wrapped as ChannelData and its peer's
    unwrapped from the relay, its allocation having taken DONT-FRAGMENT where its arm asks (relay_df) and its path
    searched by probes then and never without it; a client beside its allocation's on the direct socket, none of its
    QUIC through the relay; no QUIC datagram dropped for want of a route either way; and the other end, which holds no
    allocation, relaying nothing (`reports`: the client's and the server's)."""
    if os.waitstatus_to_exitcode(status) != 0:
        raise AssertionError(f'{arm.name}: the TURN server failed: {report} {detail}')
    for key in TURN_COUNTS:
        if not report.get(key, '').isdigit():
            raise AssertionError(f'{arm.name}: the TURN server reported {key}={report.get(key)}')
    if int(report['relays_opened']) < 1 or int(report['truncated']) != 0:
        raise AssertionError(f'{arm.name}: the TURN server opened {report["relays_opened"]} relayed sockets and '
                             f'truncated {report["truncated"]} datagrams')
    if arm.turn == 'relayed without trains' and int(report['trains']) != 0:
        raise AssertionError(f'{arm.name}: the TURN server joined {report["trains"]} trains with its coalescing off')
    relayed, probed = arm.turn != 'allocated', arm.turn in ('relayed', 'relayed without trains', SERVER_RELAYS)
    ends = dict(zip(('client', 'server'), reports))
    name = arm.relaying()
    end = ends[name]
    if end.get('relay_df') != str(int(probed)):
        # The server answers DONT-FRAGMENT with 420 where its host cannot set DF (TurnServerConfig::dont_fragment).
        raise AssertionError(f'{arm.name}: the {name} reported relay_df={end.get("relay_df")}: its allocation '
                             f'{"did not take" if probed else "took"} DONT-FRAGMENT')
    other = 'server' if name == 'client' else 'client'
    for role, key, holds in ((name, 'relayed_path', lambda value: value == int(relayed)),
                             (name, 'relayed_wrapped', lambda value: (value > 0) == relayed),
                             (name, 'relayed_quic', lambda value: (value > 0) == relayed),
                             (name, 'relayed_indicated', lambda value: relayed or value == 0),
                             (name, 'relayed_probes', lambda value: (value > 0) == probed),
                             (name, 'relayed_dropped', lambda value: value == 0),
                             *((other, key, lambda value: value == 0) for key in RELAYED)):
        value = ends[role].get(key, '')
        if not value.isdigit() or not holds(int(value)):
            raise AssertionError(f'{arm.name}: the {role} reported {key}={value or None}')


def check_guarded(arm, name, report, connections):
    """A guarded end ran its connections over ICE: each guarded by its IceHost, consent never refused, STUN carried on
    the shared socket and nothing foreign on it."""
    for key, holds in (('guarded', lambda value: value == connections), ('consent_refused', lambda value: value == 0),
                       ('multiplexed', lambda value: value > 0), ('foreign', lambda value: value == 0)):
        value = report.get(key, '')
        if not value.isdigit() or not holds(int(value)):
            raise AssertionError(f'{arm.name}: the {name} reported {key}={value or None}')
    if arm.end(name).watch:
        check_watched(arm, name, report)


def check_watched(arm, name, report):
    """A watching end took the host's notices, read the addresses, lost no base, and waited on the watch's handle in
    every wait: the arm differs from the guarded one in its waits alone."""
    for key, holds in (('watching', lambda value: value == 1), ('watch_reads', lambda value: value > 0),
                       ('bases_lost', lambda value: value == 0)):
        value = report.get(key, '')
        if not value.isdigit() or not holds(int(value)):
            raise AssertionError(f'{arm.name}: the {name} reported {key}={value or None}')
    waits, handles = report.get('waits', ''), report.get('wait_handles', '')
    if not (waits.isdigit() and handles.isdigit() and int(waits) > 0 and handles == waits):
        raise AssertionError(f'{arm.name}: the {name} waited {waits or None} times, {handles or None} of them on the '
                             "watch's handle")


def check_open_sockets(arm, name, report):
    """Every wait of an end with idle open sockets saw them all open beside its own: the set's wait ran, never the one
    socket's."""
    want = 1 + arm.end(name).open_sockets
    waits, sockets = report.get('waits', ''), report.get('wait_sockets', '')
    if not (waits.isdigit() and sockets.isdigit() and int(waits) > 0 and int(sockets) == want * int(waits)):
        raise AssertionError(f'{arm.name}: the {name} waited {waits or None} times on {sockets or None} open sockets, '
                             f'not {want} each')


def check_timestamps(arm, name, report, sent):
    """A timestamped end refused none of the other's receive timestamp reports (section 7.3's bound holds for honest
    reports on a real host's clock), and a client that sent bytes had some of its packets timed."""
    timed, refused = report.get('timed', ''), report.get('timestamps_refused', '')
    if not (timed.isdigit() and refused.isdigit()):
        raise AssertionError(f'{arm.name}: the {name} reported timed={timed or None}, '
                             f'timestamps_refused={refused or None}')
    if refused != '0':
        raise AssertionError(f"{arm.name}: the {name} refused {refused} of the other end's receive timestamp reports")
    if name == 'client' and sent and timed == '0':
        raise AssertionError(f'{arm.name}: the client sent {sent} bytes and none of its packets was timed')


def check(arm, statuses, reports, connections, size, hold, bursts, detail):
    client, server = reports
    if any(os.waitstatus_to_exitcode(status) != 0 for status in statuses):
        raise AssertionError(f'{arm.name}: an end failed: {reports} {detail}')
    for name, report in (('client', client), ('server', server)):
        end = arm.end(name)
        for key, want in (('connections', connections), ('established', connections)):
            if report.get(key) != str(want):
                raise AssertionError(f'{arm.name}: the {name} reported {key}={report.get(key)}, not {want}')
        for key, want in (('cipher', 'aes128'), ('version', '1'), ('group', GROUP if end.group else 'unreported')):
            if report.get(key) != want:
                raise AssertionError(f'{arm.name}: the {name} negotiated {key}={report.get(key)}, not {want}')
        for key in COUNTS + (OWN + LEVELS if end.offload is not None else ()) + (TRIMS + IDLE if end.trims else ()):
            if not report.get(key, '').isdigit():
                raise AssertionError(f'{arm.name}: the {name} reported {key}={report.get(key)}')
        if end.trims and report['missed'] != '0':
            raise AssertionError(f'{arm.name}: the {name} began {report["missed"]} of the {report["due"]} bursts its '
                                 'idle trim was due for untrimmed')
        if end.offload is not None and report.get('exchanges') != str(connections * bursts):
            raise AssertionError(f'{arm.name}: the {name} did {report.get("exchanges")} exchanges, not '
                                 f'{connections * bursts}')
        if end.guarded:
            check_guarded(arm, name, report, connections)
        if end.open_sockets:
            check_open_sockets(arm, name, report)
        if end.receive_timestamps:
            check_timestamps(arm, name, report, size * bursts)
        if hold and report.get('peak_live') != str(connections):
            raise AssertionError(f'{arm.name}: the {name} held {report.get("peak_live")} connections at once, not '
                                 f'{connections}: {detail}')
    if not client.get('work_ns', '').isdigit() or client['work_ns'] == '0':
        raise AssertionError(f'{arm.name}: the client reported work_ns={client.get("work_ns")}')
    if server.get('refused', '0') != '0':
        raise AssertionError(f'{arm.name}: the server refused {server["refused"]} connections')
    if client.get('bytes_sent') != str(size * bursts) or server.get('bytes_received') != str(size * bursts):
        raise AssertionError(f'{arm.name}: {client.get("bytes_sent")} bytes sent, {server.get("bytes_received")} '
                             f'received, not {size * bursts}')


def slope(arm, small, large, parallel, window, workload, burst_bytes=0, gap=0, link=None):
    """Per unit of work between the two sizes: (CPU both ends, server CPU, client CPU, wall) in seconds, the counts
    per unit, then each end's peak resident set at the larger size in KiB (server, client), then the levels the
    larger size's ends reported by (role, name), then the two runs themselves, each (amount, wall seconds, counts)."""
    points = []
    for amount in (small, large):
        if workload == 'bytes':
            points.append(run(arm, 1, 1, amount, window, link=link))
        elif workload == 'bursts':
            points.append(run(arm, 1, 1, burst_bytes, window, bursts=amount, gap=gap, link=link))
        else:
            points.append(run(arm, amount, parallel, 0, window, hold=workload == 'memory', link=link))
    (client0, server0, wall0, counts0), (client1, server1, wall1, counts1) = points
    units = large - small
    return ((client1 + server1 - client0 - server0) / units, (server1 - server0) / units, (client1 - client0) / units,
            (wall1 - wall0) / units,
            {key: (counts1[key] - counts0[key]) / units for key in counts1 if key[1] not in LEVELS + SENDER + IDLE},
            (counts1[('server', 'peak_kib')], counts1[('client', 'peak_kib')]),
            {key: counts1[key] for key in counts1 if key[1] in LEVELS + SENDER + IDLE},
            ((small, wall0, counts0), (large, wall1, counts1)))


def board(arms, rounds, sizes, parallel, window, burst_bytes, gaps, link=None):
    """Each arm's slopes by (arm name, workload), the bursts' by (arm name, ('bursts', gap)), one per round."""
    results = {}
    for round_index in range(rounds):
        for workload, (small, large) in sizes.items():
            for gap in (gaps if workload == 'bursts' else (0,)):
                key = ('bursts', gap) if workload == 'bursts' else workload
                # Every other round takes the arms in reverse, so no arm holds one place in the sequence (behind the
                # same predecessor, the same time into the round) through every round.
                for arm in (arms if round_index % 2 == 0 else arms[::-1]):
                    if workload == 'bursts' and not arm.own():
                        continue
                    tries = [slope(arm, small, large, parallel, window, workload, burst_bytes, gap, link)]
                    while (workload == 'bursts' and len(tries) < MEASURES
                           and not measured(arm, gap, gaps, tries[-1][4])):
                        tries.append(slope(arm, small, large, parallel, window, workload, burst_bytes, gap, link))
                    row = tries[-1]
                    if workload == 'bursts':
                        check_allocations(arm, gap, gaps, row[4], [attempt[6] for attempt in tries])
                    results.setdefault((arm.name, key), []).append(row)
        print(f'round {round_index + 1} of {rounds} done', file=sys.stderr, flush=True)
    return results


def measured(arm, gap, gaps, counts):
    """Whether the long gap's row measured the trim at both ends: each began a burst with its trim due. A host that
    delays an end's round trips (a late delayed acknowledgement's sample) raises its probe timeout past the gap."""
    return gap != gaps[1] or not arm.trims or all(counts[(role, 'due')] > 0 for role in ('server', 'client'))


def idle_detail(role, tries):
    """What decided `due` at the `role` end in each run of a row (its levels, IDLE)."""
    return '; '.join(f'run {index}: probe period {levels[(role, "probe_least_ns")] / 1e6:.1f} ms at least, idle '
                     f'{levels[(role, "idle_most_ns")] / 1e6:.1f} ms at most' for index, levels in enumerate(tries, 1))


def check_allocations(arm, gap, gaps, counts, tries):
    """The short gap keeps what each end grew (no burst begins trimmed, under one allocation per burst), and the long
    gap's trim gave it back where the arm is built from this tree: each end began a burst with its trim due in one of
    MEASURES runs (`tries`, each run's levels), began every such burst trimmed (run() holds `missed` at 0), and retook
    at least one allocation per burst it began trimmed: the two gaps measure what they claim."""
    for role in ('server', 'client'):
        trimmed, taken = counts[(role, 'trimmed')], counts[(role, 'allocations')]
        if gap == gaps[0] and trimmed != 0:
            raise AssertionError(f'{arm.name}: the {role} began {trimmed:.2f} of the bursts {gap} ms apart trimmed')
        if gap == gaps[0] and taken >= 1:
            raise AssertionError(f'{arm.name}: the {role} took {taken:.2f} allocations per burst {gap} ms apart')
        if gap == gaps[1] and arm.trims and counts[(role, 'due')] <= 0:
            raise AssertionError(f'{arm.name}: in {len(tries)} runs the {role} began no burst {gap} ms apart with its '
                                 f'trim due ({idle_detail(role, tries)})')
        if gap == gaps[1] and arm.trims and taken < trimmed:
            raise AssertionError(f'{arm.name}: the {role} took {taken:.2f} allocations per burst {gap} ms apart, '
                                 f'{trimmed:.2f} of them begun trimmed: nothing was retaken')


def rate(seconds, scale=1):
    """Units per second from seconds per unit, with a decimal below ten (a lossy link's wall rate); a slope the noise
    made empty or negative (a short --check) reads n/a."""
    if seconds <= 0:
        return 'n/a'
    value = 1 / seconds / scale
    return f'{value:,.0f}' if value >= 10 else f'{value:.1f}'


def ratio(base, seconds):
    """An arm's rate over the first arm's."""
    return f'{base / seconds:.2f}' if base > 0 and seconds > 0 else 'n/a'


def kib(value):
    """KiB, n/a where the noise made a slope empty or negative."""
    return f'{value:,.1f}' if value > 0 else 'n/a'


def per(numerator, denominator):
    """One count over another, n/a where the slope left the second empty."""
    return f'{numerator / denominator:.1f}' if denominator > 0 else 'n/a'


def table(arms, results, sizes, link=None):
    base = arms[0].name
    lines = []
    if 'handshakes' in sizes:
        lines += ['| arm | handshakes per CPU-second (both ends) | median | server | client | per wall second | '
                  f'vs {base} |', '|---|---|---|---|---|---|---|']
        best_base = min(r[0] for r in results[(base, 'handshakes')])
        for arm in arms:
            rows = results[(arm.name, 'handshakes')]
            best = min(rows, key=lambda r: r[0])
            median = statistics.median(r[0] for r in rows)
            lines.append(f'| {arm.name} | {rate(best[0])} | {rate(median)} | {rate(best[1])} | {rate(best[2])} | '
                         f'{rate(best[3])} | {ratio(best_base, best[0])} |')
        lines.append('')
    if 'bytes' in sizes:
        lines += ['| arm | MiB per CPU-second (both ends) | median | server | client | MiB per wall second | '
                  f'vs {base} |', '|---|---|---|---|---|---|---|']
        best_base = min(r[0] for r in results[(base, 'bytes')])
        for arm in arms:
            rows = results[(arm.name, 'bytes')]
            best = min(rows, key=lambda r: r[0])
            median = statistics.median(r[0] for r in rows)
            # Over a lossy link the slope's wall time is its two runs' losses' noise: the link table reads each run.
            wall = 'n/a' if link is not None and link.loss > 0 else rate(best[3], MIB)
            lines.append(f'| {arm.name} | {rate(best[0], MIB)} | {rate(median, MIB)} | {rate(best[1], MIB)} | '
                         f'{rate(best[2], MIB)} | {wall} | {ratio(best_base, best[0])} |')
        lines += ['', '| arm (best round) | data datagrams per MiB | per send message | ACK datagrams per MiB | '
                  'data per ACK | server datagrams per receive message | client datagrams per receive message | '
                  'server sleeps per MiB | client sleeps per MiB | server system us per MiB | '
                  'client system us per MiB |', '|---|---|---|---|---|---|---|---|---|---|---|']
        for arm in arms:
            counts = min(results[(arm.name, 'bytes')], key=lambda r: r[0])[4]
            data, acks = counts[('client', 'datagrams_sent')] * MIB, counts[('server', 'datagrams_sent')] * MIB
            lines.append(f'| {arm.name} | {data:,.0f} | '
                         f'{per(counts[("client", "datagrams_sent")], counts[("client", "send_messages")])} | '
                         f'{acks:,.0f} | {per(data, acks)} | '
                         f'{per(counts[("server", "datagrams_received")], counts[("server", "receive_messages")])} | '
                         f'{per(counts[("client", "datagrams_received")], counts[("client", "receive_messages")])} | '
                         f'{counts[("server", "sleeps")] * MIB:,.1f} | {counts[("client", "sleeps")] * MIB:,.1f} | '
                         f'{counts[("server", "system")] * MIB * 1e6:,.0f} | '
                         f'{counts[("client", "system")] * MIB * 1e6:,.0f} |')
        lines += ['', '| arm (best round), per MiB | client waits | timed out | asked us | took us | server waits | '
                  'timed out | asked us | took us | sender host turn us | sender train cap | sender window | '
                  'sender slow start threshold | sender reductions | sender smoothed RTT ms |',
                  '|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|']
        for arm in arms:
            if not arm.own():
                continue
            best = min(results[(arm.name, 'bytes')], key=lambda r: r[0])
            counts, levels = best[4], best[6]
            cells = []
            for role in ('client', 'server'):
                cells += [f'{counts[(role, "waits")] * MIB:,.0f}', f'{counts[(role, "wait_timeouts")] * MIB:,.0f}',
                          f'{counts[(role, "wait_asked_ns")] * MIB / 1000:,.0f}',
                          f'{counts[(role, "wait_ns")] * MIB / 1000:,.0f}']
            threshold = levels[('client', 'slow_start_threshold')]
            cells += [f'{levels[("client", "host_turn_ns")] / 1000:,.1f}', f'{levels[("client", "train_cap")]:,}',
                      f'{levels[("client", "window")]:,}', 'none' if threshold >= MAX_WINDOW else f'{threshold:,}',
                      f'{levels[("client", "reductions")]:,}', f'{levels[("client", "smoothed_rtt_ns")] / 1e6:,.1f}']
            lines.append(f'| {arm.name} | ' + ' | '.join(cells) + ' |')
        lines.append('')
        lines += relay_table(arms, results)
        if link is not None:
            lines += link_table(arms, results, link)
    if 'memory' in sizes:
        held = sizes['memory'][1]
        lines += [f'| arm | KiB per held connection (both ends) | median | server | client | server peak MiB at '
                  f'{held:,} | client peak MiB at {held:,} | vs {base} |', '|---|---|---|---|---|---|---|---|']

        def both(row):
            return row[4][('server', 'peak_kib')] + row[4][('client', 'peak_kib')]

        best_base = min(both(r) for r in results[(base, 'memory')])
        for arm in arms:
            rows = results[(arm.name, 'memory')]
            best = min(rows, key=both)
            median = statistics.median(both(r) for r in rows)
            counts = best[4]
            lines.append(f'| {arm.name} | {kib(both(best))} | {kib(median)} | {kib(counts[("server", "peak_kib")])} | '
                         f'{kib(counts[("client", "peak_kib")])} | {best[5][0] / 1024:,.1f} | {best[5][1] / 1024:,.1f} '
                         f'| {ratio(both(best), best_base)} |')
    if 'bursts' in sizes:
        lines += bursts_table(arms, results, sizes['bursts'])
    return '\n'.join(lines).rstrip()


def relay_table(arms, results):
    """The TURN arms' servers at their best round (both ends' CPU least), per MiB: the relay's own MiB per CPU-second,
    the three processes' together, the datagrams it received, sent and dropped, and the trains its sockets joined."""
    turned = [arm for arm in arms if arm.turn]
    if not turned:
        return []
    lines = ['| arm (best round) | relay MiB per CPU-second | ends and relay MiB per CPU-second | relay datagrams '
             'received per MiB | sent per MiB | dropped per MiB | trains per MiB |', '|---|---|---|---|---|---|---|']
    for arm in turned:
        best = min(results[(arm.name, 'bytes')], key=lambda r: r[0])
        counts = best[4]
        # A relay that carried nothing (the allocated arm's) reads idle: its CPU slope is noise.
        relay = rate(counts[("turn", "cpu")], MIB) if counts[("turn", "received")] * MIB >= 1 else 'idle'
        lines.append(f'| {arm.name} | {relay} | '
                     f'{rate(best[0] + counts[("turn", "cpu")], MIB)} | {counts[("turn", "received")] * MIB:,.0f} | '
                     f'{counts[("turn", "sent")] * MIB:,.0f} | {counts[("turn", "send_dropped")] * MIB:,.1f} | '
                     f'{counts[("turn", "trains")] * MIB:,.1f} |')
    return lines + ['']


def link_run(amount, wall, counts, link):
    """One bulk run over `link`: its wall rate in MiB/s, that over the AIMD response function on a lossy link
    (sqrt(3 / (2p)) data datagrams a round trip, the link's delay both ways, each datagram the run's bytes over its
    client's datagrams), its losses of data (netem's random loss takes every datagram alike, so its drops in the
    client's share of the datagrams sent), its sender's reductions per data loss, the packets its sender declared lost
    and the spurious ones, its congestion window at the close in KiB and its smoothed RTT then in ms; None where the
    client does not report them (crd-net's program reports no losses) or the link has no loss or delay."""
    sent, acks = counts[('client', 'datagrams_sent')], counts[('server', 'datagrams_sent')]
    rate = amount / wall / MIB
    response = math.sqrt(1.5 / link.loss) * amount / sent / (2 * link.delay) / MIB if link.delay * link.loss > 0 else 0
    losses = counts[('link', 'drops')] * sent / (sent + acks)
    reductions, window = counts.get(('client', 'reductions')), counts.get(('client', 'window'))
    smoothed = counts.get(('client', 'smoothed_rtt_ns'))
    return (rate, rate / response if response > 0 else None, losses,
            reductions / losses if reductions is not None and losses > 0 else None, counts.get(('client', 'lost')),
            counts.get(('client', 'spurious')), window / 1024 if window is not None else None,
            smoothed / 1e6 if smoothed is not None else None)


def link_table(arms, results, link):
    """A link's bulk rows from each run, not the slope: a lossy run sees few losses, so the difference of two runs'
    wall times is mostly their losses' noise (2026-12-06), and a lossless one ends where each sender's slow start left
    its window and queue. Each cell is the median over the rounds."""
    def median(values):
        values = [value for value in values if value is not None]
        return statistics.median(values) if values else None

    def cell(values, digits):
        value = median(values)
        return 'n/a' if value is None else f'{value:,.{digits}f}'

    runs = {arm.name: [row[7] for row in results[(arm.name, 'bytes')]] for arm in arms}
    small, large = (amount for amount, _, _ in next(iter(runs.values()))[0])
    lines = [f'| arm, per run (median of rounds) | MiB per wall second at {small / MIB:g} MiB | at {large / MIB:g} '
             'MiB | over the response function, smaller | larger | data losses, larger | sender reductions per data '
             "loss, larger | sender's declared losses, larger | spurious, larger | sender window at the close, KiB, "
             'larger | sender smoothed RTT at the close, ms, larger |', '|---' * 11 + '|']
    for arm in arms:
        first, second = zip(*([link_run(amount, wall, counts, link) for amount, wall, counts in pair]
                              for pair in runs[arm.name]))
        cells = [cell((point[0] for point in first), 2), cell((point[0] for point in second), 2),
                 cell((point[1] for point in first), 2), cell((point[1] for point in second), 2)]
        cells += [cell((point[index] for point in second), digits)
                  for index, digits in ((2, 0), (3, 2), (4, 0), (5, 0), (6, 1), (7, 1))]
        lines.append(f'| {arm.name} | ' + ' | '.join(cells) + ' |')
    return lines + ['']


def bursts_table(arms, results, bursts):
    """Each crd-net arm's cost per burst at each gap, then the retake: the long gap's over the short's, round by
    round, and against the first arm that does not trim (a --baseline build) where there is one."""
    own = [arm for arm in arms if arm.own()]
    gaps = sorted({key[1][1] for key in results if isinstance(key[1], tuple)})
    lines = ['', '| arm | gap ms | CPU us per burst (both ends) | median | server | client | ms per burst past the '
             'gap | loop waits per burst (both ends) | server allocations per burst | client allocations per burst |',
             '|---' * 10 + '|']
    for arm in own:
        for gap in gaps:
            rows = results[(arm.name, ('bursts', gap))]
            best = min(rows, key=lambda r: r[0])
            median = statistics.median(r[0] for r in rows)
            counts = best[4]
            lines.append(f'| {arm.name} | {gap} | {best[0] * 1e6:,.1f} | {median * 1e6:,.1f} | {best[1] * 1e6:,.1f} | '
                         f'{best[2] * 1e6:,.1f} | {(best[3] - gap / 1000) * 1000:,.2f} | '
                         f'{counts[("server", "waits")] + counts[("client", "waits")]:,.1f} | '
                         f'{counts[("server", "allocations")]:.2f} | {counts[("client", "allocations")]:.2f} |')

    def retake(arm):
        short, long = (results[(arm.name, ('bursts', gap))] for gap in (gaps[0], gaps[-1]))
        return [(b[0] - a[0]) * 1e6 for a, b in zip(short, long)]

    lines += ['', f'| arm | CPU us per burst {gaps[-1]} ms apart over {gaps[0]} ms apart, median of rounds | least | '
              'most |', '|---|---|---|---|']
    base = next((arm for arm in own if not arm.trims), None)
    for arm in own:
        values = retake(arm)
        lines.append(f'| {arm.name} | {statistics.median(values):,.1f} | {min(values):,.1f} | {max(values):,.1f} |')
    for arm in (own if base is not None else ()):
        if arm.trims:
            values = [a - b for a, b in zip(retake(arm), retake(base))]
            lines.append(f'| {arm.name} over {base.name} | {statistics.median(values):,.1f} | {min(values):,.1f} | '
                         f'{max(values):,.1f} |')
    lines.append(f'\n{bursts[0]:,} and {bursts[1]:,} bursts a run')
    return lines


def pair(text):
    small, large = (int(value) for value in text.split(','))
    if not 0 < small < large:
        raise argparse.ArgumentTypeError('two sizes, the smaller first')
    return small, large


def parser():
    """The board's command line (its help is formatted through %-style substitution, so a literal % is doubled)."""
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument('--cerid', required=True, help='crd-quic-board')
    parser.add_argument('--msquic', help='crd-msquic-quic-board')
    parser.add_argument('--baseline', help="another build's crd-quic-board, run interleaved as its own offload arm "
                        "(built with this tree's cerid_quic_board.cpp: an older program reports no exchanges)")
    parser.add_argument('--cerid-version', type=int, default=0,
                        help="crd-net's arms' congestion interface version (0: the program's)")
    parser.add_argument('--baseline-version', type=int, default=0,
                        help="the baseline arm's congestion interface version (0: the program's); without --baseline "
                        "that arm is --cerid's program")
    parser.add_argument('--workload', choices=('all',) + WORKLOADS, default='all')
    parser.add_argument('--rounds', type=int, default=5)
    parser.add_argument('--handshakes', type=pair, default=(200, 2000), help='connections at the two sizes')
    parser.add_argument('--bytes', type=pair, default=(64 * MIB, 1024 * MIB), help='bytes at the two sizes')
    parser.add_argument('--memory', type=pair, default=(200, 2000), help='held connections at the two sizes')
    parser.add_argument('--bursts', type=pair, default=(10, 50), help='bursts at the two sizes')
    parser.add_argument('--burst-bytes', type=int, default=4096, help="a burst's bytes")
    parser.add_argument('--gaps', type=pair, default=(20, 300),
                        help='ms between bursts: below three PTOs (kept), then past them (trimmed)')
    parser.add_argument('--parallel', type=int, default=16, help='connections under way at once')
    parser.add_argument('--window', type=int, default=MIB,
                        help="a stream's first receive window (and crd-net's send buffer)")
    parser.add_argument('--sent-packets', type=int, default=0,
                        help="crd-net's sent-packet storage on its arms (0: the engine's)")
    parser.add_argument('--cross', action='store_true',
                        help="two arms that pair crd-net's program with msquic's (needs --msquic): each server with "
                        "the other's client")
    parser.add_argument('--receive-timestamps', action='store_true',
                        help="an offload arm whose ends ask each other for 32 receive timestamps an ACK frame, none "
                             "of whose reports either end may refuse")
    parser.add_argument('--ack-frequency', action='store_true',
                        help="an arm whose crd-net ends ask each other for their acknowledgement frequency (with "
                        "--cross, also msquic's client against that asking server)")
    parser.add_argument('--host-buffer', action='store_true',
                        help="an arm whose crd-net sockets keep the host's default receive buffer (its other arms take "
                        "the engine's, the most the host grants, as msquic's socket asks)")
    parser.add_argument('--guarded', type=int, default=0,
                        help="an arm whose crd-net ends share their sockets with STUN and guard the connection by "
                        "RFC 7675 consent from that many ICE sessions, the last paired (bytes and bursts only)")
    parser.add_argument('--baseline-guarded', action='store_true',
                        help="with --guarded and --baseline: the baseline build's own guarded arm, interleaved with "
                        "the guarded arm (the baseline must have --guarded)")
    parser.add_argument('--baseline-turn', action='store_true',
                        help="with --turn and --baseline: the baseline build's own TURN arms, each beside this "
                        "tree's (the baseline must have --turn)")
    parser.add_argument('--baseline-plain', action='store_true',
                        help="with --baseline: the baseline build's own arm without offloads (on Linux the io_uring "
                        "receive), interleaved with crd-net's")
    parser.add_argument('--free-slots', type=int, default=0, choices=range(4),
                        help="closed sockets after each end's own in its set, on every arm of --cerid's program (no "
                        "baseline arm): free slots its loop looks at once a turn")
    parser.add_argument('--open-sockets', type=int, default=0, choices=range(4),
                        help="idle open sockets after each crd-net end's own in its set, on every arm of crd-net's "
                        "programs, a baseline build's included: each wait is the set's own on all of them (not with "
                        "--guarded; with --free-slots at most 3 together)")
    parser.add_argument('--relay-paths', action='store_true',
                        help="with --guarded: each guarded arm's QUIC hosts, a baseline build's included (it must have "
                        "the switch), take their IceHost as their relay")
    parser.add_argument('--watch', action='store_true',
                        help="with --guarded: the guarded arm again, beside it, its IceHosts watching the host's "
                        "addresses, so each wait of its loop holds the watch's handle")
    parser.add_argument('--turn', action='store_true',
                        help="with --guarded: five arms that relay through a TURN server of crd-quic-board's own, "
                        "their QUIC hosts taking their IceHost as their relay: a relay-only client with and without "
                        "DONT-FRAGMENT, the same through a server that joins no trains, a client beside an allocation "
                        "on the direct pair, and a relay-only server with a direct client")
    parser.add_argument('--fixed-windows', action='store_true',
                        help="crd-net's stream windows and send buffers stay at --window instead of tuning "
                        "(msquic's tune regardless)")
    parser.add_argument('--netem', type=Link, help="a tc netem qdisc for the loopback, such as 'rate 100mbit delay "
                        "10ms loss 0.1%% limit 100000' (the limit counts datagrams): the board runs in a network "
                        'namespace of its own (unshare -Urn, Linux)')
    parser.add_argument('--check', action='store_true',
                        help='one short round: every arm completes with equal parameters (the CTest)')
    return parser


def main():
    options = parser()
    arguments = options.parse_args()
    if arguments.cross and not arguments.msquic:
        options.error('--cross pairs crd-net with msquic: give --msquic')
    if arguments.guarded and arguments.workload not in ('bytes', 'bursts'):
        options.error('--guarded runs one connection: give --workload bytes or bursts')
    if arguments.baseline_guarded and not (arguments.guarded and arguments.baseline):
        options.error("--baseline-guarded pairs two builds' guarded arms: give --guarded and --baseline")
    if arguments.baseline_turn and not (arguments.turn and arguments.baseline):
        options.error("--baseline-turn pairs two builds' TURN arms: give --turn and --baseline")
    if arguments.baseline_plain and not arguments.baseline:
        options.error("--baseline-plain pairs two builds' arms without offloads: give --baseline")
    if arguments.relay_paths and not arguments.guarded:
        options.error('--relay-paths relays through the guarded arms\' IceHosts: give --guarded')
    if arguments.watch and not arguments.guarded:
        options.error("--watch watches the guarded arms' IceHosts: give --guarded")
    if arguments.turn and not arguments.guarded:
        options.error('--turn relays a guarded connection: give --guarded')
    if arguments.open_sockets and arguments.guarded:
        options.error('--open-sockets runs plain sockets: a guarded end shares its own with STUN')
    if arguments.open_sockets + arguments.free_slots > 3:
        options.error('--open-sockets and --free-slots fill at most 3 places after the end\'s own socket')
    if arguments.netem and os.environ.get(NETNS) != '1':
        # Root of a new user namespace, which owns a new network namespace: its loopback is the board's link.
        environment = dict(os.environ, **{NETNS: '1'})
        return subprocess.run(['unshare', '-Urn', sys.executable] + sys.argv, env=environment).returncode
    if arguments.netem:
        arguments.netem.install()
        print(f'loopback: trains segmented as they leave, each datagram to {Link.IFB}: netem {arguments.netem.spec}')
    if arguments.check:
        arguments.rounds, arguments.handshakes, arguments.bytes, arguments.memory = 1, (8, 24), (MIB, 4 * MIB), (8, 24)
        arguments.bursts = (2, 4)
    sent, fixed, version = arguments.sent_packets, arguments.fixed_windows, arguments.cerid_version
    arms = [Arm('crd-net', arguments.cerid, offload=True, trims=True, sent_packets=sent, fixed=fixed, version=version),
            Arm('crd-net, no offload', arguments.cerid, offload=False, trims=True, sent_packets=sent, fixed=fixed,
                version=version)]
    if arguments.baseline or arguments.baseline_version:
        # Another build may not report trims; --cerid's own program does.
        arms.insert(1, Arm('crd-net baseline', arguments.baseline or arguments.cerid, offload=True,
                           trims=not arguments.baseline, sent_packets=sent, fixed=fixed,
                           version=arguments.baseline_version))
    asking = Arm('crd-net, asking', arguments.cerid, offload=True, trims=True, sent_packets=sent, fixed=fixed,
                 ack_frequency=True, version=version)
    if arguments.ack_frequency:
        arms.insert(1, asking)
    if arguments.receive_timestamps:
        arms.insert(1, Arm('crd-net, timestamped', arguments.cerid, offload=True, trims=True, sent_packets=sent,
                           fixed=fixed, version=version, receive_timestamps=32))
    if arguments.host_buffer:
        arms.insert(1, Arm("crd-net, host's buffer", arguments.cerid, offload=True, trims=True, sent_packets=sent,
                           fixed=fixed, host_buffer=True, version=version))
    if arguments.guarded:
        arms.insert(1, Arm('crd-net, guarded', arguments.cerid, offload=True, trims=True, sent_packets=sent,
                           fixed=fixed, version=version, guarded=arguments.guarded,
                           relay_paths=arguments.relay_paths))
        if arguments.watch:
            arms.insert(2, Arm('crd-net, guarded and watched', arguments.cerid, offload=True, trims=True,
                               sent_packets=sent, fixed=fixed, version=version, guarded=arguments.guarded,
                               relay_paths=arguments.relay_paths, watch=True))
    if arguments.turn:
        # Each of the baseline build's TURN arms beside this tree's, so a round runs the two in turn.
        arms[2:2] = [Arm(f'crd-net{baseline}, {turn}', program, offload=True, trims=not baseline, sent_packets=sent,
                         fixed=fixed, version=arguments.baseline_version if baseline else version,
                         guarded=arguments.guarded, relay_paths=True, turn=turn)
                     for turn in TURNS
                     for baseline, program in (('', arguments.cerid), (' baseline', arguments.baseline))
                     if not baseline or arguments.baseline_turn]
    if arguments.baseline_guarded:
        arms.insert(2, Arm('crd-net baseline, guarded', arguments.baseline, offload=True, trims=False,
                           sent_packets=sent, fixed=fixed, version=arguments.baseline_version,
                           guarded=arguments.guarded, relay_paths=arguments.relay_paths))
    if arguments.baseline_plain:
        plain = next(index for index, arm in enumerate(arms) if arm.name == 'crd-net, no offload')
        arms.insert(plain + 1, Arm('crd-net baseline, no offload', arguments.baseline, offload=False, trims=False,
                                   sent_packets=sent, fixed=fixed, version=arguments.baseline_version))
    for arm in arms:
        arm.free_slots = 0 if 'baseline' in arm.name else arguments.free_slots
    if arguments.msquic:
        msquic = Arm('msquic', arguments.msquic, group=False)
        arms.append(msquic)
    if arguments.cross:
        arms += [Arm('msquic server, crd-net client', arguments.cerid, offload=True, trims=True, sent_packets=sent,
                     fixed=fixed, server=msquic, version=version),
                 Arm('crd-net server, msquic client', arguments.msquic, group=False, server=arms[0])]
        if arguments.ack_frequency:
            # Its server sends min_ack_delay, so msquic's client may ask it for its acknowledgement frequency.
            arms.append(Arm('crd-net server asking, msquic client', arguments.msquic, group=False, server=asking))
    for arm in arms:
        arm.open_sockets = arguments.open_sockets if arm.offload is not None else 0
    sizes = {workload: getattr(arguments, workload) for workload in WORKLOADS
             if arguments.workload in ('all', workload)}
    try:
        results = board(arms, arguments.rounds, sizes, arguments.parallel, arguments.window, arguments.burst_bytes,
                        arguments.gaps, arguments.netem)
    except AssertionError as error:
        print(f'FAIL {error}')
        return 1
    print(table(arms, results, sizes, arguments.netem))
    return 0


if __name__ == '__main__':
    sys.exit(main())
