# Network foundation: threat model, capabilities, channels and transport

<!-- doc-role: contract -->
> Design contract of [NET.1](../ROADMAP.md#slice-net.1); status lives only in the ROADMAP. Read
> [ADR-0035](../decisions/0035-networking-architecture.md) and the
> [networking research](../research/2026-10-27-networking-and-crash-pipeline-2026-comparison.md) first.

Purpose: one secure, robust network foundation for every Cerid product class (games from duels to massively
multiplayer worlds, collaborative editors, DAW live sessions, Zoom-class calls, the crash pool, agent hubs). This
document is the NET.1 design: what is defended against whom, how authority is expressed, how channels are separated,
how packets are admitted, what browsers impose, which cryptography is allowed and how protocols and algorithms evolve.
The rows named in [the hand-off table](#hand-off) implement and prove each clause; nothing here is shipped capability.

## Review: the baseline and what the design reuses

Verified on 2026-10-31 against the tree: no `crd-net` module exists, and no source under `engine/`, `runtime/`,
`tools/` or `sandbox/` calls a socket, Winsock or a TLS library. The research's statement that networking is
entirely plan still holds. The foundation reuses these owned capabilities and duplicates none of them
([OWN.1](../ROADMAP.md#slice-own.1) records the owners):

| Need | Owner today | Use in the foundation |
|---|---|---|
| Checksums and non-cryptographic hashes | `crd-containers` checksum family (`crd/containers/checksum.hpp`: CRC-32, CRC-32C, XXH3-64, dispatched per CPU level) | Plaintext integrity hash at serialisation ([HW-RESILIENCE.1](../ROADMAP.md#slice-hw-resilience.1)), lockstep and rollback state hashes, capture file checks. Never an authenticator. |
| Fault injection | `crd-core` fault seams (`crd/core/fault_seam.hpp`, DIAG.9b), compiled out of shipping | NET-SIM adds a socket seam on the same pattern; no second injector. |
| Deterministic time | `crd-time` `DeterministicClock` | Virtual clocks of NET-SIM and replay; the transport reads time only through an injected clock. |
| Redaction classes | `crd-core` `RedactionClass` | Keys, tokens and payloads are Restricted in every diagnostic record and capture. |
| Crash and failure bundles | `crd-perf` bundles ([DIAG.5d](../ROADMAP.md#slice-diag.5d)) | Network context of [CRASH-FIX.1](../ROADMAP.md#slice-crash-fix.1) packs; no second bundle format. |
| Run records and replay | [DIAG.9a](../ROADMAP.md#slice-diag.9a), [4.2b](../ROADMAP.md#slice-4.2b) | One replay path for NET-SIM seeds, recorded sessions and rollback. |
| Seeded channel models | `hesap-comms` (AWGN, fading on a seeded Philox stream) | The pattern NET-DEBUG's loss models follow; network math lands in [HESAP-NET](../ROADMAP.md#slice-hesap-net). |
| File and async I/O | `crd-platform` | Crash pool and capture persistence; storage faults through the existing I/O seam. |

Two capabilities had no owner and this design assigns them (decisions [D1](#d1) and [D2](#d2)): `crd-net` owns
sockets, transport, sessions, channels, admission, conditioning, NAT traversal and capture; `crd-crypto` owns the
cryptographic provider interface, the key store, the CSPRNG and keyed pseudorandom functions. Both are OWN.1
registry entries. Since 2026-10-31 both modules exist (NET-STD's negotiation created `crd-net`, whose
`network.transport` signatures refuse a socket call or socket header in any other module, and its policy generations
created `crd-crypto`); since 2026-11-01 `crypto.providers` is landed with the [provider interface](#provider), whose
signatures refuse a cryptographic library header or randomness call in any other module. The review above records the
tree before both.

## Assets

| ID | Asset | Why it matters |
|---|---|---|
| A1 | Long-term identity keys (service, server, device, user) and policy-signing keys | Their theft lets an attacker impersonate a server or push a weaker policy. |
| A2 | Session secrets and tokens (traffic keys, resumption tickets, capability tokens, address-validation tokens) | Short-lived but enough to hijack or replay a session. |
| A3 | Authoritative simulation state (game worlds, digital twins) | Corruption breaks fairness or safety; plausible bad state is worse than a crash. |
| A4 | Project documents and history (collaboration) | Durable user work; loss or silent divergence is unacceptable. |
| A5 | Live media and music (voice, video, DAW audio) | Confidential content; latency is part of correctness. |
| A6 | Crash packs and telemetry | Personal data and process memory; regulated (COMPLY.2, CRA). |
| A7 | Agent authority (MCP tools, `ceridc` commands, fix-agent leases) | A remote command can edit projects, run code or actuate hardware. |
| A8 | Availability (CPU, memory, bandwidth, relay capacity, handshake capacity) | The cheapest thing to attack. |
| A9 | Metadata (who talks to whom, when, how much, from where) | Leaks behaviour even when content is encrypted. |
| A10 | Update and policy channel (signed fixes, crypto policy generations, rule generations) | A forged generation compromises every client at once. |

## Adversaries

| ID | Adversary | Capability assumed |
|---|---|---|
| V1 | Off-path spoofer | Sends packets with forged source addresses; sees no responses. |
| V2 | Passive on-path observer, including harvest-now-decrypt-later with a future quantum computer | Records all traffic for years. |
| V3 | Active on-path attacker or broken middlebox | Drops, delays, reorders, rewrites, injects; ossifies unknown fields. |
| V4 | Authenticated abusive client (cheater, griefer, scraper) | Holds valid credentials; sends well-formed but hostile traffic. |
| V5 | Compromised or faulty peer | Sends plausible but wrong state: a cheat, a bit flip before encryption, a bad NIC, a buggy build. |
| V6 | Honest-but-curious or malicious relay or server operator | Forwards traffic; must not read end-to-end encrypted groups. |
| V7 | Volumetric attacker (botnet, reflection) | Saturates links or handshake capacity; uses Cerid servers as reflectors if allowed. |
| V8 | Hostile content | Crash packs, logs, names and assets crafted to inject prompts or exploit parsers. |
| V9 | Insider or compromised service | Holds service credentials; moves laterally between services. |

## Trust boundaries

| ID | Boundary | Crossing it requires |
|---|---|---|
| B1 | Network to admission | Bounded parsing and admission ([admission pipeline](#admission)). |
| B2 | Admitted to authenticated session | A NET.2 handshake: mutual authentication for service links, server authentication plus a client credential otherwise. |
| B3 | Session principal to operation | A capability that covers the object, the operation and the budget ([capabilities](#capabilities)). |
| B4 | Endpoint to relay or forwarding server | End-to-end protection (MLS, SFrame) where the relay must not read. |
| B5 | Process to crash pool | Consent tier, redaction policy and pseudonymisation (COMPLY.2). |
| B6 | Remote agent to engine command surface | Capability tokens from the user; content and tool descriptions never grant authority. |
| B7 | Browser sandbox to Cerid service | Web-origin checks and token authentication; no client certificates. |

## Threat catalogue

Each threat names its mitigation and the row that implements and proves it. "Proves" means a test under
[NET-SIM](../ROADMAP.md#slice-net-sim) or [NET.4](../ROADMAP.md#slice-net.4) unless the row says otherwise.

| ID | Threat (adversary) | Mitigation | Row |
|---|---|---|---|
| T01 | Spoofed handshakes exhaust server state (V1, V7) | Stateless Retry under load, address-validation tokens, no per-source allocation before validation | [NET.2](../ROADMAP.md#slice-net.2), [NET.4](../ROADMAP.md#slice-net.4) |
| T02 | Reflection and amplification (V1, V7) | Three-times limit before address validation; version negotiation and resets only for datagrams large enough | NET.2, NET.4 |
| T03 | Post-quantum handshakes exceed the amplification limit (V1, V7) | Certificate compression (RFC 8879), raw public keys or pinned Cerid credentials for game and session servers (bound out of band, with the misbinding defence of the [TLS 1.3 profile](#tls-13-profile)), resumption, Retry; measured in round trips | NET.2 |
| T04 | Harvest now, decrypt later (V2) | Hybrid key exchange (X25519MLKEM768 by default) on every link; classical-only refused by a dated policy | NET.2 |
| T05 | Downgrade of version, extension or algorithm (V3) | Negotiated parameters bound to the handshake transcript; policy generations are monotonic ([agility](#agility)) | [NET-STD](../ROADMAP.md#slice-net-std), NET.2 |
| T06 | Ossification: middleboxes or peers break on unknown values (V3) | GREASE in every build, ignore-unknown semantics, QUIC bit greasing (RFC 9287) | NET-STD |
| T07 | Replay of captured packets or early data (V3) | AEAD packet-number windows; 0-RTT only for schema-declared idempotent operations with single-use tickets | NET.2, [NET.3](../ROADMAP.md#slice-net.3) |
| T08 | Session or token theft and reuse (V3, V9) | Short-lived capability tokens bound to the session's exporter secret; rotation and revocation generations | NET.2 |
| T09 | Parser exploits and decompression bombs (V3, V4, V8) | Generated bounds-checked decoders, size limits before allocation, ratio and output caps, continuous fuzzing | NET.3, NET.4 |
| T10 | Hash-flooding of connection and object tables (V1, V4) | Tables keyed by a secret keyed PRF from `crd-crypto`, never an unkeyed hash | NET.3, [4.2a](../ROADMAP.md#slice-4.2a) |
| T11 | Authenticated resource abuse (V4) | Per-principal quotas on streams, datagrams, bytes, reassembly and pending work; authorization before decode | NET.3, NET.4 |
| T12 | Plausible wrong state from a faulty or compromised peer (V5) | Server authority and validated transitions; plaintext integrity hash verified after decryption; lockstep and rollback state hashes; a named culprit and a typed error | NET.3, [HW-RESILIENCE.1](../ROADMAP.md#slice-hw-resilience.1), [4.2c](../ROADMAP.md#slice-4.2c), [ANTICHEAT](../ROADMAP.md#slice-anticheat) |
| T13 | Relay used as an open proxy or reflector (V4, V7) | Authenticated allocation, permissions limited to the session's peers, per-allocation quotas and accounting | [NET-REACH](../ROADMAP.md#slice-net-reach) |
| T14 | Relay or forwarding server reads content (V6) | MLS groups for end-to-end sessions; SFrame media keys from the MLS exporter | NET.2, [NET-LIVE](../ROADMAP.md#slice-net-live) |
| T15 | Metadata and traffic analysis (V2, V6) | ECH on public endpoints; padding policies per channel class; connection IDs rotate on migration; pseudonymous identities in crash packs | NET.2, NET.3, [CRASH-FIX.1](../ROADMAP.md#slice-crash-fix.1) |
| T16 | Path failure misread as attack or loss: LEO handovers, mobile handover, MTU blackholes (V3) | DPLPMTUD with a 1280-byte floor, migration, handover-aware congestion response | [NET-PATH](../ROADMAP.md#slice-net-path) |
| T17 | IPv6-only, NAT64 and CGNAT networks break reachability | Family-neutral addresses, Happy Eyeballs (RFC 8305), NAT64 prefix discovery (RFC 7050), no IPv4 literals in protocols | NET-REACH, [NET.5](../ROADMAP.md#slice-net.5) |
| T18 | Lateral movement between services (V9) | Mutual authentication on every service link; capabilities scoped per service; no shared secrets between tenants | NET.2, [NET-SERVER](../ROADMAP.md#slice-net-server) |
| T19 | Forged policy, rule or fix generations (V3, V9) | Generations signed by offline hardware-held keys; monotonic numbers; signed remote disable | NET-STD, NET.2, [SUPPLY.1](../ROADMAP.md#slice-supply.1) |
| T20 | Hostile crash data drives an agent (V8) | Packs are untrusted data; the fix agent consumes them under AGENT.3's defence | [CRASH-FIX.2](../ROADMAP.md#slice-crash-fix.2), [AGENT.3](../ROADMAP.md#slice-agent.3) |
| T21 | Remote agent exceeds its authority (V4, V8) | Capability tokens issued by the user; operations authorised per object and budget; content never widens them | NET.2, [MCP-ADAPT.0](../ROADMAP.md#slice-mcp-adapt.0) |
| T22 | Debug key logs or capture keys ship (V9) | RFC 9850 key logging and capture keys compiled out of shipping and refused at runtime when built in; a CI guard | NET.2, [NET-DEBUG](../ROADMAP.md#slice-net-debug) |
| T23 | An actively exploited vulnerability goes unreported | CRA Article 14 workflow (24-hour, 72-hour and 14-day reports) fed by the crash pool; provenance recorded for every networked build | [COMPLY.3](../ROADMAP.md#slice-comply.3), [SEC.1](../ROADMAP.md#slice-sec.1), CRASH-FIX.2 |
| T24 | Volumetric saturation beyond host capacity (V7) | Documented capacity and failure envelopes; upstream mitigation and relay fronting; never a "DDoS-proof" claim | NET.4, NET.5, NET-SERVER |

<a id="product-classes"></a>
## Threat model per product class

The catalogue applies everywhere; each class weights it differently and adds its own semantic duties.

| Class | Dominant threats | Class-specific design |
|---|---|---|
| Competitive duels and action games | T11, T12, T07, T24 | Server authority; inputs validated for range and rate; rollback and lockstep state hashes; lag compensation bounded by a declared rewind window (4.2c). |
| Large lobbies and massively multiplayer worlds | T01, T11, T12, T24 | Interest management limits what each client learns; authority leases and exactly-once handoff between shards; an overload mode that degrades fidelity before admission ([NET-SCALE](../ROADMAP.md#slice-net-scale)). |
| Collaborative editors | T08, T11, T21, T07 | Durable transactions with idempotency keys; per-object capabilities; offline edits re-authorised on reconnect; stale authorization rejected ([COLLAB](../ROADMAP.md#slice-collab)). |
| DAW live sessions and performances | T14, T15, T16 | Media on datagram channels with FEC; end-to-end keys where a relay is used; clock quality from [NET-TIME](../ROADMAP.md#slice-net-time). |
| Zoom-class calls and webinars | T14, T15, T13, T24 | MLS group keys and SFrame; selective forwarding servers see ciphertext only; relays authenticated (NET-LIVE, NET-REACH). |
| The crash pool | T09, T20, T23, T24 | A separate upload endpoint and principal; consent tier and redaction before upload; authorisation and size limits before decode (CRASH-FIX.2). |
| Agent hubs and remote tooling | T21, T18, T08 | Capabilities per tool and project; read, edit, install, publish and actuate separated; actions journaled ([CMD](../ROADMAP.md#slice-cmd)). |
| Digital twins and ROS 2 bridges | T12, T16 | Physical actuation is a separate capability; state from devices is validated as from a faulty peer ([4.2e](../ROADMAP.md#slice-4.2e)). |

<a id="capabilities"></a>
## Principals and capabilities

- **Principals** are users, devices, services, server instances and agents. Each has a long-term key in the
  `crd-crypto` key store (hardware-backed where available). Authentication (B2) establishes the principal;
  authorisation (B3) is a separate step on every operation.
- **A capability** is a signed, expiring token: principal, audience service, scope (project, world, object set or
  tool), permitted operations, budget (rate, bytes, objects), issue and expiry times, the policy generation it was
  issued under and its holder's key, each presentation bound to its session by the session's exporter, so a stolen
  token is useless without the key and a proof useless in another session ([S15](#capability-tokens) binds the holder
  rather than one session, so a token outlives a reconnection and can be delegated). Capabilities only attenuate: a
  holder can derive a narrower one, never a wider one.
- **No ambient authority.** A connection grants nothing by itself; a message is executed only when a capability
  covers its object, operation and budget. Content, tool descriptions, asset names and model output never grant or
  widen authority (system quality contract).
- **Revocation** is a signed revocation generation; servers check token generation against it at admission (B3) and
  at every renewal. Expiry is short (minutes for game and agent tokens, hours for collaboration), with renewal over
  the authenticated session.
- **Early data.** TLS 1.3 and QUIC 0-RTT carry only operations their schema declares idempotent; a non-idempotent
  game or project mutation never executes as replayable early data.

<a id="channels"></a>
## Sessions and channels

**Game and project traffic never share a session.** Live simulation and durable project collaboration have different
semantics (G12): each is its own session type with its own application protocol identifier (ALPN), its own exporter
labels for keys and token bindings, its own schemas and its own authorisation context. A shared command schema does
not make one update protocol correct for both; the shared parts are the transport, admission and cryptography.

| Session type | Purpose | Protocol family |
|---|---|---|
| Game | Authoritative live simulation | Game control and replication schemas |
| Project | Durable collaboration on documents and assets | Project transaction schemas |
| Media | Calls, webinars, live music | Media control plus SFrame-protected media |
| Crash upload | Consented pack upload | Upload schema; a separate endpoint and principal |
| Agent | Remote tools and commands | Command schemas over capabilities |
| Service | Server-to-server links (fleet, matchmaking, relays, pool) | Mutually authenticated service schemas |

Every channel declares, in its authored schema: reliability, ordering, priority class, maximum message size, rate and
byte budgets, replay semantics (idempotent or not) and padding policy. Channel classes:

| Class | Reliability and order | Typical use |
|---|---|---|
| Control | Reliable, ordered | Session control, capability renewal, version and rule generation handshakes |
| Input | Unreliable, redundant (last N inputs per datagram) | Player input for prediction and rollback |
| State | Unreliable, latest wins | Snapshots and deltas |
| Event | Reliable, unordered | Game events, chat |
| Transaction | Reliable, ordered, durable acknowledgement, idempotency key | Project mutations |
| Bulk | Reliable, flow-controlled, chunked and resumable | Asset and project synchronisation |
| Media | Unreliable datagrams with FEC | Voice, video, music |

<a id="transport"></a>
## Transport

- **Layering** follows the amended ADR-0035: Layer 1 transport (`crd-net`, 4.2a) is standalone, with no scene or
  job dependency; it runs its own I/O loop behind an executor seam and reads time only through an injected clock,
  so NET-SIM drives it with virtual sockets and the `DeterministicClock`.
- **Paths.** QUIC v1 and v2 with unreliable datagrams (RFC 9000, RFC 9369, RFC 9221) is primary. A TCP and TLS 1.3
  path serves networks that block UDP. Browsers use WebTransport with a WebSocket fallback ([below](#browsers)). A raw
  UDP path serves LAN and headless simulation ([S55](#raw-path)), but every path that can reach a non-loopback address
  is authenticated and encrypted with the same session keys; there is no plaintext mode in any build. NET-SIM's
  virtual sockets never leave the process.
- **One session model over every path.** Sessions, channels, capabilities and schemas are identical across paths;
  a session migrates between paths (QUIC migration, or a resumption on the fallback path) without the application
  seeing anything but a latency change.
- **Memory.** Connection state comes from fixed-size pools sized by configuration; steady-state packet handling makes
  no heap allocation. Reassembly and pending buffers are counted against the principal's quota.
- **Path behaviour** (PMTU, ECN, pacing, congestion control, offloads, migration policy) belongs to NET-PATH;
  reachability (ICE, STUN, TURN, MASQUE, Cerid relays) to NET-REACH.

<a id="sockets"></a>
### Sockets

**S33. Addresses and datagram sockets** (4.2a, threats T01, T02 and T10;
[endpoint.hpp](../../engine/foundation/net/include/crd/net/endpoint.hpp),
[udp.hpp](../../engine/foundation/net/include/crd/net/udp.hpp); 2026-11-08).

- **One representation per address.** An IPv4 address keeps four bytes and twelve zeros, a zone index only on
  IPv6, and a dual-stack socket reports an IPv4 peer as IPv4, never as `::ffff:a.b.c.d`; so S3's prefix buckets
  (`IpAddress::prefix`) and every table keyed by a peer see one key for one host. Text is read per RFC 4291 and
  written per RFC 5952 by crd-net itself, never by the host, so captures and NET-SIM print alike on every platform;
  IPv4 octets with leading zeros are refused (some readers take them as octal).
- **Stage S0 is a batch into the caller's storage.** `DatagramSocket::receive` fills caller-owned slots without
  waiting (Linux: one `recvmmsg` per 32 datagrams; Windows and macOS: one call each), marks a datagram longer than
  its slot as truncated, and allocates nothing; `send` stops at the first datagram that cannot leave and names why,
  with `Busy` for back-pressure (a full socket buffer or device queue). Datagrams above a family's UDP payload and
  crossings of families are refused before the host sees them.
- **A server is not stopped by one peer.** Windows sockets hold their port exclusively (`SO_EXCLUSIVEADDRUSE`)
  and ignore ICMP port and TTL reports (`SIO_UDP_CONNRESET`, `SIO_UDP_NETRESET`), and a stale ICMP report on any
  host is skipped instead of ending a receive; sockets are non-blocking and not inherited by child processes.
- **The seam.** The transport drives only `DatagramSocket`; NET-SIM's virtual sockets and NET-DEBUG's conditioner
  implement it, and `wait_readable` is the one blocking call. Each datagram carries its ECN codepoint ([S67](#ecn));
  PMTU, pacing and offloads (GSO, GRO, USO, URO) are NET-PATH's, added behind the same interface.
- **Offloads** (2026-11-21, NET-PATH). A train is datagrams to one peer with one codepoint, each the first's size but
  a shorter last (`segment_train`): at most 64 (every kernel's `UDP_MAX_SEGMENTS`) and the family's UDP payload, and a
  first datagram whose next is shorter goes alone, so a PMTU probe neither joins nor leads one (a forwarding hop
  drops a train whole when its datagram size exceeds the hop: one ICMP report, every datagram lost). On Linux
  `send` hands each train to the host as one `sendmmsg` message with `UDP_SEGMENT`, its datagrams gathered where they
  lie in the send queue (no copy), each run that lies end to end one iovec (2026-12-05: `SendQueue`'s slots do, so a
  train of full datagrams is one, which cut the bare sender's system time 13%); a train the host refuses for anything but
  back-pressure goes again a datagram a message so each meets its own error, EIO (an IPsec route, or before Linux
  6.11 a device without checksum offload) also turns segmentation off for the socket, and a train lost past the
  socket (ENOBUFS) is lost whole. `UdpOptions::coalesce_receive` takes `UDP_GRO`: a slot of `kMaxTrainBytes` then
  holds a train and its datagram size (`ReceivedDatagram::segment`); one train has one codepoint (GRO joins only
  equal TOS and traffic classes). `IoLoop` reads a coalescing socket into `train_slots` such slots and hands each
  datagram on in place, a datagram past `slot_bytes` or a truncated train's cut last one truncated. `segment_send = false` keeps the
  portable path; `features()` reports both offloads per socket and `offload_counters()` what they did. Windows
  (USO, URO, as msquic): a socket segments where `UDP_SEND_MSG_SIZE` reads back (never set on the socket, which
  would segment PMTU probes too); each train is one `WSASendMsg`, one `WSABUF` per run in place, with a
  `UDP_SEND_MSG_SIZE` control message. A refused train goes again a datagram a call (a CE train, which Windows
  refuses, then leaves unmarked); `WSAEOPNOTSUPP`, or `WSAEINVAL` for an unmarked train, turns segmentation off
  (no local send reaches that branch: Windows refuses none of the shapes `segment_train` makes).
  `coalesce_receive` sets `UDP_RECV_MAX_COALESCED_SIZE` to the IPv6 UDP payload and reads `UDP_COALESCED_INFO`
  through the same control reader as `UDP_GRO`.
- **io_uring receive** (2026-11-21, NET-PATH; [udp_ring.cpp](../../engine/foundation/net/src/udp_ring.cpp)). On
  Linux 6.0 and later (never Android, whose sandbox kills a process that calls io_uring) a `UdpSocket` arms one
  multishot `recvmsg` over a ring of `UdpOptions::ring_buffers` buffers (64 by default) that the host selects itself,
  and `receive` reads the completions back without a call while they wait. Each buffer holds any datagram
  (`kMaxUdpPayloadV6`, or a train with `coalesce_receive`) and starts a page, so the memory a ring backs follows the
  datagrams that arrive; `receive_bytes` reports the bound. A coalescing socket takes the ring only with
  `ring_trains` and otherwise reads its trains through `recvmmsg` (2026-12-05): a train fills most of a buffer and the
  host takes the buffers in turn, so its copies spread over the whole ring's colder memory (the blast board read 7%
  more CPU a datagram at 64 buffers and 15% at 256, and more loss from 16 up), and the QUIC board's two ends ran 1 to
  3% more MiB per CPU-second on `recvmmsg` in two interleaved runs at each window. A slot left empty is lent the buffer until that socket's
  next `receive` (`lent_receive`), so `IoLoop` keeps no storage for such a socket and hands datagrams on in place,
  cut to `slot_bytes` as a slot would cut them; a slot with storage takes a copy. The ring, its buffers, the request
  shape and 64 report buffers live in pages of their own (`crd::vm`), never in the movable socket. A one-shot poll
  watches the error queue (POLLERR) and is armed again after each receive: the receive alone learns of an ICMP
  report only from the socket's error, which `sendmmsg` drops when it meets it past its first message, and reports a
  receive leaves past its budget complete the watch again at once. The host runs a request's completions as the
  thread that armed it, so the first receive on another thread cancels and rearms both requests there (a new
  generation in each `user_data`; a datagram the old receive still completes is read as any other). The end the host
  posts for a cancelled or replaced receive carries nothing, also when it lands after the thread that armed it
  ended: a wait, the socket's or a set's, that wakes on such ends alone reads them and sleeps on for the time left
  (`UdpSocket::settle`, `DatagramSocket::waited`, 2026-12-13), so it says readable only for what a receive returns;
  a completion that carries a datagram, a report or an error stays for the receive. The host takes a buffer before it reads, so with every buffer lent the receive is not armed
  again and the wait watches the socket itself until the next receive gives the buffers back; an end the host posts
  right behind the last datagram taken is read at once, so it wakes no wait. Closing cancels the requests and reads
  each one's last completion before the pages go. The host posts a completion on the reading thread's next kernel
  transition, never by interrupting it (`COOP_TASKRUN` with `TASKRUN_FLAG`, as the zero-copy send): a receive that finds
  none but the flag set enters the host once to run them, and a wait runs them as it enters (a receive another thread
  still holds posts on that thread's next call or scheduler tick until the first receive here takes it over); an
  interrupt for each train that arrived while the thread ran cost a loopback server 3% of its CPU (2026-12-05). Anything
  the host refuses (no io_uring, a sandbox, a kernel before 5.19, which refuses those setup flags, or before 6.0, which
  refuses the multishot flag at once on the still unbound socket) and `CRD_NET_UDP_RING=0` keep `recvmmsg`;
  `crd-net-udp-recvmmsg` and `crd-net-router-namespace-recvmmsg` run every real-socket case again on that path
  (and on `sendmmsg` alone). A socket that asked for a ring and has none says why (2026-11-24):
  `SocketFeatures::ring_refusal` names the step (`Count`, `Off`, `Memory`, `Setup`, `Register`, `Arm`; Registered I/O
  reports the same steps) and `ring_error` the host's errno or Windows error there, so a resource refusal (ENOMEM,
  EMFILE) reads as the host's limits and a sandbox's (Setup, EPERM) as its policy. A refusal of memory or kernel
  resources (ENOMEM, ENOBUFS, EAGAIN; Windows' memory, quota and WSAENOBUFS codes) at Memory, Setup or Register is
  asked again with half the buffers, down to 4 (2026-11-24): `SocketFeatures::ring_buffers` reports the count held and
  the first refusal stays named. A descriptor limit or a policy refuses any count, so it ends the ring at once. Zero-copy receive (`IORING_OP_RECV_ZC`) needs Linux 6.15 and a NIC that splits headers.
- **Zero-copy send** (2026-11-21, NET-PATH; [udp_ring.cpp](../../engine/foundation/net/src/udp_ring.cpp)).
  `DatagramSocket::send_stable` is `send` from a caller that keeps each datagram's bytes unchanged until
  `sends_released()` passes its number (a socket numbers what it takes, `sends_taken()`); the default copies, so
  NET-SIM's sockets and the conditioner are unchanged. `SendQueue` hands its slots over that way and keeps a slot a
  lending socket sent (`lent()`) until released, counted against that socket's admission share, written by no one; its
  destructor waits for the host. With `UdpOptions::zero_copy_bytes` set, a Linux 6.3 `UdpSocket` opens a second
  io_uring, whose completions never wake the receive ring's wait, and sends each message of that size and of at most
  17 page fragments (MAX_SKB_FRAGS: past it the host fails EMSGSIZE, which slots 1500 bytes apart reach past about 12
  datagrams) as `IORING_OP_SENDMSG_ZC` with copy reports. The messages of one send form one linked chain with
  MSG_DONTWAIT, so they leave in order, the first failure ends it and a full socket is Busy within the call; the result
  is what `sendmmsg` would return, so every copied path's error handling applies. A message the host fails zero-copy
  goes again copied (EOPNOTSUPP also ends lending). A notification follows each result flagged `IORING_CQE_F_MORE`;
  COOP_TASKRUN with TASKRUN_FLAG posts it on the next kernel transition the socket asks for, never by interrupt. Eight
  notifications in a row reporting a copy (loopback, veth) turn zero-copy off, and every 1024th send that wants it
  probes again. `close()` waits for every notification.
- **Zero-copy measured** (`[.udp-board]` under `unshare -Urn`, linux-gcc-release, WSL2 Linux 6.6, a dummy device that
  sends in place, 20000 messages, 3 rounds; sender CPU a KiB, zero-copy against copied): 1 datagram of 1200 B 764-783
  ns against 560-566; 8 in slots 139-147 against 93-98, contiguous 201-213 against 89-92; 12 in slots 110-111 against
  74-77, contiguous 174-182 against 69-72; 54 contiguous (64800 B, 16 pages) 121-123 against 41-42. Zero-copy costs
  1.4 to 2.9 times a copy here at every size, so `zero_copy_bytes` defaults to 0; a host whose own board shows a gain
  (a NIC that segments UDP and sends from the pages) sets it. A real NIC's numbers are the cloud run's, through
  `QuicHost` as well as `send_stable`: in send-queue slots a datagram apart a train past about 12 datagrams exceeds
  the fragment bound and goes copied, so a host train lends only when its slots lie end to end.
- **Zero-copy proof.** `test_udp_zero_copy.cpp`: lending exactly where the host has it, never through `send()` or under
  the size; loopback's copy reports turning it off after eight and the 1024th send probing; a move. `[.netns]` (a
  dummy device behind a 500 kbit/s token bucket, which keeps buffers charged to the socket): a 12-datagram train held
  about 230 ms and given back with no copy; Busy within 50 ms with every datagram before it numbered; a `SendQueue`
  keeping the twelve slots it lent full until the bucket sent them, its end waiting; a train in slots past 17 fragments
  sent copied as one train; a datagram past the MTU failing zero-copy, again copied and `MessageTooLarge` there.
  `test_io_loop.cpp`: lent slots, their share, numbering beside another caller's sends, dropped datagrams freed, the
  destructor's wait. Teeth seen failing: no destructor wait, lent slots outside admission, no fragment bound (EMSGSIZE
  refusals), no MSG_DONTWAIT (sends blocked past 50 ms), and a copied retry that did not stick to its message
  (two refusals for one).
- **Registered I/O** (2026-11-21, NET-PATH; [udp_rio.cpp](../../engine/foundation/net/src/udp_rio.cpp)). With
  `UdpOptions::registered_io`, a Windows `UdpSocket` is made with `WSA_FLAG_REGISTERED_IO` and posts `ring_buffers`
  receives (`RIOReceiveEx`, deferred, one commit a call), each in a buffer of `ring_datagram_bytes` (any datagram by
  default, a train with `coalesce_receive`) registered on its own, as the host's contract for a buffer in use asks.
  `receive` dequeues completions in user mode, copies or lends them as io_uring's are, and posts a copied buffer again
  at once and a lent one at the next call. Such a socket takes no other Winsock call (`WSAPoll`, `WSARecvMsg` and
  `WSASendMsg` fail with WSAENOTSOCK, measured), so it also sends through Registered I/O: each datagram is copied into
  one of 64 registered slots, a train end to end into one of 8 that hold `kMaxTrainBytes`, and handed over with
  `RIO_MSG_DEFER` and one `RIO_MSG_COMMIT_ONLY` a call. Control messages (codepoint, `UDP_SEND_MSG_SIZE`) go behind a
  `RIO_CMSG_BUFFER` header, without which the host ignores them (measured: no mark, a train sent as one datagram), and
  USO then segments the train. A send's error arrives with its completion, read at the next send and counted in
  `sends_failed` (the datagram is lost, as a path's drop is; a train also in `trains_refused`), and the errors that end
  segmentation or marking in a `WSASendMsg` call end them here, except Busy while every slot is in flight and
  MessageTooLarge past a slot (`send_bytes`); CE, which Windows refuses (WSAEINVAL, also late here), leaves unmarked at
  once. The socket refuses FIONBIO and SIO_UDP_NETRESET, which it does not need. Its receives are the posted buffers
  alone: a datagram that arrives while none is posted is lost whatever SO_RCVBUF says (measured), so a host sizes
  `ring_buffers` for its bursts and lent slots, and the buffers' pages stay locked: it is off by default. The host's
  request queue is unsynchronised, so one thread makes a socket's sends and receives (an `IoLoop` does). Anything the
  host refuses before the bind closes the socket and opens a plain one.
- **Event waits.** Every Windows socket now waits on an event: Registered I/O's receive queue signals one
  (`RIONotify`, armed after each receive, set at once while a completion waits, manual reset), and a plain socket's
  `WSAEventSelect(FD_READ)` sets one, reset at each receive's start and set again by a read that leaves a datagram or
  one that arrives after the last read; so a plain wait may wake once with nothing left. `SocketSet` waits on any mix
  in one `WaitForMultipleObjects`.
- **Registered I/O measured** (`[.udp-board]`, win-release on this host's loopback, 400000 datagrams of 1200 bytes 32 a
  call, 3 rounds, cycles a datagram by `QueryThreadCycleTime`): receiver 523-573 against `WSARecvMsg`'s 1842-2347,
  sender 5489-6881 against `WSASendMsg`'s 5976-7533; nothing lost with 4096 buffers. On loopback the sender's thread
  also runs the delivery, so the receiver's 3.4-4.1 times is its own work; a real NIC's split is the cloud run's.
- **Registered I/O proof.** `test_udp_rio.cpp`: taken exactly where asked and sized as named, the plain path for any
  other count; lent and copied slots at 1, 7 and 64 a receive with every codepoint (CE arriving unmarked) to and from a
  plain socket; four posted buffers holding four of a burst of twenty and the next ones arriving; a datagram cut past
  its buffer and past a copied slot, a send past a slot refused with the ones before it sent; a 40-datagram train
  through USO from one slot; a late failure counted, and a train failing late refused with segmenting left on; a
  receive of no slot leaving the wait set; mixed sets waking for either kind and not after the last
  datagram; a move and a reopen. The QUIC hosts' loopback cases run again over it (`test_quic_client.cpp`).
- **Socket sets** (2026-11-21, NET-PATH). A loop and its host serve a `SocketSet` of up to four sockets, one per
  path a connection knows ([S75](#migration)); a single socket converts to a set of one, so a one-socket host is
  unchanged. Each received datagram names the socket it arrived on (`ReceivedDatagram::socket`), a stateless answer
  leaves by that socket, and each turn reads every socket within `batches_per_poll`, so a flood on one starves none.
  The set waits as one: sockets with a host descriptor (`wait_handle()`) in one `poll` or `WSAPoll`, the Linux error
  flag handed back (`waited()`); a set holding a simulated socket asks each without waiting, then the first for at
  most 1 ms, and returns so the caller turns again. `SendQueue` names each datagram's socket and hands each socket
  its own in the order queued, so a busy socket holds back no datagram queued for another; slots stay where they
  were written (an order array of slot indices is compacted, no bytes move), and one naming a socket the set lacks
  is dropped and counted. ECN and path MTU discovery run only where every socket of the set offers them. A socket
  takes at most 128 datagrams a call (two of the host's longest trains), and a call to a segmenting socket ends
  before a train it would cut (`segment_train` over one datagram past the batch), so a quantum leaves as one train.
- **Send admission** (2026-11-21, NET-PATH). The sockets share the queue's slots with a guaranteed share each,
  slots / (2 x sockets) and at least one where the slots allow (a reserved minimum per queue over a shared buffer); a
  socket takes a free slot only while as many stay free as the other sockets' shares still lack, so a stalled socket
  fills at most the rest and the invariant (the sum over sockets of max(queued, share) never exceeds the slots) keeps
  every share reachable. The host passes the held sockets to `QuicConnection::send(out, now, held)`: a path on a held
  socket gets nothing and moves no packet number, counter, ECN or amplification state (`held_back()` asks for a
  retry), so a connection's new path leaves while its old socket's backlog stands, and a held connection whose ACK
  or pacer deadline has passed is served again after `send_retry_ns`, not at once. The held check runs before the
  connection knows whether it has anything to write, so one on a held socket with nothing owed is also served again
  each `send_retry_ns` while the socket stalls, as a full queue made every connection before (no regression; a
  precise answer is open). A server's refusal leaves by the
  socket its Initial reached. A server whose padded Initial the amplification limit cannot carry sends what later
  spaces owe (an ACK of 0-RTT, Handshake data) unpadded within the credit, the PTO staying disarmed for the held
  Initial (RFC 9000 sections 8.1 and 14.1, RFC 9002 section 6.2.2.1): before, its owed ACK reported a timer due that
  nothing served.

<a id="ingress"></a>
### Ingress

**S34. The I/O loop and admission stages S1 to S3** (4.2a, threats T01, T02 and T10;
[quic_header.hpp](../../engine/foundation/net/include/crd/net/quic_header.hpp),
[connection_table.hpp](../../engine/foundation/net/include/crd/net/connection_table.hpp),
[ingress.hpp](../../engine/foundation/net/include/crd/net/ingress.hpp),
[io_loop.hpp](../../engine/foundation/net/include/crd/net/io_loop.hpp); 2026-11-08).

- **Two seams.** The loop reads time only through `TransportClock`: monotonic nanoseconds for timers and rates, Unix
  seconds for address validation tokens (`HostClock` maps crd-time's `TickClock` and `WallClock`). Its work is
  `poll()`, one bounded turn that never blocks: per socket, `batches_per_poll` batches' worth of datagrams (a
  coalescing socket's trains counted by datagram, so a peer that does not segment, one datagram a train slot, gets
  the turn a plain socket gives it), so timers run under a flood, then the queued answers and the handler's timers; it returns when it next needs to run. Each receive's datagrams are handed on at a time read after it returned, never older than their arrival ([S73](#receive-timestamps), 2026-12-15). Whoever calls it is
  the executor: `run()` on a thread of its own, waiting in `wait_readable` until then, a frame, a job, or NET-SIM
  stepping virtual time. crd-net takes no job system: crd-jobs would tie Layer 1 to the engine's scheduler (ADR-0035).
- **S1** reads the first packet's form, version, connection IDs, an Initial's token and the packet's extent, nothing
  under protection. Version 1 and 2 IDs above 20 bytes, packets with fewer than 20 bytes from the packet number on
  (RFC 9001's sample) and Lengths past the datagram are dropped; other versions are read by RFC 8999's invariants (IDs
  to 255 bytes) so they can be answered. The QUIC bit is not checked here (RFC 9287). A client Initial under 1200
  bytes or with a Destination Connection ID under 8 bytes is dropped (RFC 9000 sections 14.1 and 7.2).
- **S2** is a table keyed by SipHash-2-4 (`PrfKey`), linear probing at load at most one half with backward-shift
  deletion, its slots allocated once. containers' `HashMap` does not fit: its hasher is stateless and public, it grows,
  and it stops the process when memory runs out, where this table must refuse when full and allocate nothing after
  construction. A coalesced datagram goes where its first packet goes.
- **S3** proves an address by a Retry token (an invalid one is answered with an INVALID_TOKEN close, S43) or by a
  single-use NEW_TOKEN token (an invalid one counts as none). Unproven handshakes pass a
  global and a per-prefix rate (/64 IPv6, /32 or a configured prefix IPv4) and otherwise get a Retry; proven ones pass
  a global rate and charge their prefix. Prefixes share a fixed array of `SharedRateGate`s chosen by a keyed hash, so
  no per-source state exists before validation, a collision only tightens, and a server's loops share one limit.
- **Answers.** Retry and Version Negotiation pass one global rate and answer only datagrams of at least 1200 bytes, so
  both stay below RFC 9000's three times (at most 553 and 129 bytes). Version Negotiation swaps the IDs, sets the
  fixed bit (RFC 7983 multiplexing) and lists one reserved version at a random position; Retry draws a fresh
  16-byte Source Connection ID (the server's default ID length, 8 to 20 configurable). An answer the host cannot take
  waits in a fixed ring; a full ring drops new answers, which the client's retransmission asks for again.

<a id="quic-frames"></a>
### QUIC frames and transport parameters

**S35. Frames and transport parameters** (4.2a, threats T01 and T02;
[quic_frame.hpp](../../engine/foundation/net/include/crd/net/quic_frame.hpp),
[quic_transport_parameters.hpp](../../engine/foundation/net/include/crd/net/quic_transport_parameters.hpp);
2026-11-08).

- **Frames** (RFC 9000 section 19, RFC 9221's DATAGRAM): one flat `QuicFrame` whose views point into the decrypted
  payload, read without allocation. Every section 19 bound is checked on read, ACK ranges included, so nothing read
  later can underflow; a type in a longer encoding than its shortest is PROTOCOL_VIOLATION (section 12.4), an
  unknown type FRAME_ENCODING_ERROR, and a refusal consumes nothing. A run of PADDING is one frame. Writers emit the
  shortest encodings into a span and refuse, writing nothing, what no reader would accept; ACK frames are written from
  descending ranges with their ECN counts. Placement (table 3, NEW_TOKEN and HANDSHAKE_DONE from servers only,
  DATAGRAM in 0-RTT and 1-RTT) is one function.
- <a id="quic-transport-parameters"></a>**Transport parameters** (section 18, RFC 9221, RFC 9287, RFC 9368): read for
  the side that sent them, defaults filled, unknown and reserved ones skipped; TRANSPORT_PARAMETER_ERROR for a
  malformed or repeated parameter, a value outside section 18.2's bounds, a server-only parameter from a client and an
  RFC 9368 parsing failure. Connection IDs are copied; a peer's version list is kept to 16 entries (no deployed set
  comes near it), so the reader allocates nothing. Writers emit only what differs from a default and always one
  reserved parameter (31 * N + 27) and one reserved version, from caller entropy, so peers that do not ignore unknowns
  fail in testing.
- **Checks after the handshake**: section 7.3's connection ID authentication (absence TRANSPORT_PARAMETER_ERROR,
  mismatch PROTOCOL_VIOLATION, a preferred address with zero-length IDs refused), and RFC 9368's compatible
  negotiation: the server's choice among the client's versions that the first flight converts to (versions 1 and 2
  convert both ways), the server's check of the client's chosen version, and the client's downgrade check after
  Version Negotiation, a version 1 server without the parameter read as listing version 1 alone (section 8).

Evidence: `test_quic_frame.cpp` and `test_quic_transport_parameters.cpp` (RFC 9001 appendix A's CRYPTO, ACK and
client parameters byte for byte, every kind round tripped, every truncation and bound, random ACK range sets, the
placement table restated, every refusal and check path), eleven source mutations each caught, and
`crd-fuzz-net-quic-codec` (rewrite and re-read oracles, ACK ranges, the reserved parameter).

<a id="quic-packets"></a>
### QUIC packets

**S36. Packets per encryption level** (4.2a, threats T06, T07 and T09;
[quic_packet.hpp](../../engine/foundation/net/include/crd/net/quic_packet.hpp); 2026-11-08).

- **One writer for every packet.** `QuicPacketWriter` lays the header into the room a datagram has left, the caller
  writes frames into `frames()`, and `seal()` pads with PADDING to the largest of the sample's floor (four bytes from
  the packet number on, RFC 9001 section 5.4.2), the caller's floor (`quic_datagram_floor`: 1200 bytes for a datagram
  carrying an Initial, RFC 9000 section 14.1) and NET.3's `padded_size()` under the channel's block (S30), then writes
  the Length in its shortest encoding (reserved at the room's size and moved down, so a small Handshake ACK costs one
  byte), seals and protects. The QUIC bit is cleared only when the caller says so, from entropy, toward a peer that
  sent grease_quic_bit (RFC 9287); the key phase bit comes from the protection state. Nothing is allocated.
- **Reading trusts nothing before the AEAD.** `QuicDatagramPackets` walks coalesced packets and stops at a packet
  whose Destination Connection ID differs from the first's (section 12.2). `open()` drops a cleared QUIC bit unless
  this end sent grease_quic_bit, removes header protection, decodes the packet number against its space, drops
  duplicates and stale packets (the space's 256-bit window) before the AEAD, and only after it opens checks the
  reserved bits (PROTOCOL_VIOLATION) and refuses an empty packet (section 12.4). A failed open leaves the last 16
  bytes as received, for the connection's stateless reset check; failed opens across all keys meet the AEAD's
  integrity limit or a lower one the transport sets (AEAD_LIMIT_REACHED). Frame placement is checked where frames are
  dispatched, by `quic_frame_allowed` (S35).
- **Keys are discarded in code** (RFC 9001 section 4.9): a client's Initial keys with its first Handshake packet, a
  server's with the first Handshake packet it opens, Handshake keys at `confirm()`, a client's 0-RTT keys when its
  1-RTT keys arrive; a server's 0-RTT keys and the previous 1-RTT receive key go when the connection's timers say
  (three PTOs). `install(handshake)` takes every key `QuicHandshake` has ready after each `provide()`; a Retry or a
  compatible version change re-derives the Initial keys.
- **Key phases** (section 6). Three receive keys rotate as previous, current and next, the next derived ahead so a
  key update costs no timing difference; a packet of the other phase with a number below the current key's smallest
  opens with the previous key, else with the next. An update is initiated only after confirmation, with a packet of
  the current phase acknowledged, the previous key gone and the peer's answer seen; `seal()` starts one by itself at
  three quarters of the key's limit or of the transport's own interval, and a key that reaches its limit unupdated
  refuses (AEAD_LIMIT_REACHED). One send key advances in place (`QuicPacketKey::update` of itself: a sender never
  needs an older one), and a provider failure in that step leaves none and closes (INTERNAL_ERROR, `Provider`). A
  peer's update is followed by the send key; a second one before this end sent an
  acknowledgement in the new phase, newer keys on a lower packet number than older keys protected, and a current
  packet below an older key's largest are KEY_UPDATE_ERROR. An older key above the newer key's first packet is tried
  as the next phase's and never opens, so it is dropped rather than detected.

Evidence: `test_quic_packet.cpp` (RFC 9001 appendix A.2, A.3 and A.5 and RFC 9369's packets written byte for byte
from their frames and read back; every padding floor, block and Length size; every writer refusal; coalesced, foreign
and truncated datagrams; each discard; every trust check; key updates initiated, answered, reordered and refused on
each rule; an update interval reaching Exhausted; a real `QuicHandshake` carried in these packets to 1-RTT in both
versions, HANDSHAKE_DONE confirming it) and `crd-fuzz-net-quic-packet` (received datagrams and writer round trips).

<a id="quic-recovery"></a>
### QUIC recovery

**S37. Acknowledgements and loss recovery** (4.2a, threats T06 and T09;
[quic_recovery.hpp](../../engine/foundation/net/include/crd/net/quic_recovery.hpp); 2026-11-08).

- **Receiving** (RFC 9000 section 13.2). `QuicAckTracker` holds a space's received numbers as at most 32 merged
  ranges; when full, the smallest range goes, which is legal because the packet window (S36) refuses any number
  already opened and everything below its span. An ACK is owed at once for an ack-eliciting Initial or Handshake
  packet, a packet out of order or after a gap, a CE mark or the second ack-eliciting packet, otherwise within this
  side's max_ack_delay; non-ack-eliciting packets owe nothing. The ACK frame holds as many of the largest ranges as
  the room takes, the delay since the largest arrived (exponent 3 in Initial and Handshake, whose ACKs precede the
  parameters, this side's own after) and the ECN counts once a marked packet arrived. When a packet carrying an ACK is
  acknowledged, the ranges up to its largest are retired, the largest received number always kept (13.2.4). A 1-RTT
  ACK that nothing owes (it reports only the peer's ACK-only packets) rides one packet a smoothed RTT, not every
  packet (13.2.1 lets it wait): the peer still retires its ranges each round trip, and a bulk sender writes and its
  receiver reads one ACK frame a round trip (2026-11-25: 6% of the board's bulk CPU; `acks_sent` counts them).
- **Sending.** Each space's sent packets sit in number order in caller storage, which bounds what a connection
  holds in flight (`can_send`; a full space refuses, and data stops eight entries short so that ACK-only packets and
  probes can always free the peer's: `can_send_data`). An outstanding ACK-only packet (neither ack-eliciting nor in
  flight) holds its entry only until another packet needs one: nothing acknowledges it by itself, so behind a dark
  return path a storage full of them held even a PING back until a backed-off probe timeout. `on_sent` gives the
  oldest one's entry to the new packet (its discard is an event, so a PATH_ACK record settles) and keeps the order.
  Numbers rise and may leave gaps: a sender skips numbers from entropy, and each entry keeps the run skipped just
  before it (`unsent_from`), so the entry of a packet after a skip is never given up. An ACK naming a number never
  sent, above the last or in a held run, is `AckOfUnsent` (PROTOCOL_VIOLATION, sections 13.1 and 21.4) and changes
  nothing; a given-up number was sent and reports nothing.
  Settled entries leave only from the head, so a lost packet held a probe period for a late acknowledgement keeps
  every later one stored while each ACK frame names them again. An acknowledged entry therefore holds a jump to the
  next entry that may not be (path halving; it shares the loss time's storage), and the ACK walks and loss detection
  look only at the entries a frame settles, the lost ones and a few jumps; a jump in the loss walk is an
  acknowledgement between, which ends a persistent-congestion run. Each entry also counts the skips up to it
  (`gaps`), so a range's `AckOfUnsent` check is two binary searches and its boundary entry. `visited()` counts what
  the walks looked at (2026-12-02: 14 entries a frame behind a held loss with 8,192 stored, 12,300 before).
- **Recovery is RFC 9002 appendix A in code.** RTT samples only when the largest acknowledged is newly acknowledged
  and an ack-eliciting packet is among them; min_rtt ignores the delay, the delay is capped at max_ack_delay only
  after confirmation, ignored in Initial, and never takes a sample below min_rtt. Loss by three packets or 9/8 of
  max(smoothed, latest) RTT (at least 1 ms), the remainder setting the loss timer; the probe timeout is smoothed +
  max(4 rttvar, 1 ms), plus max_ack_delay in Application, doubled per expiry and reset by an ACK once the peer has
  validated the address, one newly acknowledging an ack-eliciting packet (RFC 9002 section 6.2.1 resets on any: an
  ACK-only packet's acknowledgement may come any time later, and under a held rule writing fewer ACK frames one sent
  before a multipath server's path went dark moved its PATH_ACKs back into the dark, 2026-12-05); a timeout served late
  counts as on time (its space's newest ack-eliciting packet a period before it), so it probes once rather than through
  every backoff step at once (2026-12-03); the Application space waits for confirmation, a client with nothing in flight
  before validation sends an anti-deadlock Initial (Handshake once it has those keys), a server blocked by the
  amplification limit arms nothing until a datagram arrives. Discarding Initial or Handshake keys removes the space's
  packets from flight as `on_discarded`, forgets its ranges and resets the backoff. Persistent congestion is a run of
  lost ack-eliciting packets sent after the first sample with no acknowledged packet between whose send times span more
  than three times (PTO + max_ack_delay).
- **Spurious losses raise the thresholds** (RFC 9002 section 6.1, by RFC 8985 section 6.2's mechanism; 2026-11-08).
  A lost packet stays in its slot for one probe period after its loss, or until a send needs the slot, so a late
  acknowledgement shows the loss was spurious: no event (its loss was reported), nothing back in flight, counted in
  the outcome for a controller's undo, and an RTT sample when it is the frame's largest (appendix A, which forgets
  lost packets, takes none; the send-to-acknowledgement time is still that packet's path). A send needing a slot
  drops held packets from the head only until one is free. The packet threshold rises to
  the reordering seen (the largest acknowledged before the frame, less the packet, plus one), capped at 32; a loss the
  time threshold declared widens the time threshold by a quarter of min_rtt once a round trip, the window capped at
  smoothed_rtt. Both return to RFC 9002's after 16 loss detections with no spurious loss. A peer timing its ACKs to
  fake reordering (T09) gains at most the caps: a loss then waits for 17/8 of an RTT or the probe timeout.
- **Congestion is NET-PATH's.** Controllers read the per-packet events (losses of a detection before the
  acknowledgements of the same frame) and the outcomes' totals; nothing here allocates or reads a clock.
- **Paths** (RFC 10069 section 5, [S78](#multipath); 2026-11-21). Everything above is kept per path slot: one
  Application space, estimate, backoff, pair of thresholds and bytes in flight per open path ID, slot 0's shared with
  the Initial and Handshake spaces, under one loss detection timer.

Evidence: `test_quic_recovery.cpp` (42 cases: ranges merged, full and retired, every ACK trigger, frames read back
with trimmed ranges and ECN, the estimator worked by hand, each threshold, the backoff, confirmation, anti-deadlock,
amplification, discards, persistent congestion's three conditions, unsent acknowledgements, full storage and its
ring, spurious losses with their retention, steps, caps and decay, and the path slots of S78), 43 source mutations
each caught, and `crd-fuzz-net-quic-recovery` (a model of every packet sent and received, spurious losses and the
thresholds used, per path slot).

<a id="quic-streams"></a>
### QUIC byte streams and flow control

**S38. Byte streams and flow control** (4.2a, threats T09 and T11;
[quic_stream.hpp](../../engine/foundation/net/include/crd/net/quic_stream.hpp); 2026-11-08). One owner for every
ordered byte stream QUIC carries: each stream's data and each encryption level's CRYPTO data (S11's `provide` takes
it in order; `take` consumes the handshake's copy, so the sent bytes stay here until acknowledged).

- **Receiving** (RFC 9000 sections 2.2, 4.5 and 7.5). `QuicReceiveBuffer` stores data by offset in a window of its
  capacity from the first unread byte, with one bit per byte for what arrived past the contiguous end: memory is fixed
  and exact whatever the peer overlaps, leaves out or repeats, and a frame of an acknowledged packet is never dropped.
  Data in order touches no bit (it moves the contiguous end; a watermark says when early bits may continue it). Refused, changing
  nothing: a final size contradicted (a FIN at another size, data past it, a FIN below the data received;
  FINAL_SIZE_ERROR), data past the window (FLOW_CONTROL_ERROR, or CRYPTO_BUFFER_EXCEEDED for CRYPTO data, whose
  window is the handshake's `receive_limit`), and other bytes at an offset already held (PROTOCOL_VIOLATION, the
  "MAY" of section 2.2 taken). A RESET_STREAM's final size is a zero-length FIN at that offset.
- **Sending.** `QuicSendBuffer` keeps written data until acknowledged, with one bit per byte for lost data and for
  data acknowledged past the acknowledged end (an acknowledgement in order touches none, as on receipt). The next chunk is the lowest lost run, else data never sent below the flow-control limit, never across
  the storage's end; the FIN rides on the chunk ending at the final size or goes alone (it takes no credit). A loss
  never marks bytes another copy had acknowledged; the room frees as the acknowledged prefix grows.
- **Credit** (sections 4.1, 4.2 and 13.3). `QuicSendCredit` only rises and owes one DATA_BLOCKED or
  STREAM_DATA_BLOCKED per limit while data waits, again if that frame is lost. `QuicReceiveWindow` checks every end
  against the limit, owes an update once half the window was read (an eighth at the window's maximum while read at
  the pace that would double it, an eighth within half a round trip: half a window's lag held a peer that sends no
  blocked frame to 55% of it a round trip, seven eighths at least 85% in the unit model and 90.5% between two
  connections whose client writes only within `send_credit()` and `connection_credit()`, so owes no blocked frame; a
  slower reader keeps half steps, whose updates draw fewer ACKs,
  [2026-12-02](../sessions/2026-12-02-net-path-window-eighth.md),
  [2026-12-02](../sessions/2026-12-02-net-path-never-blocked.md)), when the peer reports itself
  blocked at the latest
  limit (only if it can rise; one blocked at an older limit sent that before the latest update arrived, which is on
  its way or owed again by its loss: answering it doubled a window the path did not need, 2 to 4 MiB on a 312 KB path,
  [2026-12-02](../sessions/2026-12-02-net-path-stream-window.md); at the window's maximum, which cannot double, it is
  owed the read since, which keeps a fixed window at its rate:
  [2026-12-02](../sessions/2026-12-02-net-path-fixed-window.md)) or when the latest update was lost, and doubles the
  window up to its maximum when updates come
  within two smoothed RTTs (the auto-tuning of Chromium's QUIC flow controller), so the window follows the
  path's bandwidth-delay product without a configured guess; a stream's maximum is its buffer's capacity. An update
  owed only because the latest was lost goes again unchanged and tunes nothing (a loss says nothing of the reader).
- **Storage.** Capacities are multiples of 64 bytes; the bitmaps are 1/8 of the receive capacity and 1/4 of the send
  capacity, the caller's. Nothing allocates or reads a clock. `grow()` (2026-11-24) moves what a buffer holds into
  larger storage the caller gives: every offset keeps its residue modulo 64 in both rings, so bytes move in at most
  three runs and bitmaps a word at a time, and a FIN or final size alone needs no room (a RESET_STREAM's final size
  past the buffer allocates nothing). `release()` (2026-11-24) gives the storage up once a buffer holds nothing
  (everything that arrived read, everything written acknowledged), keeping its offsets; a buffer without storage
  takes only what needs no room, and `grow()` gives it storage again. `QuicBufferStore` and `quic_hold()` are the one
  owner of taking that storage from an allocator, for the stream set and the connection's CRYPTO levels: one block
  per buffer, doubled from one chunk up to the limit as the data needs, and no block for data that ends past the
  limit (the buffer refuses it).

Evidence: `test_quic_stream.cpp` (13 cases: storage, order, gaps, duplicates, changed bytes, the window and its wrap,
the final size's three refusals, any order of 50 overlapping streams, room, flow-controlled fresh data, lost data
first and acknowledged copies kept, the FIN sent, lost, resent and acknowledged, both credits, and a 6000-byte stream
carried whole over 20 seeded paths that lose, reorder and duplicate, with auto-tuned updates), 24 source mutations each
caught, and `crd-fuzz-net-quic-stream` (per-byte models of both buffers and the window's bounds).

<a id="quic-connection"></a>
### The QUIC connection

**S39. The connection core** (4.2a, threats T01, T06, T07 and T09;
[quic_connection.hpp](../../engine/foundation/net/include/crd/net/quic_connection.hpp); 2026-11-08). One owner for a
connection's state: it carries S11's handshake in S36's packets, settles S37's events and S38's buffers, and is
sans-I/O (`receive`, `send` until 0, `next_timer_ns`, `on_timeout`), so NET-SIM and NET-DEBUG drive it unchanged.

- **Handshake.** Each level's CRYPTO data is reassembled by S38 and provided in order; every key the handshake has is
  installed after each `provide()`. The peer's transport parameters are read and checked the moment they arrive
  (section 7.3's connection IDs, RFC 9368's version_information both ways, after Version Negotiation too), and set
  recovery's max_ack_delay and exponent, the grease bit and the idle timeout. The server confirms on completion and
  sends HANDSHAKE_DONE until it is acknowledged; the client confirms on reading it. Initial keys and their space go
  with a client's first Handshake packet and a server's first opened one, Handshake keys at confirmation.
- **Sending.** One datagram coalesces Initial, Handshake and 1-RTT packets, each with the ACK its space owes or may
  carry. A datagram with a client's Initial, a server's ack-eliciting Initial or a PATH_RESPONSE reaches 1200 bytes,
  the padding in its last packet; a server discards a client Initial in a datagram under 1200 bytes. Before the
  client's address is proven (a token at accept, or its first Handshake packet) a server sends at most three times
  every byte it received, and with less than one useful packet of credit it tells recovery it is blocked, which
  disarms its timer until a datagram arrives. The QUIC bit is cleared per packet from entropy toward a peer that sent
  grease_quic_bit, and 1-RTT packet numbers are skipped, so an ACK naming one closes with PROTOCOL_VIOLATION
  (section 21.4). A peer can move the rate once a round, so a skip is checked about once a window, as quiche spaces
  them: the next skip is 20 packets plus a uniform draw from half to twice the path's window in packets on, the window
  term at most 1,024 (`quic_skip_distance`), so an inflated window still meets one every 2,068 packets. One in 64 had
  cost a gap each: an ACK at once from a receiver asked for a reordering threshold (draft-ietf-quic-ack-frequency-14
  section 6.2), 6.5 thousand of 17 thousand a GiB, and a range in every ACK frame. Both come from one draw a packet,
  bit 0 for the QUIC bit and the bits above it for the next distance, so neither tells of the other (the packet in a
  skipped number's place clears its bit as often as any other). The
  entropy is SipHash-2-4 over a counter under a key from the provider, or a configured seed for a deterministic run.
- **The frame ledger.** CRYPTO ranges, HANDSHAKE_DONE and RETIRE_CONNECTION_ID frames of each sent packet are records
  in a bounded ring that `QuicSentPacket::token` points into; recovery's events settle them (acknowledged, lost:
  resent, discarded: dropped). A full ring holds those frames back; ACKs and probes still go. A probe sends its
  space's unacknowledged CRYPTO data again, else a PING (RFC 9002 section 6.2.4), and the 16th ACK-only packet in a
  row carries a PING, because a peer need not acknowledge ACK-only packets and only an acknowledged one retires the
  ranges it reported (RFC 9000 section 13.2.4). An owed ACK counts toward `next_timer_ns()` only where `send()` can
  write it (keys held, space kept, storage free), so a caller's loop never spins on a timer nothing serves. A frame
  that settles through a record counts as content only while the ring has room, and an ACK not yet owed rides only
  with other frames: a waiting frame or datagram that cannot go (a full ring, a datagram over a probe timeout's
  floor) never draws packet after packet of nothing but an ACK.
- **Frames.** Every type is dispatched. Stream and flow-control frames go to S40's stream set, whose frames follow the
  connection's own in 1-RTT packets as records in the same ledger; DATAGRAM frames go to S41's datagrams. The peer's
  connection IDs are held to this side's active_connection_id_limit with Retire Prior
  To honoured, the ID in use moved off a retired one, and retirements owed or in flight bounded by twice the limit
  (CONNECTION_ID_LIMIT_ERROR). A PATH_CHALLENGE is answered; a PATH_RESPONSE (none was sent) is PROTOCOL_VIOLATION, and
  RETIRE_CONNECTION_ID is S42's. A client keeps its server's latest NEW_TOKEN token.
- **Close.** An error closes with CONNECTION_CLOSE at the highest level and, before confirmation, the lower levels
  this side still holds keys for; CRYPTO_ERROR at the alert's level; an application close in Initial and Handshake
  packets becomes APPLICATION_ERROR without its reason. Closing answers datagrams after 1, 2, 4, ... of them for three
  PTOs; a peer's close drains for three PTOs; the idle timeout is the smaller non-zero max_idle_timeout, at least three
  PTOs, restarted by an opened packet and by the first ack-eliciting packet sent after one (section 10.1); `ping()` is
  the keep-alive. A client's Version Negotiation packet that lists its version is ignored, and one that does not ends
  the connection naming the version to retry in.
- **Memory.** Every table comes from the injected allocator at construction. Each level's CRYPTO buffers
  (2026-11-24) take storage through `quic_hold()` as its data needs, up to `crypto_bytes`, give it back once they hold
  nothing, and at once when the level's keys are discarded (RFC 9001 section 4.9), which happens exactly when its
  packets stop opening. Refused storage closes with INTERNAL_ERROR: on receipt, for data within
  the limit, and on sending, for a level owing nothing (no acknowledgement would ever make room). An established
  connection holds no CRYPTO storage. The growing tables (2026-11-24) follow the flight too. Each packet number
  space's sent-packet storage starts at 22 entries (the reserve, two probes and the next packet, twice) and, after
  each packet recorded, keeps that much room past what it holds, doubling up to `sent_packets` plus the reserve, so
  `QuicRecovery` answers exactly as the full storage would (`swap_storage` moves the entries, oldest first). A refused
  growth keeps the smaller storage, which only holds packets back sooner. A `sent_packets` or `sent_frames` of 0 (the
  default) takes the controller's (`quic_sent_limits()`): the maximum, 65,536 packets (`kQuicMaxSentPackets`), and
  eight records a packet (2026-12-02): a table costs only what the flight uses, so the congestion window and the
  peer's credit bound a flight (measured to about 11,700 packets, one stream's 16 MiB buffer). The earlier 128 held
  any 20 ms path to about 9 MiB/s, on real kernel sockets as in the simulator
  ([session](../sessions/2026-12-02-net-path-paced-host.md)). BBR keeps that earlier 128 and 1,024
  (`kQuicBbrSentPackets`, `kQuicBbrSentFrames`) until its Startup stops overshooting the 2.5 MB/s interop rows, a
  temporary bound pinned by a test. `set_congestion()` reads the limits again; a storage a lower ceiling left larger
  takes data only while it holds fewer entries a packet cannot reuse (`QuicRecovery::held()`) than the ceiling
  ([session](../sessions/2026-12-02-net-path-bbr-default-bound.md)). Every slot's first storage is taken at
  construction, so no packet of the peer's makes a connection allocate; Initial's and Handshake's go back at discard
  and a closed slot's returns to the first size. The frame ledger starts at 64 records and doubles up to
  `sent_frames` when a record finds it full; a packet's token is its first record's number (modulo 2^31), so it still
  names the records after a move, and a refused growth closes with INTERNAL_ERROR (the frame is in the packet
  already). Once nothing ack-eliciting is in flight, three PTOs after the last ack-eliciting packet either way (a
  receiving end that keeps reusing its streams' buffers keeps them), a grown table shrinks to its first size when that
  holds what it keeps, else to twice that, the stream slots no open stream holds give their buffers back
  (`QuicStreamSet::trim`, 2026-11-24), and `next_timer_ns()` names that time; it names none while no table grew and no
  stream closed holding buffers since the last trim. The held-packet ring is taken
  only when a packet waits for its keys and goes back once it holds none; a refusal drops that packet. Tokens
  (2026-11-24) take storage of exactly their size: a client's Initial token (configured, or a Retry's, whose Retry is
  dropped when the storage is refused) goes with its Initial keys, and the NEW_TOKEN token stays until a later one
  replaces it (a client refused the storage keeps none; a server's `give_new_token` refuses). The Initial,
  Handshake and 0-RTT keys (2026-11-24, 5.6 KiB) are one block `QuicPacketProtection` takes at its start and wipes
  and frees once all three levels are discarded, so a confirmed connection holds only its 1-RTT keys; a keyed
  connection takes none, and a refused block refuses the start. The TLS provider (2026-11-24) frees its handshake
  configuration when the handshake ends (`SSL_set_shed_handshake_config`: every later reader was listed, and the
  one that read it, the receive limit, is kept by `QuicHandshake` from `init()`), and a level's outgoing CRYPTO buffer
  exists only while data waits there. A context's TLS settings (2026-11-25: pins, names, ALPN list, ticket keys)
  live once in its provider context, which each connection holds, so a session keeps only what it narrows (84 bytes);
  the connection's own transport parameters are its stored configuration's, filled in place, and a client's 0-RTT
  parameters are read again from the handshake's ticket bytes when needed. What the provider still holds for an established connection (its connection
  and handshake state, the 1-RTT placeholder AEAD contexts and the established session, 2.9 KiB on the board where 5.4 were before) has no
  release short of freeing the connection, which the exporter (`export_keying_material`, WebTransport's and the
  capability bindings') and a client's later tickets still need. Each path slot's congestion controller (2026-11-24)
  lives in storage of its policy's size (`congestion_bytes()`: CUBIC 576 bytes, BBR 680, GCC 2,216 on Linux GCC),
  which `QuicPathControl::reserve` takes for every slot at construction, with a handover learner (1,488 bytes) only
  where the connection learns, so opening a path allocates nothing. A live `set_congestion()` to a larger controller
  reserves every slot first and changes no path on a refusal; a path's first `set_handover_learning()` takes its
  learner, which stays with the control. Counting: `buffer_allocations()` (every allocation after construction),
  `buffer_bytes()` (stream and CRYPTO buffers) and `table_bytes()`.

Evidence: `test_quic_connection.cpp` (22 cases: both versions to confirmation, nothing allocated after construction;
40 seeded paths that lose 20%, duplicate 10% and reorder; a server held to three times what it received and silent
while blocked; lost first flights and a lost HANDSHAKE_DONE; idle timeout and keep-alives; key updates and the
previous key's discard; closing, draining and an early application close; an alert's CRYPTO_ERROR at its levels;
connection ID and downgrade checks; Version Negotiation; refusals; and, from a raw peer, every refused frame with its
error, CRYPTO past the window, frames out of place, connection IDs with retirement, PATH_CHALLENGE and acknowledgements
of skipped and unsent numbers, a small Initial discarded, ACK-only runs freed by a peer that acknowledges only
ack-eliciting packets, full storage without a due timer; the test network fails any timer that stays due), 27 source
mutations each caught, and `crd-fuzz-net-quic-connection` (network scripts and raw-peer frames in 1-RTT and Initial
packets, with the same stall oracle).

<a id="quic-stream-set"></a>
**S40. The connection's streams** (4.2a, threats T09 and T11;
[quic_stream_set.hpp](../../engine/foundation/net/include/crd/net/quic_stream_set.hpp); 2026-11-08). `QuicStreamSet`
is the one owner of a connection's streams (RFC 9000 sections 2 to 4, 13.3 and 19.4 to 19.14): their states, both
credits and their frames. It knows nothing of packets: the connection asks it for frames and settles their records.

- **Slots.** Each of the four stream types has a fixed pool of slots, each holding S38's buffers and credits, taken
  from the injected allocator once. A slot's buffers (2026-11-24) come when its stream first has data for them
  (a stream carrying only a FIN or a reset takes none), `first_bytes`
  each (4 KiB by default, or the limit when smaller), and double as its data needs up to `receive_bytes` and
  `send_bytes`: the receive buffer before it stores data the windows allowed, the send buffer before `write()` or
  `send_room()` would find no room. The slot keeps them for its later streams, so a steady load allocates nothing,
  until the connection is idle both ways for three PTOs: `trim()` then gives back the buffers of every slot no open
  stream holds (an open stream keeps its own), as msquic frees a stream's when it closes.
  What the receive buffers need at once is bounded by connection flow control (the sum of each stream's highest offset
  less what was read is at most the connection window), so they hold under twice it plus 4 KiB per open stream; kept
  buffers make every slot's limits the worst case, which was the cost of every connection before. Room
  the windows granted that the allocator refuses closes the connection with INTERNAL_ERROR (as msquic and ngtcp2
  do); a send buffer that cannot grow takes less, none at all when refused its first. `first_bytes` at the limits
  gives a slot whole buffers with its first data.
  `buffer_allocations()` and `buffer_bytes()` say what the buffers took; `send_owed()` what a stream's send buffer
  still holds (room no longer says it is empty). Measured: on the QUIC board a
  connection made its 1 MiB windows' buffers whole at connect, so its handshakes per CPU-second followed the window
  (915); grown on demand, 3,693 at 1 MiB and 3,626 at 64 KiB, bytes unchanged
  ([board](../bench/2026-11-24-net-path-stream-buffers.md)). The send limit follows the path (2026-12-02): with
  `send_max_bytes` set, a slot's limit doubles from `send_bytes` toward it at the writer's next `write()` or
  `send_room()` after its buffer held the stream, full at its limit with every byte sent and none lost or waiting on
  credit while the writer waited (Linux's TCP grows a send buffer only when the buffer, not the window, limited
  it). Credit, the congestion window, a loss and QMux's acknowledgement on taking leave it; the slot keeps the limit
  with its buffer until `trim()`, and `send_limit()` reads it. On a 20 ms netem path the board's crd-net arm moved
  608 MiB/s against 27 with a fixed 1 MiB buffer, the loopback held its cost and memory per held connection was
  unchanged ([session](../sessions/2026-12-02-net-path-send-buffer.md)). Open streams of a type are kept in ID order (IDs open in rising order, so an
  append keeps it) and found by binary search; a free stack hands out slots. A peer's frame for a higher stream of
  its own opens every lower one (section 3.2); a frame for a stream already freed is ignored; a stream this side
  never opened is STREAM_STATE_ERROR, as is a frame for the part a unidirectional stream lacks, and one past this
  side's grant is STREAM_LIMIT_ERROR.
- **Limits** (section 4.6). The peer may hold as many streams of a type as this side has slots for it, so its
  implicit opens always find a slot: MAX_STREAMS grants the streams freed plus the slots, owed once half the slots
  were freed since the last grant or at once to a peer that sent STREAMS_BLOCKED. A slot is freed only when both parts
  are terminal and the application polled its events, so a peer can never outrun an application that does not read.
  This side opens within the peer's grant and owes one STREAMS_BLOCKED per limit it reached.
- **Credit** (sections 4.1, 4.2 and 4.5). Every stream's data passes the stream's credit and the connection's, both
  ways, through S38's `QuicSendCredit` and `QuicReceiveWindow`; the connection's sums are running totals (each
  stream's highest offset received, its bytes read, its fresh bytes sent), so freeing a stream changes neither window,
  and a RESET_STREAM's final size counts as received and read. Lost data resent takes no new credit.
- **States** (sections 3.1 to 3.5). A STOP_SENDING resets the send part with the peer's code; a reset stream's final
  size is its bytes sent and its lost data is never sent again; RESET_STREAM and STOP_SENDING go again when lost until
  acknowledged (STOP_SENDING only while the data is still wanted); a lost MAX_STREAM_DATA goes again unless the final
  size is known, a lost MAX_DATA or MAX_STREAMS while it is the latest, a lost blocked frame while that is the limit
  (section 13.3). After STOP_SENDING arriving data is dropped and its credit returned.
- **Reliable resets** (draft-ietf-quic-reliable-stream-reset-11, parameter 0x1d, frame 0x24, 2026-11-09). A reset may
  keep the stream's first bytes, toward a peer that advertised it. In the machinery it is a FIN at a smaller offset:
  the kept bytes are sent and resent as data before a FIN is, what lies above leaves the buffer and is never sent
  again, and the part ends when the frame with the current size and those bytes are acknowledged. The frame waits until
  the kept bytes have all gone once, so its final size lies within both credits with no separate check. A second call,
  or a STOP_SENDING, only lowers the size; the code and final size never change. The receiver offers bytes up to the
  smallest size named, never `fin`, and shows the reset when they are read; a reordered larger size is ignored. A size
  may stop inside a frame, so a framing layer told `reset_coming` gives the bytes up instead of waiting. It is in the
  early context, so a server cannot withdraw it under a ticket. QMux has no such frame and refuses the option.
- **Sending.** `next_frame()` hands the connection one frame that fits its room with the record that settles it:
  MAX_DATA, MAX_STREAMS, STREAMS_BLOCKED and DATA_BLOCKED first, then the listed streams by RFC 9218's urgencies
  (0 first, 3 by default) and round robin within one, each stream's control frames before its data. Each call names
  its route (`QuicStreamRoute`, 2026-11-23): the path slot writing and whether it carries data. A stream pinned to a
  path ID open in a slot (`pin()`; `open_path()` and `stop_path()` follow the connection's slots) gives its data only
  to that slot, which takes it even without `any`; everything else needs `any`. A pinned stream is skipped, never a
  wall, and `stop_path()` unpins every stream of the slot ([S78](#multipath)). A stream is
  listed while it owes anything; `has_frame()` is exact (a credit-starved stream is listed but reports nothing), so a
  connection never spins on work it cannot write. Stream frames carry an explicit Length, so the packet's padding can
  follow them.
- **Application.** `open`, `write` (with the FIN), `reset`, `stop_sending`, `set_urgency`, and a zero-copy read:
  `peek()` gives the bytes that arrived without a gap as a view of the stream's buffer, `consume()` gives them up.
  Events are a per-slot mask (opened, readable, writable, reset, stop asked, all sent) in a queue of slots: at most one
  entry per slot, so it never fills and nothing is dropped.
- **The connection.** Its limits are `QuicConnectionConfig::streams`, from which it fills the transport parameters;
  the peer's arrive with the handshake. Its frame ledger now records the stream set's frames too, eight records per
  packet by default; a full ledger holds frames back and drains as packets settle.

Evidence: `test_quic_stream_set.cpp` (14 cases, every frame crossing as bytes: the limits and parameters; opening
within the grant with STREAMS_BLOCKED once per limit and again when lost; every stream frame error; implicit opening
through each of the five frame kinds; both credits with one blocked frame each per limit; lost credit frames by
section 13.3; MAX_STREAMS following the freed slots only after the events were polled; a reset mid-transfer with its
lost data not resent; STOP_SENDING answered with the peer's code and resent; the FIN alone, reads across the buffer's
end and consumption bounds; urgencies with round robin; each kind of stream on its own peer grant; writable and
readable events only when room or data is at the front; DATA_BLOCKED only when the connection holds data back; a
blocked peer's grant at once; 24 streams echoed both ways over 12 seeded exchanges that lose 15%, duplicate 8% and
reorder), `test_quic_connection.cpp` (streams echoed both ways over 16 seeded paths in both versions that lose 10%,
duplicate 5% and reorder, nothing allocated after construction but the streams' buffers; a 12-record ledger under
the same load), 35 source
mutations of which 34 are caught (the survivor is the recovery of a sized frame that fails to fit, unreachable by
`next_frame`'s contract; two conditions the first pass showed redundant were removed),
`crd-fuzz-net-quic-stream-set` (two ends under any application calls, deliveries, losses and injected frames:
`has_frame()` exact, every byte read the byte written) and `crd-fuzz-net-quic-connection`'s scripts now ending with
a stream carried whole.

<a id="quic-datagrams"></a>
**S41. The connection's datagrams** (4.2a, threats T09 and T11;
[quic_datagram.hpp](../../engine/foundation/net/include/crd/net/quic_datagram.hpp); 2026-11-08). `QuicDatagrams` is
the one owner of a connection's unreliable datagrams (RFC 9221 sections 3 to 5): both rings, the negotiated sizes and
the outcomes. Like S40 it knows nothing of packets.

- **Negotiation** (section 3). `QuicDatagramLimits::max_frame_bytes` is the max_datagram_frame_size this side
  advertises, counting the type, the Length and the payload; the receive ring must hold the largest payload it admits
  (one byte less, in a frame without a Length). A DATAGRAM frame when none was advertised, or one larger, is
  PROTOCOL_VIOLATION. This side sends only to a peer that advertised a size.
- **The largest payload** is fixed when the peer's parameters arrive: the largest whose frame with its Length fits
  both the peer's size and one 1-RTT packet of the path (min of this side's max_datagram_bytes and the peer's
  max_udp_payload_size) less the short header's worst case (a 20-byte connection ID, a 4-byte packet number) and the
  tag. So a peer's longer connection ID later can never strand a queued datagram. `queue()` refuses a larger payload
  at once (TooLarge), as it refuses before the parameters (NotReady), toward a peer that takes none (Unsupported) and
  into a full ring (Full): frames are never split.
- **Rings.** Both are byte rings of payloads in arrival order, each payload contiguous: one that would pass the end
  starts the next lap, and an empty ring restarts at 0, so a payload of the ring's size always fits an empty ring.
  The application reads in place (`peek`, `pop`); a full receive ring drops and counts (section 5 lets a receiver
  drop). Both come from the injected allocator at `init()`.
- **Sending.** 1-RTT packets carry the connection's own frames and CRYPTO, then datagrams, then stream data: latency
  first. Each frame carries its Length, so a packet's padding can follow it; one that does not fit the room left
  waits for the next packet. An owed ACK goes first; an ACK only carried along follows the waiting datagrams, so a
  datagram of the largest size goes even while packets carry ACKs. A DATAGRAM frame is ack-eliciting and
  congestion controlled, never resent and takes no flow-control credit. A datagram queued longer than `max_age_ns` is
  dropped unsent.
- **Outcomes** (section 5.2, optional per connection). Each sent datagram's id is a ledger record; acknowledgement
  reports Acked (the peer's transport has it), loss or discard Lost, expiry Expired, each once. A datagram counts
  against `send_count` until its report is polled, so the report ring never fills; a full ledger holds datagrams back.
- **Redundant datagrams** (multipath, [S78](#multipath)'s scheduling; 2026-11-23). `queue()` with
  `QuicDatagramSend::redundant` sends a latency-critical payload (input, voice) once on each path slot carrying data
  (`QuicDatagramPaths::copies`); `redundant_count` records, taken at `init()`, follow them from `queue()` until every
  copy settled (none configured: Unsupported). The first slot to write one sends it as any datagram; every other
  slot of `copies` sends a copy, a slot yielding its data (`copies_only`) too. The ring stays in order: a sent
  datagram leaves once nothing is owed to the slots carrying data, so per-slot cursors skip what a slot can never
  write again. Copies stop once any copy is acknowledged, at `max_age_ns`, for a slot that leaves `copies` or whose
  path's size fell below it; `queue()` gives owed copies up before it answers Full. One report per datagram: Acked
  at its first acknowledged copy, Lost once every copy sent was lost and none can go, Expired only unsent. A plain
  datagram's ticket is its id, a redundant one's its record. DATAGRAM frames carry no identifier, so the peer's
  application may receive a redundant payload once per path: it numbers its own payloads.
- **0-RTT** ([S45](#quic-early)): a client sends datagrams in 0-RTT under the max_datagram_frame_size its ticket
  remembers and closes an accepted connection whose server advertises less (section 3); a server's early data
  context names its size.

Evidence: `test_quic_datagram.cpp` (7 cases: the payload limit against every frame size to 70,000 bytes; every limit
refused and init all or nothing; both parameters bounding queue and write, a room one byte short; a received frame at
and past the size in both encodings, a full ring dropping and freed, an empty payload; a wrap that skips the tail and
16 seeded runs against a model; expiry with and without outcomes; every outcome once with send_count held until
polled), `test_quic_connection.cpp` (7 cases: datagrams both ways beside 12 echoed streams over 12 seeded paths in
both versions that lose 10%, duplicate 5% and reorder, each id arriving at most once byte-exact, each reported once,
an acknowledged one arrived, nothing allocated after construction; the largest datagrams both ways beside streams;
the largest one in the first packet beside a carried ACK and after an owed one, with a 20-byte connection ID; the
smaller of both sides' UDP payload sizes, every datagram acknowledged on a clean path; a 12-record ledger; a peer
without datagrams; frames at and past 100 bytes from a raw peer, and none advertised), 30 source mutations of which
29 are caught and one does not compile (the first pass left five: three became tests, two were redundant code now
removed), `crd-fuzz-net-quic-datagram` (a sender and a receiver against a model of every id's fate) and
`crd-fuzz-net-quic-connection`'s scripts now ending with datagrams carried and reported. Redundant datagrams
(2026-11-23): three `[multipath]` cases in `test_quic_datagram.cpp` (copies per slot, copies only while yielding,
every outcome once and the records held; order held behind an owed copy, a slot leaving, expiry, a path grown too
small, room and send_count giving way; one path, a rejected 0-RTT), the datagram fuzzer against a model of the send
ring (each datagram's sending slots, copies in flight, the ring's exact exits, every report once) and the connection
fuzzer queueing every other datagram redundant (each reported once, no copy on one path).
An outcome reports loss detection's verdict: on a path that reorders past RFC 9002's thresholds a datagram reported
Lost may still arrive.

<a id="quic-connection-ids"></a>
**S42. This side's connection IDs and stateless reset** (4.2a, threats T01, T07 and T10;
[quic_connection.hpp](../../engine/foundation/net/include/crd/net/quic_connection.hpp),
[ingress.hpp](../../engine/foundation/net/include/crd/net/ingress.hpp), crd-crypto's `QuicResetKey`; 2026-11-08).
Sources: RFC 9000 sections 5.1.1, 5.1.2, 10.3 to 10.3.3, 19.15 and 19.16.

- **Tokens.** A token is the first 16 bytes of HMAC-SHA256(static key, connection ID) (section 10.3.2's example),
  in crd-crypto beside the address validation tokens. A server that lost a connection, or another server of its
  fleet sharing the key, derives it from a packet's Destination Connection ID alone. IDs are drawn from at least 128
  random bits (`QuicRoutedIds`, 64 with an 8-byte ID), so no ID repeats under one key.
- **Issuing.** The host (`QuicConnectionIds`) routes each ID and derives its token; `QuicRoutedIds` does so over the
  loop's `ConnectionIdTable`. After confirmation the peer holds its active_connection_id_limit of this side's IDs
  (at most 8, sequence 0 counted). NEW_CONNECTION_ID frames are ledger records resent until acknowledged, a rotated
  ID's included. A server sends sequence 0's token as stateless_reset_token; a client sends none. With zero-length
  IDs nothing is issued.
- **Retiring.** A RETIRE_CONNECTION_ID for a sequence never issued, for the ID its packet was sent to, or toward
  zero-length IDs is PROTOCOL_VIOLATION. Otherwise the ID goes back to the host and `send()` issues a replacement.
  `rotate_connection_ids()` issues a full new set with Retire Prior To at its first sequence. The earlier IDs stay
  routed until the peer retires them, and no second rotation starts before then (section 5.1.2's SHOULD NOT). A
  frame's Retire Prior To never passes its own sequence. Closing hands every ID back, sequence 0 included.
- **Detecting.** The trailing 16 bytes are copied before packets open in place. When the first packet does not
  open (section 10.3.1's MUST) and the datagram has at least 21 bytes, they are compared in constant time with the
  token of every peer ID this side has sent to and not retired; none is skipped once one matches. A match drains the
  connection, from Closing too (keeping the close it sent). The host calls `stateless_reset()` for a datagram from
  the peer's address that routes nowhere. Every datagram reaches the ID length plus 22 bytes, so a peer's reset of it
  can look like a packet (section 10.3).
- **Sending.** The ingress answers a short header for no connection with a reset when it holds a key and the answer
  rate allows: one byte shorter than a trigger of 43 bytes or fewer, else a random length from 43 to 128, always
  shorter than the trigger and at least 21 bytes, so a reset loop shrinks to nothing (section 10.3.3). Its fixed bits
  are 01 and the rest is random. 0-RTT and Handshake packets for no connection are never reset: the client has no
  token yet (0-RTT goes to the server's held ring, [S46](#quic-server)). The I/O loop sends resets through the same
  answer ring as Retry, after the handler checked the datagram as its own peer's reset.
- **Cost under abuse (T10).** A retirement names an ID the peer has learnt, so a peer can force at most one HMAC, one
  random draw and one table insert per ID per round trip, bounded by its limit (at most 8). No cap on the total IDs
  issued is needed. Tokens are kept per connection, not per remote address: one path exists until NET-PATH adds more.

Evidence: `test_quic_token.cpp` (independent HMAC vectors, a shared and a fresh key, every refusal zeroing the
output), `test_ingress.cpp` (sizes over nine trigger lengths 64 times each, the spread of lengths, the token and
fixed bits, keyless, routed and rate-limited cases), `test_io_loop.cpp` (resets sent by the loop), and
`test_quic_connection.cpp` (4 cases):
- both ends at the peer's limit over 12 seeded paths that lose 20% and duplicate 10%, with the host's tokens, the
  padding and every ID handed back on close;
- two rotations, with packets routed to the new IDs and the retired token ignored;
- replacement and both refusals from a raw peer (also after an earlier retirement in the same packet), and a host
  that routes nothing (the refusal toward zero-length IDs needs a raw server and is untested);
- resets ignored when too short, for an unused ID or with a forged token, a reset at 21 bytes, from Closing, and
  from a restarted server's ingress.

Source mutations, all caught, are counted in the session note. Fuzzing: `crd-fuzz-net-ingress` holds every reset to
the size and token rules. `crd-fuzz-net-quic-connection` holds each host's table to the IDs its connection holds
after every step, rotates on a script byte, and ends confirmed runs with a forged and a real reset.

<a id="quic-retry"></a>
**S43. Retry and address validation tokens on the connection** (4.2a, threats T01, T02 and T10;
[quic_connection.hpp](../../engine/foundation/net/include/crd/net/quic_connection.hpp),
[quic_recovery.hpp](../../engine/foundation/net/include/crd/net/quic_recovery.hpp),
[ingress.hpp](../../engine/foundation/net/include/crd/net/ingress.hpp); 2026-11-08). Sources: RFC 9000 sections 7.2,
7.3, 8.1.2, 8.1.3, 17.2.5.1 to 17.2.5.3 and 19.7; RFC 9001 sections 5.2 and 5.8; RFC 9002 sections 6.2.2 and 6.3.

- **A client's Retry.** One is taken per connection attempt, only before any packet of the server opened, only to
  the ID the client sent from, only with a token, only when its Source Connection ID differs from the ID the client
  sends to, and only when its integrity tag verifies against the first Destination Connection ID. Anything else is
  dropped and counted. Taking it re-derives the Initial keys from the new ID, sends every later Initial there with
  the token, and continues the packet numbers. Recovery starts over: packets in flight leave as discarded (no
  congestion signal), timers and the probe count reset, and the Initial's CRYPTO data goes again. NET-PATH's
  congestion controller must reset at the same call (RFC 9002 section 6.3). When no probe was
  sent, the time from the first flight to the Retry becomes the initial RTT estimate (not a sample). The server's
  next Initial still sets the ID the client sends to (section 7.2). Its retry_source_connection_id must name the
  Retry's ID, and a server that names none closes the client with PROTOCOL_VIOLATION (section 7.3).
- **Tokens a client carries.** Up to kQuicMaxCarriedTokenBytes (256): this build's tokens and longer ones from
  other servers. A longer Retry token is dropped, because the client could not send it. A server Initial carrying a
  token is dropped (section 17.2.2).
- **A server's NEW_TOKEN.** The host mints the token once the connection's version is final
  (`QuicConnection::give_new_token` after `peer_parameters_known()`, from `QuicTokenKeys::mint_new_token` for
  `version()` with the client's address and the fleet clock: a token belongs to the version its connection ran,
  [S44](#quic-version-switch)). The connection sends it once the handshake is confirmed and keeps it as a ledger
  record, resent on loss and on an Application probe until it is acknowledged. A client keeps the latest token for its next connection, where the ingress takes it once (its
  replay filter) as proof of the address.
- **INVALID_TOKEN.** A Retry token that does not validate (forged, expired, another key, port or ID) is answered,
  within the answer rate, with one server Initial: sealed under the keys of the Destination Connection ID the client
  chose, sent to its Source Connection ID, holding CONNECTION_CLOSE with INVALID_TOKEN. The client then fails within
  a round trip instead of a handshake timeout (section 8.1.2's SHOULD). The close is not ack-eliciting, so it is not
  padded, and it is smaller than the 1200-byte Initial that triggers it. The packet is not opened first: Initial keys
  are public, so opening would prove nothing about the sender, and the answer rate bounds the work (one key
  derivation and one seal). With the rate spent, the Initial is dropped.

Evidence: `test_quic_recovery.cpp` (the estimate, after a probe, before anything was sent), `test_ingress.cpp` (three
invalid tokens opened as the client would, the spent rate, an answer too small), `test_io_loop.cpp` (the loop sends
the close), and `test_quic_connection.cpp`:
- seven refused Retries;
- an accepted one in both versions with a 256-byte foreign token, through to confirmation;
- a server whose parameters name no Retry;
- a Retry after the server's first packet;
- a server Initial with a token;
- behind a Retry-everything ingress over clean and seeded paths that lose 15%, duplicate 5% and jitter, the
  NEW_TOKEN reaching the client and proving its next connection once, its replay sent to Retry;
- a rotated token key ending the client with INVALID_TOKEN within a round trip.

Fuzzing: `crd-fuzz-net-ingress` opens every INVALID_TOKEN close as the client would (a new seed carries a forged
Retry token). `crd-fuzz-net-quic-connection` has a script byte (0xFD) that answers the client's first flight with a
Retry, and holds a confirmed pair to agree on it.

<a id="quic-version-switch"></a>
**S44. Compatible version negotiation on the connection** (4.2a, NET-STD's `quic.version-negotiation`, threat T01;
[quic_connection.hpp](../../engine/foundation/net/include/crd/net/quic_connection.hpp),
[quic_packet.hpp](../../engine/foundation/net/include/crd/net/quic_packet.hpp),
[tls.hpp](../../engine/foundation/crypto/include/crd/crypto/tls.hpp); 2026-11-08). Sources: RFC 9368 sections 2 to 4
and RFC 9369 sections 4, 4.1 and 5, read from the RFC Editor's text.

- **Where the server chooses.** RFC 9369 section 4.1 forbids any CRYPTO frame before the client's parameters are
  read and requires every CRYPTO frame in the negotiated version, and the server's own parameters must name that
  version. The TLS provider reads the whole ClientHello and writes EncryptedExtensions in one `provide()`, so the
  choice is made inside it: `crypto::QuicHelloAnswer`, asked once from the provider's select-certificate callback,
  which runs on the first ClientHello (the inner one under ECH, before HelloRetryRequest), before the extensions are
  parsed and before any secret exists. The connection's answer reads the client's parameters, picks the first of
  its versions that the client lists and its first flight converts to (`quic_server_select_version`), switches its
  keys and returns its parameters re-encoded with that chosen version. Parameters that do not parse or name another
  chosen version change nothing: `read_peer_parameters()` closes with TRANSPORT_PARAMETER_ERROR or
  VERSION_NEGOTIATION_ERROR after `provide()` returns, in the original version (never the provider's
  handshake_failure). A key that cannot be derived fails the handshake.
- **Keys.** `QuicPacketProtection` keeps three Initial keys: the send key and the receive keys of the running version
  and of one other. `change_version()` re-derives the send key and the running receive key and keeps the old receive
  key, so that the client's Initial packets still in the original version open on the server until the first
  Handshake packet ends every Initial key (the "MUST NOT discard" of section 4.1). Handshake and 1-RTT keys are the
  negotiated version's; 0-RTT keys stay in the original version. Both changes are refused once a Handshake key
  exists. A Retry re-derives all of them for its ID; a Retry is always in the original version.
- **How a client learns.** A client whose versions list a compatible one derives that version's server Initial key at
  start (`expect_version()`). The first server Initial in it that opens switches the connection (section 4.1's
  mechanism: the first long header in another version). A server CRYPTO frame in the original version settles the
  original first, and a CRYPTO frame in the original version after a switch closes with PROTOCOL_VIOLATION. Afterwards
  a client still opens the server's original-version Initial packets (acknowledgements sent before the switch),
  and both sides drop Handshake and 1-RTT packets of any other version. An attacker on the path can forge the switching
  Initial (Initial keys are public), but the server's authenticated chosen version then differs from the one the
  client switched to and the client closes with VERSION_NEGOTIATION_ERROR: no worse than the forged Initial close
  that is possible today.
- **Downgrade checks.** The server checks that the client's chosen version is its first flight's. The client checks
  that the server chose the version it switched to and, after a Version Negotiation packet, that it would have
  attempted the same version from the server's list plus the negotiated one. The comparison is with the attempted
  version, not the negotiated one (figure 1 of RFC 9368: attempted after Version Negotiation, then switched).
  Before this slice the two were always equal.
- **Tickets and tokens** (section 5). `QuicHandshake::set_version()` puts the version into the QUIC binding, the
  session ID context of both ends. A client offers only tickets of the version it starts in. A server rebinds in its
  answer, before the offered ticket is checked, so it resumes only a ticket of the version it runs. A ticket issued
  after a switch belongs to the negotiated version, and the client rebinds when it learns. A client holding a
  version 2 ticket starts in version 2 (section 6), and 0-RTT therefore never meets a switch. A server's NEW_TOKEN
  token is minted after the version is final (`give_new_token()`). The ingress validates a token against the
  version of the Initial carrying it.

Evidence: `test_quic_handshake.cpp` (the answer sees the client's parameters exactly, its parameters reach the
client, it is asked once across a HelloRetryRequest, an oversized answer fails, tickets resume only in their
version in both directions of a switch), `test_quic_packet.cpp` (both versions both ways, the late Initial packets,
a version neither key opens, Handshake keys of the wrong version, the discard, 0-RTT in the original version, a
Retry's other key, and a real handshake's 1-RTT key held to the key log's secret keyed apart in each version),
`test_quic_transport_parameters.cpp` (figure 1's check), and `test_quic_connection.cpp`:
- a switch both ways on a clean path and twelve seeded paths that lose 15%, duplicate 5% and jitter, where no long
  header returns to the original version once the negotiated one appears;
- no switch with a client that offers one version, a server that prefers the original or runs only it;
- two servers answering one first flight: a client settled in version 1 drops the switching server's packets,
  and a switched client closes on the other's version 1 ServerHello;
- client parameters that do not parse or name version 2 in a version 1 Initial;
- behind a Retry-everything ingress, a switch after the Retry, whose NEW_TOKEN token proves a connection that
  starts in the negotiated version and not one that starts in the original version.

Fuzzing: `crd-fuzz-net-quic-connection`'s byte 0 bit 3 makes the client offer both versions and the server prefer
the other, and a confirmed pair must run it (seeds `script-switch` and `script-switch-retry`); `crd-fuzz-net-quic-codec`
checks the client's verdict against both attempted versions.

<a id="quic-early"></a>
**S45. 0-RTT and packets held for their keys** (4.2a, threats T07 and T10;
[quic_connection.hpp](../../engine/foundation/net/include/crd/net/quic_connection.hpp),
[quic_stream_set.hpp](../../engine/foundation/net/include/crd/net/quic_stream_set.hpp),
[quic_datagram.hpp](../../engine/foundation/net/include/crd/net/quic_datagram.hpp); 2026-11-08). Sources: RFC 9000
sections 5.2.2, 7.4.1, 13.2.6 and 17.2.3, RFC 9001 sections 4.1.4, 4.6, 4.9.3 and 5.7, RFC 9002 section 6.4 and
RFC 9221 section 3, read from the RFC Editor's text. The TLS side is S17's.

- **Client.** When the handshake offers early data, the connection decodes the ticket's remembered server
  parameters and grants its streams and datagrams from them alone (never ack_delay_exponent, max_ack_delay, the
  connection IDs or the reset token), installs the 0-RTT key and sends Application data in 0-RTT packets of the
  original version until it knows its server's parameters (section 7.4.1's "only remembered" rule) or has 1-RTT keys,
  whichever comes first. A 0-RTT packet carries no ACK, CRYPTO, HANDSHAKE_DONE, NEW_TOKEN or PATH_RESPONSE frame
  (table 3), and the client has nothing to retire before its server's IDs arrive. The stream set's `set_peer_parameters()` only raises, the open streams' credit included,
  so the server's parameters replace the remembered ones without a second state.
- **Decision.** Accepted: the server's parameters must lower none of the limits the 0-RTT kept to (the seven of
  section 7.4.1 and max_datagram_frame_size), else PROTOCOL_VIOLATION (RFC 9221 section 3's error). Rejected (known
  from the server's hello or EncryptedExtensions, before any 1-RTT packet is sent): the 0-RTT keys go, recovery drops
  every outstanding Application packet without a congestion signal (`QuicRecovery::reject_early`, RFC 9002 section
  6.4), the stream set returns to `init()`'s state and the queued datagrams are reported Lost (RFC 9001 section
  4.6.2); `handshake().early_data()` tells the application, which sends again under the server's parameters.
- **Retry.** A Retry discards every packet (S43); a discarded stream frame now goes again like a lost one, so the
  0-RTT data is resent to the Retry's ID with fresh packet numbers (sections 17.2.3 and 17.2.5.3).
- **Server.** A server whose context accepts early data names its early data context: `write_quic_early_parameters`
  (a format byte and eleven fixed u64 values: the remembered limits, max_idle_timeout, max_udp_payload_size and
  disable_active_migration, no grease) followed by the application's part, so the provider refuses a ticket's
  0-RTT once any of them changed and acceptance never meets a lowered limit. It opens 0-RTT packets only after it
  accepted; once the ClientHello is read without acceptance it discards the Early level (section 4.6.2's "MUST NOT
  process"). The 0-RTT keys go three PTOs after the first 1-RTT packet (section 4.9.3). No 1-RTT packet opens before
  the handshake completes (section 5.7: the provider installs the client's 1-RTT key with its Finished).
- **Replayable bytes are marked** (T07). Each stream keeps the highest end that came in a 0-RTT packet;
  `QuicStreamRead::early_bytes` counts the bytes of a read below it (conservative: a 1-RTT copy of an early byte
  stays marked), and `QuicDatagrams::oldest_early()` marks a 0-RTT payload. The application runs on them only what
  its schema declares idempotent and checks capability tokens with `verify_early()` against `handshake()`.
- **Held packets** (section 4.1.4). A packet whose keys may still come (`QuicPacketProtection::keys_pending`: a
  server's 0-RTT before its ClientHello is complete, Handshake and the first 1-RTT keys) is copied into a ring of
  `held_packets` slots of max_datagram_bytes (default 8, at most 64, allocated at construction). After each datagram
  the ring is read until no held packet opens; one whose keys went is dropped. A full ring drops the packet (the
  peer sends it again), so a peer can make a connection hold at most the ring (T10). 0-RTT before the Initial that
  creates the connection is held by the server behind the ingress ([S46](#quic-server)).
- **Padding.** A datagram that must reach 1200 bytes is padded by its last packet, or by an earlier one that leaves
  too little room for the next (a 0-RTT packet behind a full Initial), so the floor holds whatever fits.

Evidence: `test_quic_connection.cpp` (6 cases): 0-RTT accepted in both versions with the stream read and the
datagram held at the server before its handshake completes, every byte marked, no 1-RTT packet opened early, the
datagram acknowledged, later data unmarked and the keys gone three PTOs after; twelve seeded paths losing 10%,
duplicating 5% and jittering 20 ms with every byte delivered once and packets held; rejections by a server without
early data, another application context, a lowered stream window and a version switch, each resetting the client's
streams, reporting both datagrams Lost and leaving the server without any, then the data resent unmarked; 0-RTT
before a Retry resent after it over clean and lossy paths; held 0-RTT packets read after the Initials and the server's
reversed flight completing the client's handshake with no time passing, a ring of one dropping the rest; a rejecting
server dropping what it held; and the configuration refusals. `test_quic_stream_set.cpp`, `test_quic_datagram.cpp`,
`test_quic_recovery.cpp` and `test_quic_transport_parameters.cpp` hold the raising, the reset, the marks, the Lost
reports, the recovery drop and the context and check functions. `crd-fuzz-net-quic-connection` gains a 0-RTT bit
(byte 0, bit 4: a first connection leaves a ticket and the scripted one resumes with a stream and a datagram
written before its first flight) and three seeds; its oracles hold the decision alike on both ends, the early stream
whole and marked no further than it came, and a rejection's reset.

<a id="quic-server"></a>
**S46. The server behind the ingress** (4.2a, threats T01, T02 and T10;
[quic_server.hpp](../../engine/foundation/net/include/crd/net/quic_server.hpp),
[io_loop.hpp](../../engine/foundation/net/include/crd/net/io_loop.hpp),
[ingress.hpp](../../engine/foundation/net/include/crd/net/ingress.hpp); 2026-11-08). Sources: RFC 9000 sections
5.2.2, 7.2, 8.1.3, 9, 10.2.3 and 10.3, RFC 9001 section 4.1.4, read from the RFC Editor's text.

- **The loop's handler.** `QuicServer` is the `IngressHandler` S34 names. The handler gains `on_early` (the ingress's
  new `Early` action: 0-RTT for no connection under a Destination Connection ID of at least 8 bytes, unanswered and
  uncharged) and `on_unrouted` (a short header for no connection, offered before the ingress's own stateless reset).
  The loop's answer ring became `SendQueue`, which the server reuses for its connections' datagrams: written in place,
  held while the host is Busy, a hard refusal dropping that datagram alone.
- **Admission.** A fixed pool (`connections`, raw storage for the non-movable connection) with a free list. An admitted
  Initial takes a slot: a fresh sequence 0 ID routed through the slot's `QuicRoutedIds`, the client's Destination
  Connection ID routed to the slot for the connection's life (a late copy of the first Initial reaches it and is
  dropped there instead of opening a second connection), the connection built in the Initial's version, `accept()`
  with what the ingress proved and the datagram. A full pool or a connection that refuses to start is answered with
  CONNECTION_REFUSED in the INVALID_TOKEN close's form (`Ingress::refuse`, one writer for both, within the answer
  rate). Building the connection allocates its buffers from the injected allocator; nothing else does but its
  streams' buffers as they first hold streams and grow (S40).
- **0-RTT ahead of its Initial** (section 5.2.2). A ring in arrival order of `early_datagrams` slots of `receive_bytes`,
  at most `early_per_client` per Destination Connection ID and address, each kept `early_lifetime_ns` (100 ms), the
  oldest evicted when full; the admitted connection reads its own after its Initial. After a Retry the ID is the
  Retry's, so nothing is special-cased. A peer can make the server hold at most the ring (T10).
- **Serving.** Routed datagrams are read at once, from any address, as arriving on that path: the connection
  follows its client's migration or NAT rebinding once confirmed ([S75](#migration)), and the slot's peer address
  follows the connection's path; datagrams from another address are counted. A connection that received, timed out or was
  woken is served once per turn from a binary min-heap of deadlines: timeout, the application's `on_service`, its
  NEW_TOKEN token once its version is final (minted for its address, section 8.1.3), then its datagrams until it has
  none or the queue is full and the host busy (served again within `send_retry_ns`). A Closed connection is reported,
  destroyed (its IDs leave the table) and its slot reused under a new generation, so stale handles find nothing.
- **A peer's stateless reset** (section 10.3.1). The server keeps a keyed index from a peer's address and port to the
  first of its connections; a short header for no connection from that address is checked against the IDs the
  connection used, and a match drains it unanswered.

Evidence: `test_quic_server.cpp` (7 cases): 16 clients in both versions over clean, lossy (4%, 3% duplicated, 8 ms
jitter) and busy-host paths, each echoed four streams and given a NEW_TOKEN token, no allocation while serving but
the streams' buffers (S40), and every route gone once they close; a resumed client's 0-RTT arriving 20 ms before its
Initial held and read before the handshake completes in both versions, with and without a Retry-everything ingress, the NEW_TOKEN token proving the new
port's address; a full pool's CONNECTION_REFUSED read by the client, the slot reused and the old handle stale; another
address dropped, a late first Initial opening nothing, a client's stateless reset draining its connection unanswered
and the same from another address answered by the ingress; the ring's share, eviction, size limit and expiry; every
configuration refusal and allocation refusal; and a client served over the host's loopback. `test_io_loop.cpp` and
`test_ingress.cpp` hold the two hooks and the Early action; `crd-fuzz-net-ingress` holds Early and the refusal close.

<a id="quic-client"></a>
**S47. The client's host** (4.2a, threats T01, T02 and T10;
[quic_host.hpp](../../engine/foundation/net/include/crd/net/quic_host.hpp),
[quic_client.hpp](../../engine/foundation/net/include/crd/net/quic_client.hpp),
[ingress.hpp](../../engine/foundation/net/include/crd/net/ingress.hpp); 2026-11-08). Sources: RFC 9000 sections
5.2.1, 6.2, 7.2, 8.1.3 and 10.3, RFC 9368 sections 2.1 and 4, RFC 9369 section 5, read from the RFC Editor's text.

- **One host, two sides.** What S46's server did beyond admission is now `QuicHost`, which both hosts derive: the pool
  with its free list and generations (`QuicHandle`), routing from the peer's address only, the deadline min-heap, the
  `SendQueue` drain with the busy-host retry, the peer index for stateless resets and the close. The connections'
  storage holds one cell more than the pool, the spare a connection is built in before it goes live, so a successor
  can be built while its predecessor stands. `QuicServer` keeps admission, the held 0-RTT ring and NEW_TOKEN minting.
- **A client's ingress.** `Ingress`'s second constructor runs S1 and S2 alone over the loop's table: everything whose
  Destination Connection ID routes goes to its connection, Version Negotiation and Retry among them (they carry the ID
  the client chose), which judges them; 0-RTT and long headers of versions the client does not run are dropped; it
  admits and answers nothing (`answer()` and `refuse()` write nothing). So the client runs the same `IoLoop`, batches
  and executor seam as the server.
- **A short stateless reset.** A reset can be 21 bytes, shorter than any packet the receiver would open; the loop now
  offers a short header dropped as too short to protect to `on_unrouted` as well (both hosts), never answering it,
  and a datagram under 21 bytes is never a reset. The hosts find its connection by its token (S48).
- **Connecting.** `QuicClient::connect()` takes a slot, issues a sequence 0 ID of the ingress's length (8 to 20
  bytes, so many connections to one or many servers share one socket), draws a 16-byte first Destination Connection
  ID from the provider (section 7.2) and starts the connection, optionally under another TLS context (a server name
  and pins per connection); the first flight leaves in the next turn, after the application's first `on_service`, so
  a resumed connection's 0-RTT is written there.
- **Tokens.** A NEW_TOKEN token is remembered per server address, port and the version the connection ran (RFC 9369
  section 5) in a fixed table, the oldest replaced, and carried by the next connection there once (section 8.1.3: a
  client does not reuse a token); an application may pass a token of its own (an earlier process's).
- **Version Negotiation** (RFC 9368 section 4). A connection closed by a Version Negotiation that offers a version of
  the client's preference is replaced under the same handle by one in that version, with after_version_negotiation
  set so the downgrade check runs; `on_restart` tells the application its writes are gone. One that offers nothing the
  client runs, or a second one, ends the connection.

Evidence: `test_quic_client.cpp` (8 cases): twelve connections over one socket to two servers in both versions over
clean, lossy (4%, 3% duplicated, 8 ms jitter) and busy-host paths, echoed, given tokens, served with no allocation
but the streams' buffers (S40) and closed with nothing routed; Version Negotiation followed into version 2, a second
one and one listing nothing the client runs ending it; a Retry taken and its NEW_TOKEN token proving the next connection once in both versions;
0-RTT written in the first service and accepted; the server's stateless reset honoured only from its address; another
address dropped; the pool's bounds, stale handles, a TLS context per connection, every configuration and allocation
refusal; and a client host on the host's loopback. `test_quic_server.cpp` runs unchanged on `QuicHost`;
`test_io_loop.cpp` holds the short reset; `crd-fuzz-net-ingress` runs every input through a client's ingress too.

<a id="quic-reset-index"></a>
**S48. A reset found by its token** (4.2a, threat T10;
[quic_host.hpp](../../engine/foundation/net/include/crd/net/quic_host.hpp); 2026-11-09). Source: RFC 9000 sections
10.3.1, 10.3.2 and 21.11. An index of a peer address and its first connection left a client's second connection to
one server, or a server's second connection from one address, unable to be reset, and its 22-byte IPv6 key was over
`ConnectionIdTable`'s 20 and never inserted, so no IPv6 peer's reset was found (5ca261ef). The hosts now hold one table
from a live token to its slot, the connection's `watch_reset`/`unwatch_reset` feed it through `QuicConnectionIds`: a
token is live once it is known and its ID has been sent to (the server's first token arrives after the client's first
packet to that ID), and ends with the ID's retirement or the connection's close. Capacity is
`connections * kQuicMaxPeerConnectionIds`. The table's secret SipHash key compares bytes only after a 64-bit keyed hash
matched, so the walk says nothing of a token's value; the connection then compares in constant time and the host
requires the token's connection's peer address. A token repeated across connections stays its first holder's, which
only a peer repeating its own tokens can cause. One token under two IDs of a connection is PROTOCOL_VIOLATION (section
10.3.2's MAY), so a connection never holds the same live token twice.

Evidence: `test_quic_client.cpp` (three connections to one server, the reset ending the one it names),
`test_quic_server.cpp` (an IPv6 peer with a zone, a retired token and a token from another address ending nothing),
`test_quic_connection.cpp` (exactly when the host learns and forgets a token; one token under two IDs; the first
holder's table entry).

<a id="ticket-cache"></a>
**S49. The client's ticket cache** (4.2a, threats T07 and T15;
[ticket_cache.hpp](../../engine/foundation/net/include/crd/net/ticket_cache.hpp); 2026-11-09). Sources: RFC 9846
sections 4.6.1 and C.4, RFC 9369 section 5. `TicketCache` is the store a `QuicClient` uses when its configuration names
none: fixed entries of a fixed size taken at construction, at most `per_binding` under one binding (one server name,
pin set and QUIC version, so a server flooding NewSessionTicket replaces only its own), the oldest replaced when full;
`take()` hands the newest ticket of a binding out once; no ticket stays past `max_age_ns`, at most seven days, and the
provider checks a ticket's shorter lifetime when offering it. A dropped ticket is zeroed at once and bytes handed out
on the next call. One client is one correlation domain (T15): a client meant to be unlinkable keeps a store and a socket
of its own. `QuicClientConfig::tickets.entries = 0` keeps none, and a store in `connection.tickets` replaces it.

Evidence: `test_ticket_cache.cpp` (every refusal, order and single use, both bounds, the size at its edge, the age to
the nanosecond, and each way a ticket leaves memory read back from a retaining allocator), `test_quic_client.cpp` (a
resumed connection's 0-RTT from the client's own cache in both versions, a cache turned off, a caller's store, expiry
within a turn), and `crd-fuzz-net-ticket-cache` (keeps, takes and clock steps against a model of the contract).

<a id="quic-interop"></a>
**S50. Interoperability with a real QUIC stack** (4.2a; [quic_interop.py](../../tests/foundation/net/interop/quic_interop.py);
2026-11-09). `crd-quic-peer` (crd-net's server and client over real UDP on the loopback) meets `crd-ngtcp2-quic-peer`, a
program over the pinned ngtcp2 1.26.0 and OpenSSL 4.0.3 (`SSL_set_quic_tls_cbs`), each in its own process, both ways round,
with one application: a client opens bidirectional streams and writes a pattern and a FIN, a server writes back as many
bytes of another pattern as it read and then its FIN, every byte checked by both ends, and each end reports the version,
streams, bytes, close and what OpenSSL negotiated, which the driver holds against the other's. ngtcp2's own example
programs are not used: they speak HTTP/3 and hq-interop only through wolfSSL. Key updates are soft: `key_update_interval`
starts an update (at three quarters of it) as soon as RFC 9001 section 6 allows one, and a peer slow to acknowledge
the phase holds it back while the key seals on; only the AEAD's limit, or `limit_sealed_packets`, refuses. Before this
a 64-packet interval closed a connection with AEAD_LIMIT_REACHED as soon as more than a quarter of the interval sat
in flight, which only a real peer's flights showed.

Evidence: `crd-net-quic-interop-ngtcp2` (102 cases on `linux-gcc-public-checks`, about 105 s): each way, QUIC v1 and v2 with
either end closing and the code the other end read; the three hybrid groups and X25519; the three AEADs; 8 MiB on one
stream past every window; 48 streams through a limit of 8 at once; compatible version negotiation to v2 (RFC 9368);
a Retry from each server with the Retry packets counted off the wire; key updates each end starts, counted by ngtcp2;
and three seeded relays (5% loss, 3% duplication, delay and jitter that reorders). An ngtcp2 server drops a first flight
it receives out of order (`NGTCP2_ERR_RETRY`), and the peer takes the client's next Initial. Datagrams (RFC 9221): 256
of 1000 bytes alone and beside streams, frames filling a 600-byte limit exactly and one byte more refused by each
sender, over two seeded relays. Resumption, 0-RTT accepted and 0-RTT refused by the server on a second connection in the
same process. Version Negotiation to the one version a server runs, counted off the wire. A stateless reset from a
server killed in mid-transfer and restarted on its port with the same key: both programs derive their tokens from a
fixed key, so the second process answers for the first one's connections. NET.4 adds the interop runner and the other
peers.

msquic (NET-PATH; [msquic_interop.py](../../tests/foundation/net/interop/msquic_interop.py); 2026-11-23) runs the same
echo: `crd-msquic-quic-peer` over the pinned msquic 2.6.4 with its TLS on the same OpenSSL 4.0.3 (`QUIC_TLS_LIB`
openssl), the server's credential the seed's Ed25519 key as PKCS #12 and the client's pin read from the certificate
msquic hands it. `crd-net-quic-interop-msquic` (10 cases): each way, v1 and v2, 16 one-byte streams, 4 MiB on one
stream, and a seeded relay with 2% loss, 1% duplication and reordering jitter. The transport budget board
([quic_board.py](../../tests/foundation/net/interop/quic_board.py); 2026-11-23) runs each implementation against
itself, settings checked where both ends report them: `crd-quic-board` and `crd-msquic-quic-board` (`msquic_common.h` holds what both
msquic programs set up), handshakes and bytes per CPU-second of both ends as the slope between two sizes, crd-net with
and without segmentation and coalescing; `crd-net-quic-board-check` runs its short round. Each end also reports
its datagrams and the messages that carried them each way (msquic's from its global performance counters), which the
board gives per MiB: datagrams per segmented train, ACKs per MiB and data datagrams per ACK, the kernel's share of a
byte's cost. Each board connection ends
with one empty exchange, so both ends finish the handshake before the close (a client closing as its handshake
completes closes its server in the Handshake space, which then drains three PTOs at the initial RTT, 3.07 s). First
board: [2026-11-23](../bench/2026-11-23-net-path-quic-board.md); with stream buffers grown on demand:
[2026-11-24](../bench/2026-11-24-net-path-stream-buffers.md); with a send quantum as the window controllers' burst:
[2026-11-24](../bench/2026-11-24-net-path-send-quantum.md).

<a id="admission"></a>
## Bounded admission

"No processing before authentication" is not achievable: initial transport messages must be parsed before identity
exists (G11). The contract is that every stage's cost is bounded and that expensive work waits for the stage that
justifies it. Stages run in order; a datagram that fails a stage is dropped and counted, with no response unless the
stage names one.

| Stage | Check | Bound |
|---|---|---|
| S0 Receive | Batched receive into preallocated buffers | Fixed batch size per loop iteration; no allocation |
| S1 Sanity | Length within [minimum, path MTU], header form, version field | Constant time; an unsupported version gets a version negotiation answer only to a datagram of at least 1200 bytes |
| S2 Route | Connection ID lookup in a fixed table keyed by a secret PRF | Constant expected time under adversarial IDs (T10) |
| S3 Admit | New connections: per-prefix and global handshake buckets (/64 for IPv6, /32 or a configured prefix for IPv4); Retry with an address-validation token when over threshold | No per-source state before validation; responses at most three times the bytes received |
| S4 Protect | Header protection, AEAD open, packet-number replay window | At most one AEAD open per datagram; no signature verification for an unvalidated address under load |
| S5 Authenticate | Handshake completion binds the principal; capability tokens verified (cached by token hash), expiry and revocation generation checked | Pending handshake state capped per server and per prefix |
| S6 Quota | Per-principal streams, datagrams, bytes, reassembly, decompression ratio and output size, pending messages | A message's declared length is checked against its schema maximum and the quota before any buffer is reserved |
| S7 Decode and authorise | Generated zero-copy decoder with depth and count limits; the capability must cover object, operation and budget before execution | Decode cost linear in the bytes admitted; nothing executes on an unauthorised message |

Overload sheds in a fixed order: new handshakes (Retry, then refusal) before established sessions, and lower channel
priority classes before higher ones; legitimate-client latency under attack is a published NET.4 measurement. The
numbers behind each bound (handshake state size, bucket rates, pool sizes) are configuration with measured defaults
set and published by NET.4; this design fixes the stages, their order and what each may spend.

<a id="stream-sockets"></a>
**S51. Byte-stream sockets** (4.2a, threats T01 and T10; [stream_socket.hpp](../../engine/foundation/net/include/crd/net/stream_socket.hpp);
2026-11-09). `StreamSocket` is the seam for byte streams, as `DatagramSocket` is for datagrams: `read`, `write`, `shutdown_send` and
one blocking `wait`, into caller-owned storage, with Busy as back-pressure and a read's `ended` as the peer's clean end. `TcpSocket`
and `TcpListener` implement it on the host: non-blocking and not inherited, `TCP_NODELAY` (the transport assembles its own
records), no `SIGPIPE`, a non-blocking `connect` finished by `connected()`, and `abort()` (linger zero) for peers the transport
gives up on. A listener holds its port exclusively on Windows and takes `SO_REUSEADDR` elsewhere, so a restarted server gets its
port back from `TIME_WAIT` while a live listener still refuses a second. The host calls live once, in
[native_socket.hpp](../../engine/foundation/net/src/native_socket.hpp), which UDP and TCP share.

<a id="qmux"></a>
**S52. QMux: the TCP and TLS path** (4.2a, threats T01, T02, T06 and T10; [qmux.hpp](../../engine/foundation/net/include/crd/net/qmux.hpp);
`quic.qmux`, draft-ietf-quic-qmux-02; 2026-11-09). "One session model over every path" made literal: the same `QuicStreamSet` and
`QuicDatagrams` as on QUIC, carried as QUIC version 1 frames in QMux records inside TLS 1.3. No second stream or flow-control
implementation exists. `QmuxConnection` is sans-I/O (`receive`, `take`), so NET-SIM's virtual streams and a test's pipe drive it alike.

- **Records.** A Size and whole frames, at most 16382 bytes either way. This side never advertises more: a larger record buys nothing
  over 16 KiB TLS records, and a fixed buffer per direction bounds the connection. A Size arriving in pieces waits; over 16382 is
  FRAME_ENCODING_ERROR; **zero is PROTOCOL_VIOLATION** (the draft is silent: section 3.2's Frames holds frames, and RFC 9000 section
  12.4 refuses a packet of none). A frame cut by its record is FRAME_ENCODING_ERROR.
- **Parameters.** `QX_TRANSPORT_PARAMETERS` goes first the moment TLS can carry it, and a peer's must be the first frame it sends and
  only once (else PROTOCOL_VIOLATION). Only section 5's set is written, so no greasing here; a QUIC parameter about IDs, paths or
  ACKs is TRANSPORT_PARAMETER_ERROR, one sent twice too, one from another document is ignored.
- **Frames.** Section 4.2's list, and DATAGRAM when negotiated; anything else is FRAME_ENCODING_ERROR. Streams set `in_order`: a STREAM
  frame must continue its stream exactly, so repeats (which the draft does not name) are refused too. Frames are acknowledged as TLS
  takes them (section 4.1): `kQuicStreamFinished` and `QuicDatagramOutcome::Acked` mean handed to the transport. Datagrams are bounded
  by the record as well as the peer's limit.
- **Reads never wait for the application** (section 6): every byte is read and parsed; streams are bounded by flow control, late datagrams
  drop. Sending stops at one record's room in TLS's bound, so a peer that stops reading holds at most that much here.
- **Time.** The idle timeout is the smaller offered. It restarts on a whole record received and when **the last byte is handed to the
  transport**, so a peer that stops reading times out. It ends the connection with close_notify, no frame (section 7.1). `QX_PING` keeps
  intermediaries awake; one goes at the start and every `keepalive_ns`; requests increase strictly and the latest answer gives
  the RTT that tunes windows. No idle timer needs a PTO: TCP retransmits.
- **Close.** CONNECTION_CLOSE, close_notify, then the transport's `shutdown_send`; then the peer's end or `close_wait_ns`. TLS is shut
  by then, so bytes still arriving are discarded unread and only the transport's end is awaited. A transport end without close_notify
  is Truncated, a reset Reset, a fatal alert TlsFailed: none is a clean close.
- **Padding** to `padding_block` is PADDING frames in the record (NET.3's `padded_size()`).
- **Resumption.** TLS tickets through `TlsTicketStore`, under the stream's binding, never a QUIC version's: a QUIC ticket carries QUIC's
  remembered parameters and resumes only QUIC, so the first fallback connection is a full handshake and later ones resume.
- **ALPN** is required (section 3.1); each application protocol's QMux identifier differs from its QUIC one (its register entry names it).

Evidence: `test_qmux.cpp` (every refusal above through a real TLS peer, flow control both ways past every window, byte-at-a-time and
seeded-stall paths, timers to the nanosecond, the close paths, a run over real TCP), `test_stream_socket.cpp`, `crd-fuzz-net-qmux`
(records, cuts, time and closes against a real TLS peer), held to source mutations ([session](../sessions/2026-11-09-4-2a-qmux.md)).
0-RTT is [S54](#qmux-early). **Interop** (2026-11-09): `qmux_interop.py` runs `crd-qmux-peer` (QmuxHost over real TCP) against
`crd-qmux-crate-peer`, the pinned `qmux` crate 0.6.6 over rustls and aws-lc-rs, both ways round: closes with code and reason, the groups and AEADs,
transfers past every window, MAX_STREAMS turning over, unidirectional streams, RESET_STREAM and STOP_SENDING, datagrams at and over the limit, resumption, QX_PING and the RTT,
a relay cutting the bytes into pieces of 1 to 7, a silent path and a refused ALPN. The crate reads QMux only after the handshake, so 0-RTT is proven against crd-net's own peers
and fuzzing. Application protocols here take the identifier `qmux-02.<name>`, the crate's convention, which section 8.1 allows and does not define.

<a id="stream-host"></a>
**S53. The stream path's host** (4.2a, threats T01 and T11; [stream_poller.hpp](../../engine/foundation/net/include/crd/net/stream_poller.hpp),
[qmux_host.hpp](../../engine/foundation/net/include/crd/net/qmux_host.hpp); 2026-11-09). QMux connections behind one thread, the counterpart of
`QuicHost`: `QuicHandle` generations, one `DeadlineHeap` shared with `QuicHost`, and the same executor split (`poll()` is one bounded turn, `run()`
waits).

- **Seam.** `StreamSocket` is one connection; `StreamPoller` is the set: accept and connect into numbered slots, interest, close, and a `wait` of
  level-triggered reports. `TcpPoller` is the host's TCP, and its set is the host's ready queue where there is one (`queued()`): epoll on Linux,
  kqueue on macOS, and on Windows build 20348 and later socket notifications on a completion port (`ProcessSocketNotifications`, resolved at run time; each
  socket's registration level-triggered and persistent, so it is queued again at each take while it stays ready, paused by disabling it and
  keyed by token and a generation a close moves on). A wait there takes what is queued without waiting, sleeps in the port's own wait until 16 ms
  (one default timer tick) before its time, and after that on the port beside the thread's high-resolution timer; the port is checked as waitable
  when it is made, which Windows does not document, and a port that fails keeps the poll set. A borrowed listener's registration is removed, and
  its removal taken, before the port closes. Before build 20348 the port holds AFD's poll instead (`IOCTL_AFD_POLL` on the set's own
  `\Device\Afd` handle through ntdll's calls resolved at run time: the request `WSAPoll` itself makes, made one socket at a time as libuv, mio
  and wepoll make it). Each token has at most one poll pending, naming its socket's base provider handle; it is one-shot and is made again at
  the next wait, after the host took what it reported, so readiness stays level-triggered without a report the host already drained. A close,
  or an interest the pending poll does not cover, cancels it, and a slot's next socket gets its poll once the old one is taken; every pending
  poll is cancelled and taken back before the set frees them (the driver writes the reply before it queues the completion). Windows documents
  neither the device nor the request, so a port or device the host refuses keeps the poll set (a socket with no base provider handle is
  refused at its accept or connect, as a refused registration is); `CRD_NET_STREAM_QUEUE=afd` chooses AFD's poll where notifications
  exist, and its CTest arm runs every stream case on it. A Windows host that refuses both, and `CRD_NET_STREAM_QUEUE=0`, keep
  a dense `WSAPoll` set, O(live connections) per wait. A paused slot (no interests) reports nothing, its error or end included,
  until it resumes: it leaves epoll's set (which reports an error or hang-up whatever a registration asks, so it would end every
  wait at once) and kqueue disables its filters (2026-12-06). The peer's end is told to a slot that reads, as readable, and an
  error to every interest: a slot waiting for room alone sleeps through the end ([S87](#turn-host) decision 9, 2026-12-15). A wait ends within the host timer's precision of its time on Linux (the epoll
  descriptor in `ppoll`), macOS (the kqueue's uncoalesced timer) and Windows. A Windows poll set's wait sleeps in `WSAPoll` itself, one look, until a timer tick before its time; for
  the rest every watched socket's network events set one event (`WSAEventSelect`), the wait sleeps on it beside the thread's high-resolution
  timer, and readiness is a `WSAPoll` look without a wait. The event is set once per network event until the call that takes it (`recv`, a
  `send` refused for room, `accept`), so it is auto-reset and taken before the look, and a wake that finds nothing waits for the time left;
  `TcpSocket::write` retries a short send until the host refuses, which is what arms `FD_WRITE`. The tail looks before it sleeps only when the
  event is set or a look is owed: each socket notes what a look saw ready and each interest it gains (`WSAEventSelect` itself sets the event for
  a socket new to the set with bytes or room), the call that takes the readiness clears the note, and a failed look owes the next. On this PC (2026-12-03, win-release, two runs) a woken turn
  costs 7.4 to 15.9 thousand cycles from 1 to 1,024 idle connections with notifications and 9.6 to 20.5 thousand with AFD's poll, against
  12.9 thousand to 1.38 million for one sleeping `WSAPoll`; a ready turn 1.8 to 3.3 thousand and 6.2 to 13.0 thousand (the poll made again)
  against 12.2 thousand to 1.48 million. The poll set's long wait costs one sleeping `WSAPoll`; a wait under a tick that follows another looks once (2026-12-05: 28.0 to 38.2 thousand
  cycles at 1 idle connection and 2.30 to 2.36 million at 1,024, against a sleeping `WSAPoll`'s 23.9 to 29.8 thousand and 2.29 to 2.43 million),
  and the first after a sleeping `WSAPoll` looks twice, as that sleep leaves the event set. One socket's own wait
  (`TcpSocket::wait`, `TcpListener::wait_readable`) on Windows makes the same AFD poll on the thread's own `\Device\Afd`
  handle with the thread's event and sleeps on it beside the high-resolution timer (a timeout cancels the poll and takes
  it back); it registers nothing, so a set watching that socket keeps its own, and a look, a host that refuses the
  device and `CRD_NET_STREAM_QUEUE=0` wait in `WSAPoll` (2026-12-06: a 300 us wait's 16th shortest of 64 at 0.66 to 0.77 ms beside the host
  timer's 0.57 to 0.67, where `WSAPoll` took 1.03 ms and the listener 1.28 to 1.37). macOS has no `ppoll`, its
  `poll` counts whole milliseconds and the host coalesces the timeouts of `poll`, `select` and `kevent`: every timed wait
  there (one socket's, a datagram set's) looks with `poll` first, then sleeps on a kqueue of the wait's own holding
  the entries' read and write filters beside a timer of the time left that the host does not coalesce (`EVFILT_TIMER`,
  `NOTE_NSECONDS | NOTE_CRITICAL`), and looks again, so readiness stays `poll`'s (an entry with no events registers no
  filter, as macOS's `poll` registers none and so never reports its hang-up); a descriptor the kqueue refuses ends the
  sleep for that look to report, and a host that refuses the kqueue or its timer waits in `poll` (2026-12-06; the macOS
  runner lane builds crd-net and its tests from then, and its fine-wait cases are the proof). The stream host's set on
  macOS is a kqueue of its own (2026-12-06): each socket's read and write filters, level-triggered and carrying the
  token, added and enabled as an interest is gained (which re-reads the socket) and disabled as it is lost (which takes
  back what it queued); a wait looks without waiting, and with nothing queued sleeps beside the same uncoalesced timer
  in that kqueue. A socket's wake leaves the timer there, so the next wait deletes it in its look, and a host that refuses
  the timer sleeps on `kevent`'s own timeout. An error the socket holds (`EV_EOF` with an error) reports every interest. NET-SIM's virtual streams and a test's pipes stand in its place; the host's header
  includes no OS header and reads time only through `TransportClock`.
- **Level, not edge.** A turn takes one read of at most 64 KiB and `write_bytes_per_turn` per connection and `accepts_per_turn` connections; what is
  left is simply reported again. `kStreamWritable` is asked for only while a write is blocked, so ordinary turns make no `epoll_ctl`. A full report
  list starves nobody (the kernel's ready list rotates, kqueue requeuing a level-triggered filter at its tail; a poll set rotates its start).
- **Waited on by another loop** (NET-REACH, 2026-12-15). `StreamPoller::wait_handle()` is a handle another wait takes beside its own sockets
  (an I/O loop's, through `MultiplexHandler::wait_handles`), ready once a `wait(out, 0)` would report, what was left for later included, and
  never for what was taken: epoll's or kqueue's descriptor (a kqueue timer an earlier `wait()` left is taken out first), on Windows the
  completion port, which a wait on it leaves queued (AFD's polls made first), or the poll set's auto-reset event, taken and set again only when
  a look made then saw what a wait reports (a new socket's room sets it unasked). `woken()` has the next `wait()` look. A connection leaves from
  the host address `connect()` names (an ICE base), its port chosen at the connect (Linux's `IP_BIND_ADDRESS_NO_PORT`, Windows'
  `SO_REUSE_UNICASTPORT`), so a bound address keeps the whole 4-tuple space.
- **Writes.** `QmuxConnection::outgoing` shows TLS's output in place; `take` removes what the socket accepted. A partial write needs no staging
  buffer per connection, so a connection's memory stays what S52 states.
- **Admission.** An accepted connection is charged to the `HandshakeBuckets` QUIC shares as a *validated* address (TCP's handshake proved it). Over the
  rate, or with every slot in use, it is reset at once, from one spare slot of the poller. A shortage of descriptors pauses the listener for
  `accept_retry_ns`, not spinning on a listener that stays readable.
- **Connect.** The TLS session starts with `connect()`, so `handshake_timeout_ns` bounds the TCP connection too; nothing is written before it stands.
  A failed connect is reported through `on_closed` with the `SocketError` (Refused, TimedOut).
- **Close.** A write that finds the peer gone first reads what the socket still holds (at most kReadsAfterFailure reads, bounded by the host's receive buffer), so a peer that reset behind its last bytes and its close is reported by them. A Closed connection's bytes are tried once. It then ends with a FIN if everything went out (close_notify must reach the peer, also after
  an idle timeout or a TLS failure), and a reset if bytes could not be sent, the handshake timed out (a silent peer earns no TIME_WAIT) or the
  transport had already failed.

A connection that ended on what it read or its timer is served once more, Closed, so the application reads what arrived before the end; the first interop run showed it was
lost (the peer's last stream bytes and its CONNECTION_CLOSE in one read). QUIC has no such gap: a peer's close leaves a connection Draining, which is still served.

Evidence: `test_qmux_host.cpp` (over pipes under a test clock: both directions past every window, the pool and rate refusals, every close path,
back-pressure at 512-byte sockets with no busy turn, accept pauses, each share of a turn, deadlines bounding the wait, allocation refusal at every step,
no allocation in an established turn but the streams' buffers (S40); over real TCP: 8 clients with 16 KiB socket buffers, a refused port), `test_stream_poller.cpp` (epoll and `WSAPoll`
on the loopback), `crd-fuzz-net-qmux-host` (any order of connects, resets, cuts, stalls, raw bytes, time, closes, stale handles and accept failures: every
connection closed once, counts consistent, all memory back), held to source mutations ([session](../sessions/2026-11-09-4-2a-stream-host.md)).

<a id="qmux-early"></a>
**S54. QMux 0-RTT** (4.2a, threats T07 and T10; [qmux.hpp](../../engine/foundation/net/include/crd/net/qmux.hpp); draft-ietf-quic-qmux-02 sections 4.2,
5.1 and 8.2, RFC 9000 section 7.4.1, RFC 9846 section 2.3; 2026-11-09). The draft defers to QUIC for what 0-RTT keeps to and says nothing of a refusal, so S45's rules
carry over, on TLS early data in place of 0-RTT packets.

- **What a ticket remembers.** QUIC reads its server's parameters from the handshake; here they are a frame, which may arrive before or after a NewSessionTicket. So
  the ticket record's `parameters` field (S9) also serves a records session: after `hold_tickets()` the newest ticket waits, by the provider's own reference, until
  `remember_parameters()` hands over the frame's body. A ticket whose parameters never came goes with the session; no copy of it exists meanwhile.
- **Client.** A ticket that allows early data and whose parameters parse grants streams and datagrams from them alone (`set_peer_parameters` only raises, as in S45). Its
  own QX_TRANSPORT_PARAMETERS goes first, as early data (section 5's rule stands in 0-RTT). A ticket allowance too small for that frame sends nothing early; a frame the allowance
  cannot hold waits for the handshake, and no further record is built early, so a client never spins on a full allowance. `early_data_room()` bounds every record.
- **Delivered means accepted.** S52 acknowledges a frame as TLS takes it, which early data must not: the bytes are gone if the server refuses them. Frames sent early are
  left unacknowledged and `QuicStreamSet::on_all_acked()` runs when the server accepts, so no per-frame record is kept (a tiny-frame flight would need thousands); datagram
  outcomes are held in their ring (`hold_outcomes`) and released, or turned to Lost.
- **Refused.** As S45: streams back to `init()`'s state, queued datagrams Lost, the transport parameters owed again as the first frame, and `handshake().early_data()` tells the
  application to send again. Accepted but lowered limits are PROTOCOL_VIOLATION.
- **Server.** The early data context is `write_quic_early_parameters` (one encoding with S45) and the application's part, so a limit that changed refuses a ticket's 0-RTT.
  It goes Established at the client's first flight and reads early bytes through `read_early()`; a record with any early byte in it is marked whole (a client may cut one at
  the end of its 0-RTT). `handshake_timeout_ns` still bounds the client's Finished.
- **0.5-RTT.** A server may answer before the client's Finished (`TlsSession::send_half_rtt`, RFC 9846 section 2.3). Without it an early request would be answered a full round
  trip later than QUIC answers it (T07 is unchanged: the marks say which requests are replayable). A close at 0.5-RTT is a CONNECTION_CLOSE and a FIN: TLS has no close_notify
  before its handshake ends.

Evidence: `test_qmux.cpp` `[qmux-early]` (accepted with every cut of the flights, refused three ways and all their combinations, a replayed flight, lowered and raised limits through a real TLS peer, a too-small allowance,
parameters that no longer parse, a ticket with none, a record cut by the end of early data, the first-frame rule, the handshake timer, a close at 0.5-RTT, no allocation but the streams' buffers),
`test_tls_early.cpp` (the ticket either side of the parameters, `send_half_rtt` in every state), `test_qmux_host.cpp` (over a host), `crd-fuzz-net-qmux-early` (either side
under test against a real TLS peer: hostile early data, hostile answers at 0.5-RTT, refusals), held to source mutations ([session](../sessions/2026-11-09-4-2a-qmux-early.md)).

<a id="raw-path"></a>
**S55. The raw UDP path** (4.2a, threats T01, T02, T06, T07, T10 and T15; [quic_connection.hpp](../../engine/foundation/net/include/crd/net/quic_connection.hpp),
[quic.hpp](../../engine/foundation/crypto/include/crd/crypto/quic.hpp); ADR-0035, decision D4; 2026-11-09). The path for LAN peers and headless processes. It carries what QUIC carries without
what a stranger's connection needs: no certificate, no asymmetric operation per connection and no Initial or Handshake packet, because the two ends already share a session.

- **What it is not.** A second transport. Its packets are QUIC 1-RTT short headers, its frames, stream sets, datagrams, acknowledgements, recovery, key updates, padding, IDs and close are the
  connection's own, so `QuicConnection` starts keyed (`open_keyed`) and has one code path after that. Retransmission has one owner, and NET-PATH's congestion control and pacing, NET-SIM's clock and NET-DEBUG's conditioning reach it unchanged.
  ADR-0035's "keeps its own" reliability means this path leans on nothing beneath it, as QUIC does; it never meant a second loss detector.
- **The same session keys** (D4). A 32-byte session secret, for this connection alone: the session's TLS exporter under a label and context of its session type (D3), so hybrid key exchange and the handshake's
  authentication carry over, or a launcher's fresh random bytes where no session exists yet (a cluster of bots). HKDF-Extract under the path's own salt, then HKDF-Expand-Label for each side's traffic
  secret, in the session AEAD's hash; RFC 9001's schedule runs from there in the connection's QUIC version. Holding the secret is the authentication; there is no plaintext mode in any build. A second connection on one secret
  would repeat nonces, so `open_keyed` zeroes its caller's copy whatever it answers; the policy generation refuses an AEAD here as it does in a handshake (S20).
- **Routing.** Each end's sequence 0 ID comes from the secret (8 to 20 bytes, each end its ingress's length), and is routed by the `ConnectionIdTable` like any other, so the path shares its socket, loop and host with QUIC and needs no demultiplexing of its own.
  Fresh IDs, Retire Prior To and stateless resets are the ordinary ones.
- **The hello** (NET-STD). A two-byte length and the QUIC transport parameters, in CRYPTO frames of 1-RTT packets, resent by the same recovery: the extension negotiation with its ignore-unknown rule and grease, and `version_information`.
  A client's goes in its first packet, and streams and datagrams follow one round trip later, once the peer's limits are known. Reading stops at the hello: more CRYPTO data, or a length past 4096, closes the connection.
  Both ends are configured for one QUIC version; a mismatch opens nothing, since the versions' key labels differ.
- **The address.** A client knows its server. A server opens with its client's address or with none, and then takes the address of the first packet that opens: nothing else can bind it, since a stranger cannot seal one. It sends nothing before
  that, and at most three times what it received until the client acknowledges one of its packets; an on-path attacker replaying the first packet from a spoofed source gets that 3x and a path that goes nowhere, no more than it could cause on QUIC. Replays die in the packet number window (T07).
- **Limits.** Key usage limits and updates (T06), `padded_size()` padding (T15), the idle timeout and the fixed allocation are QuicConnection's, unchanged.
- **Not here.** The `crd-net-raw` session adapter of ADR-0035's Layer 4 belongs to 4.2d, and sits on this.

Evidence: `test_quic_keyed.cpp` `[raw-path]` (three AEADs, both versions, 8 and 20-byte IDs, streams past every window and datagrams both ways, six hostile seeds, a real TLS session's exporter, every refusal, another secret, each byte flipped, a replay, an Initial,
the 3x limit, the hello split, reordered, resent, too long, followed by more, unreadable and naming the wrong ID, key updates, padding, close and idle), `test_quic_client.cpp` (hosts sharing a socket with TLS connections over hostile paths and over real UDP, a binding only an
opened packet makes, refusals that leave the route and slot free), `test_quic.cpp` (fixed answers for the derivation), `crd-fuzz-net-quic-connection` modes for the path, held to source mutations ([session](../sessions/2026-11-09-4-2a-raw-path.md)).

<a id="qpack"></a>
**S56. QPACK and the field coding** (4.2a, threats T09 and T11; [qpack.hpp](../../engine/foundation/net/include/crd/net/qpack.hpp), [http_fields.hpp](../../engine/foundation/net/include/crd/net/http_fields.hpp)). RFC 9204's field compression for HTTP/3, on the integers and strings RFC 7541 defines and that [HPACK](#hpack) uses: one owner of Huffman coding and prefix integers.

- **Coding.** A prefix integer is read to 2^62 - 1 in ten continuation bytes at most. A string takes its Huffman form only when strictly shorter. The canonical code is built at compile time from the 257 lengths, a 9-bit table covering the common symbols and the first-code comparison the rest. RFC 7541 section 5.2's refusals hold: padding longer than seven bits, not all ones, or an EOS.
- **Table.** One ring of bytes and one of entries, of the size SETTINGS allowed, taken at `init()`. Evicting moves only the head, so an insert or Duplicate that names the entry it evicts copies from bytes still there; the ascending copy can only approach unread bytes from behind them and never overruns them. Each side's table has the same shape (`HttpFieldTable`, shared with HPACK).
- **Decoder.** Instructions arrive split anywhere; an incomplete one waits in a buffer of four times the capacity, the most a conformant instruction can code. A name reference that cannot resolve is refused when read, not after its value arrives. A section ahead of the table blocks, up to the number promised (one more is section 2.2.1's connection error); the caller keeps the bytes. Every reference is checked against the Required Insert Count and liveness. A section larger than the caller's storage is still read to its end and acknowledged, so the dynamic table stays in step, and returns `TooLarge`. The decoder stream's queue is bounded: a peer withholding its credit ends in `H3_EXCESSIVE_LOAD`.
- **Encoder.** A section may reference an entry the peer acknowledged, or an unacknowledged one only within the peer's blocked streams. A field is inserted the second time it is seen (64 hashes), so one-off values cost the stream nothing; an entry goes only once its insertion is acknowledged and no outstanding section references it (section 2.1.1). A field still in use that is in the oldest quarter of the table is duplicated, which costs a byte or two where falling out would cost the literal again.
- **Sensitive fields.** `authorization`, `proxy-authorization`, `cookie`, `set-cookie` and anything marked `never_index` are never indexed, however they were offered, and carry the N bit: no attacker-driven request can measure them through the shared table (RFC 9204 section 7.1).
- **Not here.** HTTP semantics (pseudo-fields, name validity, field-section size SETTINGS, 0-RTT's remembered settings) are the HTTP/3 layer's.

Evidence: `test_http_fields.cpp` and `test_qpack.cpp` `[qpack]` (RFC 7541's integers and strings and RFC 9204 appendix B byte for byte with its table sizes, every form and instruction with its refusals, the wrap, blocked streams, eviction from under an insert and a duplicate, a section past its storage, every encoder path, random traffic through a real decoder); `crd-fuzz-net-qpack` (a table written apart predicting every instruction and field); `crd-net-qpack-interop-qifs` (the qifs corpus: every section from every encoder decoded, and the sizes); the [board](../bench/2026-11-09-4-2a-qpack-compression.md); held to source mutations ([session](../sessions/2026-11-09-4-2a-qpack.md)).

<a id="http3"></a>
**S57. HTTP/3** (4.2a, threats T09, T10 and T11; [http3.hpp](../../engine/foundation/net/include/crd/net/http3.hpp), [http_message.hpp](../../engine/foundation/net/include/crd/net/http_message.hpp); RFC 9114, RFC 9220, RFC 9297 section 2). An HTTP/3 connection over a QUIC connection's stream set and datagrams: sans-I/O, one thread, everything from the injected allocator at `init()`.

- **One port, two applications.** `QuicConnection::handshake().application_protocol()` names what the connection is: `h3` goes to an `Http3Connection`, Cerid's own protocols to the session layer. Browsers and native clients share the socket, ingress and hosts.
- **Streams.** Each side opens its control and two QPACK streams at `start()` and sends SETTINGS without waiting (section 7.2.4.2). The peer's are found by type; a second of a type is H3_STREAM_CREATION_ERROR, one closing or asked to stop is H3_CLOSED_CRITICAL_STREAM, and an unknown type is stopped and read no further. Per-stream state sits beside the QUIC slot of the same index (`QuicStreamSet::slot_of`), so there is one lookup and no second table.
- **No frame is held twice.** Frames are parsed where they lie in the QUIC receive buffer. DATA reaches the application through `peek_body()` without a copy, at most one frame at a time, and a frame length up to 2^62 costs a counter. A HEADERS frame stays unconsumed until QPACK decodes it (`QuicStreamSet::copy_readable` gathers the bytes across the ring's wrap), which is also where a blocked section waits, so blocking costs no storage beyond the buffer the stream already has. `init()` refuses a stream window that cannot hold a section with its frame header. A control frame is held the same way and read once whole.
- **Hostile lengths.** A HEADERS frame over the section limit is refused on its length before any of it is read: `QpackDecoder::cancel` tells the peer, and a request the application never saw is answered 431 from here. A section that decodes too large is acknowledged, so the table stays in step, and answered the same. The limit itself is sent as SETTINGS_MAX_FIELD_SECTION_SIZE, the field array holds the most fields that limit admits, and one decoded section per connection lives in a scratch that the next `poll()` reuses.
- **Messages.** [http_message.hpp](../../engine/foundation/net/include/crd/net/http_message.hpp) holds a field section to RFC 9110, 9113 and 9114 on both directions, the HTTP/2 path's single owner of those rules: lower-case token names, no CR, LF or NUL in a value and no edge spaces, pseudo-fields first and known, connection-specific fields refused, one content-length. A malformed message is a stream error, H3_MESSAGE_ERROR; a request reaches the application only when it passes. A body is held to content-length at each frame's length, so an overrun is refused before its bytes arrive. HEAD, 204 and 304 expect no content whatever content-length says.
- **Extended CONNECT.** `:protocol` needs SETTINGS_ENABLE_CONNECT_PROTOCOL from the server: refused by a server that did not send it, not sent by a client until the server's SETTINGS allow it. A tunnel (CONNECT and a 2xx) carries only DATA from there on, in both directions.
- **HTTP datagrams.** A datagram carries a Quarter Stream ID (RFC 9297 section 2). A prefix too short or above 2^60 - 1 is H3_DATAGRAM_ERROR for the connection, and one on a request with no datagram semantics aborts that stream with it. One for a stream closed or not yet open is dropped, and one ahead of its own request's HEADERS waits for no refusal. Only an extended CONNECT carries them, sent only once SETTINGS_H3_DATAGRAM passed both ways.
- **GOAWAY and push.** A gentle GOAWAY (2^62 - 4) then the exact one; values never rise. A client cancels what lies at or above a server's GOAWAY, reports each as `H3_REQUEST_REJECTED` and opens no more; a server resets what arrives at or above its own. Push is never offered: no MAX_PUSH_ID is sent, so a promise or push stream is H3_ID_ERROR.
- **0-RTT.** A client resuming passes the settings it stored and uses them until the server's arrive, whose values may only be equal or better (section 7.2.4.2); after a rejection the owner builds a new connection. A server binds its settings into its tickets (`early_context`), so a changed server does not take 0-RTT from an old one. A section or datagram from 0-RTT is marked replayable.
- **Grease.** Every SETTINGS has a reserved identifier, the control stream a reserved frame, and a reserved stream type goes once when the peer's limit leaves room.
- **Capsules.** [http_capsule.hpp](../../engine/foundation/net/include/crd/net/http_capsule.hpp) reads RFC 9297 section 3's capsules from any data stream split anywhere, handing each value on as it arrives and never gathering it (section 3.2: that can deadlock on flow control). A stream may end only between capsules; a Capsule-Protocol field counts only as one Boolean true.
- **WebTransport** is [S59](#webtransport)'s. Only `:protocol` matters to this layer, so its two spellings are that section's concern.

Evidence: `test_http3.cpp` and `test_http_message.cpp` `[http3]` (84 cases: every frame on every stream with the error RFC 9114 names, each SETTINGS refusal, the critical streams, messages, tunnels, datagrams, GOAWAY both ways, QPACK blocking and cancelling, 431, 0-RTT's rules), `crd-fuzz-net-http3` (a hostile peer at a server and at a client, and both sides honest over any frame size with a held encoder stream).

<a id="http3-interop"></a>
**S58. Interoperability with a real HTTP/3 stack** (4.2a; [http3_interop.py](../../tests/foundation/net/interop/http3_interop.py);
2026-11-09). `crd-quic-peer --http3 1` (`Http3Connection` over crd-net's QUIC) meets `crd-ngtcp2-quic-peer --http3 1`
(nghttp3 1.19.0 over ngtcp2 1.26.0), each in its own process over real UDP on the loopback, both ways round. Both programs
run one exchange, defined once in [http_exchange.h](../../tests/foundation/net/interop/http_exchange.h); every field and
body byte is checked by both ends. nghttp3 was not usable as it stands in one respect: it deletes a closed stream with
whatever a QPACK-blocked section still holds, and ngtcp2 closes a stream once it has delivered the last byte, so a
response arriving ahead of its table insert vanished; the C peer holds the close until the message ends.

The second implementation is `crd-quiche-peer` (quiche 0.30.0 over BoringSSL, a sans-I/O Rust program running the same
exchange), both ways round. quiche speaks QUIC version 1 alone and its QPACK has no dynamic table, so what it is not asked
is exactly that: Cerid advertises a table and quiche's zero holds it to inserting nothing. It sends GREASE frames and
settings and writes a server's GOAWAY and refusals through the application's own calls, so those paths meet a different
reading of RFC 9114 than nghttp3's.

<a id="webtransport"></a>
**S59. WebTransport over HTTP/3** (4.2a, threats T09, T10 and T11; draft-ietf-webtrans-http3-17, 2026-11-02; contract,
written before the code). The stream format is one wire for every revision browsers speak, so one implementation serves
them: what differs is negotiation and whether flow control exists.

- **Revisions.** A server offers both and each CONNECT says which it is. `webtransport-h3` is -17: SETTINGS_WT_ENABLED
  0x20b8933b = 1, initial limits 0x2b64 (uni), 0x2b65 (bidi), 0x2b61 (data), a value above 1 from a server is
  H3_SETTINGS_ERROR, and RESET_STREAM_AT and QUIC datagrams are required of both.
  Section 7.1 has an end that supports several revisions send one SETTINGS_WT_ENABLED per codepoint: Cerid also sends
  and reads -16's 0x2c7cf000, since webtransport-go 0.13 speaks only that one. A server reads the codepoints a client
  sends to select a revision, and here the selection changes nothing: between -16 and -17 the wire is the same, and the
  differences are a misplaced WT_STREAM's error (H3_FRAME_ERROR before, H3_FRAME_UNEXPECTED now; Cerid always sends
  -17's), retained SETTINGS (Cerid retains none) and limits a -17 reader holds to the initial values too (Cerid always
  does). `webtransport` is the legacy spelling, which
  [N02](../research/2026-10-27-networking-and-crash-pipeline-2026-comparison.md#n02)'s survey has Chrome and Safari still
  sending and `web-transport-proto` 0.6.4 does send: SETTINGS 0xc671706a carries the session count, no flow control, a
  plain RESET_STREAM is all it can rely on, and its datagram setting may be the older 0xFFD277, read as 0x33 is (each
  browser's exact settings are confirmed against a real one under WEB.5). A server must
  not act on a WebTransport request before the client's SETTINGS, so it leaves the section unread in the QUIC buffer, as
  a QPACK-blocked one is (section 7.1). The WT settings are outside 0-RTT: neither remembered nor in `early_context`
  (section 3.2). A session never opens in 0-RTT.
- **Layers.** `Http3Connection` classifies; a `WebTransport` layer above it owns sessions. The classifier takes uni type
  0x54, and 0x41 as the very first varint of a bidirectional stream (from the client, or any server-initiated one once
  offered; elsewhere H3_FRAME_UNEXPECTED, and 0x41 has no length, so it is read before the frame header). A session ID
  that is not a client bidirectional stream ID is H3_ID_ERROR for the connection, and a reliable size that cuts the
  header is the stream's reset. It then reports `WtStream`,
  `WtReadable`, `WtAborted` and `WtStopped` and leaves the bytes to the owner through QuicStreamSet's zero-copy reads.
- **Sessions.** A fixed pool searched by CONNECT stream ID. Capsules on the CONNECT stream through `HttpCapsuleReader`,
  none processed before the 2xx. A rejected Origin answers 403, an unsupported resource 405, too many sessions
  H3_REQUEST_REJECTED or 429; a 3xx is never followed. WT-Available-Protocols and WT-Protocol are read as Structured
  Fields of Strings only, parameters ignored; a missing or unlisted answer to a client that requires one closes with
  WT_ALPN_ERROR.
- **Before a session is known.** A stream waits in QUIC's own buffers, counted against a bound; past it, stream reset
  and stopped with WT_BUFFERED_STREAM_REJECTED. Datagrams wait in a small fixed ring and past it are dropped.
- **Flow control** (on when both ends sent a non-zero initial limit; otherwise one session, excess CONNECTs
  H3_REQUEST_REJECTED, flow control capsules ignored). Limits count stream bodies, never the header. WT_MAX_STREAMS and
  WT_MAX_DATA must rise or the session closes with WT_FLOW_CONTROL_ERROR, as does a value above 2^60, a stream over the
  limit, or body bytes over it. WT_MAX_STREAM_DATA or WT_STREAM_DATA_BLOCKED is a session error. Credits are sent as the
  application consumes, never held for a BLOCKED capsule. **A sender's count must follow the final size**: bytes written
  to QUIC and never sent by a reset stream are given back, or repeated resets leak the window and the session stalls.
  The receiver counts a reset stream at its final size (`QuicStreamEvent` gains it).
- **Resets.** Application codes are 32 bits, mapped by the draft's figure 4 into 0x52e4a40fa8db..0x52e5ac983162, skipping
  every 0x1f * N + 0x21; a code outside that range is a reset with no application code. A -17 stream resets with
  RESET_STREAM_AT at header + the offset the application names, so the session ID always arrives.
- **Closing.** WT_CLOSE_SESSION (32-bit code, message at most 1024 bytes, cut on a UTF-8 boundary, a longer or invalid one
  H3_MESSAGE_ERROR), then FIN at once; a clean FIN means code 0; data after the capsule is H3_MESSAGE_ERROR. Every stream of
  the session then resets and stops with WT_SESSION_GONE, no new stream or datagram. The closer never stops the CONNECT
  stream's reading part (the draft's MAY): a STOP_SENDING outruns a capsule held back by flow control, and webtransport-go
  ends the session on it with WT_SESSION_GONE before reading the capsule. It discards what the peer still sends until the
  peer closes or resets its part, as the recipient must; a session whose capsule and FIN were acknowledged and whose peer
  never answers is no longer counted, and is stopped with WT_SESSION_GONE when its slot is claimed (2026-11-20).
  WT_DRAIN_SESSION and GOAWAY reach the application and permit further use.
- **Exporter** (section 4.8). TLS exporter with label `EXPORTER-WebTransport` and the context struct: session ID (64),
  label length (8), label, context length (8), context; through `export_keying_material`.
- **Channels.** A session presents the surface the channel layer runs on over a `QuicStreamSet`: open, write, peek,
  consume, reset, stop, datagram, filtered by session with flow control layered in, so there is no second channel
  implementation. [S60](#channel-link) is that layer.
- **Peers.** `web-transport-quinn` 0.13.6 for the legacy spelling (`crd-net-webtransport-interop-quinn`; what it is not
  asked and why: `webtransport_interop.py`). The `webtransport-h3` peer is webtransport-go v0.13.0 (quic-go 0.62, draft
  -16, with RESET_STREAM_AT and flow control; `crd-net-webtransport-interop-go`, Go pinned as `tools/go-linux-x64`).

Evidence (the classifier, 2026-11-09): `test_http3_webtransport.cpp` `[webtransport]` (figure 4 around the reserved points,
the offer, what each side requires, the wait for a client's SETTINGS, headers split anywhere, reliable and plain resets
both ways, 0-RTT, GOAWAY, streams given up before naming a session), and `crd-fuzz-net-http3` modes 4 to 6. A server holds
every bidirectional stream before the client's SETTINGS, ordinary requests included: QPACK decodes a section once and the
token is inside it. A reset keeps a header only in the direction the stream's opener sent one.

Evidence (the sessions, 2026-11-09): `WebTransport` in
[webtransport.hpp](../../engine/foundation/net/include/crd/net/webtransport.hpp) takes over `Http3Connection::poll()`
and passes on what is not WebTransport. `test_webtransport.cpp` `[webtransport]` (22 cases), `crd-fuzz-net-webtransport`
and the source mutations in the session note prove it. What the contract did not say, decided here:

- A STOP_SENDING can overtake what it travels with. A client still waiting for a response ignores one, since a complete
  response may follow it (RFC 9114 section 4.1), and an open session ignores one with WT_SESSION_GONE, since section 6
  sends it beside the capsule and FIN. Any other ends the session.
- A session error is a reset of the CONNECT stream with the code the draft names; WT_MAX_STREAM_DATA and
  WT_STREAM_DATA_BLOCKED, which name none, use WT_FLOW_CONTROL_ERROR, flow control or not (they are outside section 5.6's
  set). A malformed capsule, or a value too long for its type, is H3_MESSAGE_ERROR. Once this side's FIN has gone, data
  after a WT_CLOSE_SESSION can only be answered with STOP_SENDING.
- Credit is counted at the highest offset a stream reached, when bytes arrive contiguously, and at the final size for a
  reset, so what a reset drops unread comes back to the sender at once. A stream counts as closed when its reading part
  ended and its writing part was finished or reset, not when the FIN is acknowledged.
- A stream refused with WT_BUFFERED_STREAM_REJECTED counts nowhere at the receiver, as no session is known to charge,
  while its sender has already paid: an overflowing sender loses that window, which only an abnormal peer pays for.
- An offer with a limit of 0 and flow control on means that kind is never granted. The offer's values are also the
  windows granted again.
- A DATAGRAM capsule on a CONNECT stream arrives like any datagram, up to `datagram_bytes`; a larger one is skipped.
- Sessions, once their streams go, keep nothing that could reach a later session in the same pool slot.

<a id="channel-link"></a>
**S60. Channels over every path** (4.2a, threats T01, T09, T10, T11 and T15; [channel_link.hpp](../../engine/foundation/net/include/crd/net/channel_link.hpp); 2026-11-09). NET.3 wrote the frames and their
admission and left the carrier open. `ChannelLink` is the one reader and writer of them, one per session, and is why "one session model over every path" is a statement about code.

- **Carrier.** A path offers either a connection's `QuicStreamSet` and `QuicDatagrams` (QUIC, QMux, the raw UDP path) or one `WebTransport` session. Two shapes, so `ChannelCarrier` is a class with one branch, not an interface: a read is zero-copy and
  costs no virtual call. The calls it needed that WebTransport lacked are `set_urgency`, `send_room`, `max_datagram` and `can_open`; every stream operation stays the session's own, with its flow control.
- **A channel maps once.** A reliable ordered channel is one unidirectional stream, opened by its first write, whose route goes once. A reliable unordered channel is one stream per write, ended, so no message waits behind another's loss.
  An unreliable channel is datagrams the caller assembled (Whole, Listed or Fragment), whose route is its own. A channel runs one way: each side opens its own, and a peer's bidirectional stream is refused.
- **Priority.** `ChannelDesc::priority` is the stream's RFC 9218 urgency, the lowest priorities sharing urgency 7, so the path's scheduler serves control first on every path.
- **Padding.** A path that controls its packets pads them (S30). WebTransport cannot, since the browser's end is not ours, so there a channel with a block pads in band: `pad_datagram()` to at most the path's room, `write_stream_padding()` after each complete write. Padding that
  does not fit whole waits for the next write, because a cut padding frame would misread everything after it (a stream's room is `send_room()`, the smaller of the stream's buffer and the session's credit).
- **Reading.** `StreamAssembler` per peer stream, from a fixed pool; `DatagramAssembler` per unreliable channel. `next()` gives one frame from each ready stream in turn and every datagram first. A frame all in hand is a view of the stream's buffer and is consumed only when the next call gives it up, so nothing is copied
  and credit returns only for what the application has finished with. Bytes that may be replayed are fed apart, and a frame whose head began among them stays `Early`.
- **What ends what.** `Wait` leaves the bytes unread, so flow control holds the sender, until the rate gate's time or the moment another frame frees room; a limit shared with the principal's other sessions is retried after 10 ms, since nothing here would announce it. A refused route or a full pool is `STOP_SENDING` for that stream alone.
  Broken framing, and a stream that ends inside a frame, fail the link: `Failed` once, then nothing, for the owner to send GoAway ProtocolError. A peer's reset gives back the partial frame and the quota at once.
- **The sender's limits.** A partial write says `taken` and the channel reports `Writable` when more can go, from the stream, the session's credit, or a stream limit lifting (`can_open()`, polled while one is owed, since QUIC reports no event for a higher MAX_STREAMS). The peer's STOP_SENDING reports `Stopped` and the next write opens a fresh stream with its route.
- **Who polls.** A QUIC or QMux link polls its stream set and datagrams inside `next()`. WebTransport's events are the connection's, so the owner hands over each one naming the session and drains `next()` before the next poll.
- **What is not here.** `SendBudget` belongs above, with the session that decides what to shed. Sessions, capabilities and revision announcements are [4.2d](../ROADMAP.md#slice-4.2d)'s, on this.

Evidence: `test_channel_link.cpp` `[channels]` (19 cases, each on QUIC-shaped, QMux-shaped and WebTransport carriers where the behaviour is shared), `crd-fuzz-net-channel-link`, and 24 source mutations in the [session note](../sessions/2026-11-09-4-2a-channels.md).

<a id="websocket"></a>
**S61. WebSocket over HTTP/1.1** (4.2a, threats T01, T02, T06 and T10; [websocket.hpp](../../engine/foundation/net/include/crd/net/websocket.hpp), `websocket`, RFC 6455; 2026-11-09). The browser fallback where UDP is blocked. A WebSocket is a QMux path, not a transport of its own: the same `QmuxConnection`, `QuicStreamSet` and `QuicDatagrams`, so `ChannelCarrier` gains no third shape and `QmuxHost` gains no line.

- **One record per Binary message, no Size.** draft-ietf-quic-qmux-02 does not mention WebSocket; the message boundary is the record's, as the `qmux` crate's WebSocket transport writes it. The limit stays 16382 bytes. A Text message is 1003, an empty one is what a Size of zero is (PROTOCOL_VIOLATION).
- **Where it sits.** Between TLS and the record parser: `Framing::Records` or, once TLS agrees on `http/1.1` and a `WebSocketConfig` is set, `Upgrading` then `Messages`. One port serves both by ALPN; a server's context lists both. Neither fork nor second buffer: the opening handshake and fragments use `m_in`, the frame header the room before the record in `m_out`.
- **Opening handshake** (section 4, RFC 9112). Fixed limits (8 KiB, 64 fields), CRLF only, no folded lines or space before a colon, `GET` and HTTP/1.1 only, no body (Content-Length other than 0 and Transfer-Encoding are refused, so nothing is smuggled behind it). 426 with `Sec-WebSocket-Version: 13`, 403 for an Origin not listed ([same policy as WebTransport](#webtransport): `http_origin_allowed`), 404 for another path. The subprotocol (the server's order) is required, since nothing else names what the messages carry. Extensions are never taken, an offer ignored. It runs under `handshake_timeout_ns`.
- **Replay.** A client configuration asking for early data is refused, and a server that TLS accepted 0-RTT from on `http/1.1` ends the connection (no conforming client sends it): an opening handshake that could be replayed is none.
- **Frames** (section 5). A header is read whole and refused there: reserved bits, unknown opcodes, a mask on the wrong side, a non-minimal length, a control frame fragmented or over 125, a message over the record limit (1009, as soon as announced, also across fragments). Fragments are compacted in `m_in` in one pass and a control frame between them is served in place, so hostile fragmentation costs linear time. An unfragmented record is read where it arrived. Masks are fresh from the CSPRNG on every client frame (section 10.3); a failure to get one sends nothing.
- **Closing.** CONNECTION_CLOSE, Close, close_notify, FIN. A QMux error is Close 1002, the idle timeout 1001 with no frame before it (S52). A peer's Close is answered with its status and is `PeerShutdown` with that status and reason; a browser's `close()` lands here. A status never sent (1005, 1006, 1015) or a reason not UTF-8 fails the connection.
- **Ping.** Only the latest is answered (section 5.5.3), with its payload. Liveness stays QX_PING; a Pong handed on restarts the idle timer as every byte handed on does.
- **SHA-1** is `crypto::legacy_sha1`, its one caller `Sec-WebSocket-Accept`, which RFC 6455's wire format dictates and which protects nothing (TLS beneath it does). The register keeps `cryptography: []`.
- **Over HTTP/2 and HTTP/3** the same message stage runs without this connection's TLS: [S64](#websocket-tunnels).

Evidence: `test_websocket.cpp` `[websocket]` (40 cases: RFC 6455's examples, every refusal by its status, every byte cut, both sides through real TLS, ALPN dispatch, the host over pipes), `crd-fuzz-net-websocket`, the WebSocket cases of `crd-net-qmux-interop-crate` both ways round (tokio-tungstenite 0.30 inside the `qmux` crate, over rustls), and the mutations in the [session note](../sessions/2026-11-09-4-2a-websocket.md).

<a id="hpack"></a>
**S62. HPACK** (4.2a, threats T09 and T11; [hpack.hpp](../../engine/foundation/net/include/crd/net/hpack.hpp), `http.hpack`, RFC 7541; 2026-11-09). HTTP/2's field compression, a pure codec with no connection coupling, on [S56](#qpack)'s integers, strings and `HttpFieldTable`; the static table is its own, appendix A's 61 entries. There are no acknowledgements and nothing blocks: a block is decoded whole, in connection order, and every line changes the table.

- **Decoder.** Index 0 and an index past the table are refused. A dynamic index is checked against the live entries at that moment, so it shifts inside a block as insertions shift it. A block too large for the caller's storage is still read to its end and applied, and comes back `TooLarge`: a line past the storage continues in a scratch of the table's size, and one too big even for that was too big for the table, which empties (section 4.4, no error). Any refusal stays: RFC 9113 section 4.3 makes it COMPRESSION_ERROR for the connection. A block of references expands by copying nothing past the storage, so the cost is the block's length.
- **Table size.** A limit binds only when the peer has acknowledged the SETTINGS carrying it, and the table holds the default 4096 until then even where this side asks for less. A limit below the table's size obliges the next block to open with an update at or under it, an empty block included (section 4.2); lowered then raised, the smallest binds the first update and the limit the second. Updates come only before the first field, at most two.
- **Encoder.** A block is refused before anything changes when `out` is under `max_bytes()`, since a partial block would leave the tables apart. A field goes in the table the first time it is seen unless it would take more than three quarters of it or is of a kind that rarely repeats (`:path`, `age`, `content-length`, `etag`, `if-modified-since`, `if-none-match`, `location`), which would only push useful entries out. `authorization`, `proxy-authorization`, `cookie`, `set-cookie` and anything marked `never_index` are never indexed and carry the never-indexed form (section 7.1). Size changes go at the start of the next block: the smallest since the last block if lower than what was last signalled, then the final one, capped at what this side allows.
- **Not here.** Pseudo-fields, name validity and field-section limits are [http_message.hpp](../../engine/foundation/net/include/crd/net/http_message.hpp)'s and HTTP/2's own.

Evidence: `test_hpack.cpp` `[hpack]` (RFC 7541 appendix C byte for byte, the 61 static rows, every refusal, size updates and what a limit obliges, entries too large or naming their own eviction, blocks past storage, the encoder's choices and updates, random blocks across SETTINGS changes), `crd-fuzz-net-hpack` (a table written apart predicting every field, refusal and capacity), `crd-net-hpack-interop-corpus` (hpack-test-case: every story of fourteen encoder runs decoded and compared), the [board](../bench/2026-11-09-4-2a-hpack-compression.md) and source mutations ([session](../sessions/2026-11-09-4-2a-hpack.md)).

<a id="http2"></a>
**S63. HTTP/2** (4.2a, threats T01, T02, T09, T10 and T11; [http2.hpp](../../engine/foundation/net/include/crd/net/http2.hpp), `http.h2`, RFC 9113; 2026-11-09). An HTTP/2 connection over any byte stream: sans-I/O, one thread, everything from the injected allocator at `init()`. Message rules are [S57](#http3)'s, one owner for both versions; compression is [S62](#hpack).

- **Bytes in, bytes out.** The owner hands `poll()` what it read and sends what `output()` holds. Its only clock is the time `poll()` is given. The owner keeps what was not taken and offers it again, so nothing is buffered twice; its buffer must hold `input_bytes()`, one frame and its header. Only control frames need to be whole: DATA and field block fragments are taken as they arrive.
- **DATA read in place.** A `Body` payload views the input, valid until the next `poll()`. Streams share one byte stream, so one cannot wait in the input behind another: there is no `peek_body`, the application takes a payload when it is reported and returns the credit with `consume_body()`, and the window it set is what bounds it. A WebSocket tunnel's message stage copies into its own buffer, as it does from TLS.
- **Windows.** All of a frame counts, padding too, which goes back at once. Credit is told in half-window steps. A window this side lowers or a larger frame limit binds only from the peer's ACK, and the peer's initial window moves every open stream, negative included; past 2^31 - 1 is FLOW_CONTROL_ERROR.
- **Streams.** Only clients open them, in ascending order, so the open ones are a sorted array searched by halving: no hash an attacker can aim at, and insertion is an append. Push is never offered (`SETTINGS_ENABLE_PUSH` 0, PUSH_PROMISE a connection error).
- **Closed streams.** Section 5.1 names three answers for a frame on a closed stream. A ring of `2 * streams` remembers the last closures and how they came: a frame for one this side reset crossed that reset and is dropped, HPACK and the connection window kept in step; after the peer's reset it is a stream error STREAM_CLOSED; after both ends finished it is a connection error STREAM_CLOSED (h2spec 5.1/12 caught this one being a stream error); an identifier skipped and never opened is section 5.1.1's connection error. Past the ring it is taken for one the peer reset, so a busy connection never kills itself on a stale identifier. WINDOW_UPDATE and RST_STREAM on a closed stream never search the ring.
- **Field blocks.** One block is gathered at a time, at most `2 * field_bytes`, whose frames must be contiguous. Past that bound is ENHANCE_YOUR_CALM: the block cannot be decoded, and section 10.5.1 asks for it to be processed only while the connection lives. Under it the block is always decoded, so the table stays in step, and a section over `field_bytes` answers 431 by itself; a stream refused for any reason decodes first too.
- **Floods.** Two `GateRule`s of [quota.hpp](../../engine/foundation/net/include/crd/net/quota.hpp), with the clock `poll()` is given. `resets` (64 a second, burst 256): RST_STREAM from the peer on a live stream (rapid reset) and every reset the peer provokes here (a malformed request, a refused stream, a zero WINDOW_UPDATE, the MadeYouReset family). `control` (256 a second, burst 1024): SETTINGS after the first, PING, PRIORITY, empty DATA, HEADERS or CONTINUATION that end nothing (CVE-2019-9518), and WINDOW_UPDATE under 1 KiB (data dribble, CVE-2019-9511). A gate past its burst ends the connection with ENHANCE_YOUR_CALM. A frame costs at most a bounded walk, and a ring scan only for DATA and HEADERS on closed streams, which are charged.
- **Output.** One flat buffer for every frame written. Reading stops while the room for a frame's answer is short (64 bytes), so a peer that sends PINGs and reads nothing stops being read (CVE-2019-9517); a writer that finds no room or credit gets `Blocked` and a `Writable` later, and a section is refused whole before the encoder changes.
- **SETTINGS.** Sent once at `init()`; SETTINGS_TIMEOUT when the ACK does not come by `next_deadline_ns()`. An unasked ACK is PROTOCOL_ERROR. SETTINGS_NO_RFC7540_PRIORITIES is always 1, PRIORITY is validated and ignored, and an unknown setting or frame is ignored, also on a closed stream, but never between HEADERS and its CONTINUATION.
- **GOAWAY.** A server's gentle one (2^31 - 1) then the exact one; values never rise, in either direction. A client cuts what lies above a server's GOAWAY, one `Aborted` REFUSED_STREAM per poll. A stream above this side's GOAWAY is decoded and dropped.
- **Extended CONNECT** (RFC 8441 section 3). A server advertises it with `connect_protocol`; a client waits for the setting. A CONNECT answered 2xx carries only DATA, the WebSocket tunnels of [S64](#websocket-tunnels).
- **Refusals on a closed stream.** A PRIORITY of the wrong size or depending on itself and a zero WINDOW_UPDATE are stream errors whatever the state (sections 6.3 and 6.9), so a closed stream answers RST_STREAM too, charged to `resets`; h2spec found this as a race, against a response that had already finished.

Evidence: `test_http2.cpp` `[http2]` (41 cases: every frame's connection errors, padding, CONTINUATION, identifiers, half-closed and closed states, every SETTINGS value, HPACK sizes against the ACK, both windows, messages and 431, extended CONNECT, every flood and its steady rate, a peer that does not read), `crd-fuzz-net-http2` (a hostile peer at a server and at a client, and two honest sides over a wire cutting anywhere) and the mutations in the [session note](../sessions/2026-11-09-4-2a-http2.md). Interoperability ([session](../sessions/2026-11-09-4-2a-http2-interop.md)): `crd-net-http2-interop`, h2spec 2.6.0 strict 147 of 147 and 58 exchange cases against nghttp2 1.71.0, both ways round over real TCP.

<a id="websocket-tunnels"></a>
**S64. WebSocket tunnels over HTTP/2 and HTTP/3** (4.2a, threats T01, T02, T06 and T10; [websocket_tunnel.hpp](../../engine/foundation/net/include/crd/net/websocket_tunnel.hpp), `websocket.h2` and `websocket.h3`, RFC 8441 and RFC 9220; 2026-11-10). A browser that already holds an HTTP/2 or HTTP/3 connection to an origin opens its WebSockets on it. Each is the [S61](#websocket) message stage over an extended CONNECT stream, so the application meets the same `QmuxConnection`, `QuicStreamSet` and `QuicDatagrams` and a `ChannelLink` runs over it unchanged.

- **A tunnel is QMux without TLS.** `QmuxConfig::tunnel` replaces the connection's TLS with a staging buffer from the allocator, sized for one message beside what `produce()` may add, so its back-pressure test is unchanged. `start_tunnel()` takes the subprotocol the CONNECT agreed on and is Established at once; frames, fragments, control frames, masking, Close and the timers are S61's code. One `is_client()` replaces the role lookups.
- **Owner-run, as WebTransport.** `WebSocketTunnels` sits on an `Http2Connection` or an `Http3Connection` (two shapes, one branch). The owner hands it every event; it keeps the tunnels' and returns the rest, then `poll()` runs timers, sends what tunnels owe and reports Opened, Service, Refused and Closed. A Body payload is copied into the tunnel and its credit returned before the next poll ends its view: the tunnel's own flow control bounds it.
- **Policy, one for every version.** `ws_check_connect()` holds the request to the HTTP/1.1 rules (`check_policy()`: exact path, Origin through `http_origin_allowed`, the server's subprotocol order); the key is ignored (RFC 8441 section 5). A version other than 13 is 400 with `sec-websocket-version: 13` (RFC 6455 section 4.4; there is no 426 without Upgrade). A request in 0-RTT is 425 (RFC 8470). A refusal ends the response and then the request's stream with NO_ERROR, so its body never reaches the owner. A client takes any 2xx naming one offered subprotocol once and no extension.
- **Bounds.** A fixed pool of `tunnels` (at most 256); past it a CONNECT is REFUSED_STREAM or H3_REQUEST_REJECTED. Its streams and staging come from the allocator when a tunnel opens. A client's unanswered CONNECT is cancelled at `handshake_timeout_ns`.
- **Writing.** Rounds of one view per tunnel from a rotating start, so one tunnel cannot take every turn; a write stops at the stream's credit or the connection's room and resumes on the next flush.
- **Ends** (RFC 8441 section 5, RFC 9220 section 3). A clean end of the stream is the transport's end (Truncated without Close), a reset its failure. STOP_SENDING ends this side's direction alone and the peer's is read to its end (RFC 9000 section 3.5): a peer's Close sent before it stopped reading arrives, and a request stopped before its answer takes the answer (RFC 9114 section 4.1.1), a refusal with its status and a 2xx refused. A Closed tunnel's last bytes get one try; its stream is then finished, or cancelled with CANCEL or H3_REQUEST_CANCELLED when they could not go or it failed, NO_ERROR after both ends finished. A failed HTTP connection ends every tunnel.

Evidence: `test_websocket_tunnel.cpp` `[ws-tunnel]` (27 cases over both versions: the policy and every refusal by status, 200 KiB both ways and datagrams with the wire cut at 1 and 7 bytes, a reader that stops holding the writer by flow control, a `ChannelLink` over a tunnel, fragments with a Ping between them, every end, the timers, the pool) and `crd-fuzz-net-websocket-tunnel` ([session](../sessions/2026-11-10-4-2a-websocket-tunnels.md)). RFC 8441 against a
second implementation: `qmux_interop.py`'s tunnel cases, 42 of 42 over HTTP/2 with prior knowledge against the `h2`
crate's extended CONNECT with tokio-tungstenite and the `qmux` crate above it, both ways round: every application case
of the HTTP/1.1 path, two tunnels at once on one connection, the byte stream cut into pieces of at most 7 bytes and a
silent path, and a subprotocol the server does not take refused 400 by either end
([session](../sessions/2026-11-10-4-2a-websocket-h2-interop.md)). RFC 9220 against a second implementation: the same
40 cases over HTTP/3 between `crd-quic-peer --transport h3` and the `h3` crate over Quinn (the pinned `h3-crates`
archive: `Protocol::WEBSOCKET` is on its master branch only), real UDP both ways round, one tunnel or two, also through a
relay that loses, duplicates, delays and reorders 5% of datagrams; the client closes the QUIC connection with
H3_NO_ERROR once the server's GOAWAY says its tunnels are done. It found that STOP_SENDING ended a tunnel both ways:
Quinn sends the frame ahead of stream data it still owes, so a refusal sent complete (RFC 9114 section 4.1.1) read as
none and a peer's Close sent before it stopped reading was lost; STOP_SENDING now ends this side's direction alone
([session](../sessions/2026-11-10-4-2a-websocket-h3-interop.md)).

<a id="h2-bearer"></a>
**S65. HTTP/2 on the stream host** (4.2a, threats T01, T02, T06 and T10; [qmux.hpp](../../engine/foundation/net/include/crd/net/qmux.hpp), [qmux_host.hpp](../../engine/foundation/net/include/crd/net/qmux_host.hpp), `websocket.h2`, RFC 8441 over RFC 7301; 2026-11-10). A browser that already holds an HTTP/2 connection to the origin opens its WebSockets there, and browsers speak HTTP/2 only over TLS with ALPN `h2`. The stream host's port serves it beside QMux and HTTP/1.1: one server context lists all three.

- **Where it sits.** ALPN is known only once the handshake ends, inside `QmuxConnection`, whose TLS cannot move. So the connection is the bearer: `QmuxConfig::http2` set and `h2` agreed, it allocates an `Http2Connection` and its `WebSocketTunnels` (S63, S64) and runs them on its TLS in place of records (`Framing::Http2`). Its input buffer holds one frame, so frames are at most 16 KiB (one TLS record); its output leaves through TLS a record at a time and waits in HTTP/2's buffer while TLS is full.
- **Tunnels are the host's connections.** Each tunnel takes a slot of the host's one pool (`connections` bounds both), with its own handle and generation, and is reported through the same `QmuxHostEvents` as any other connection; a `ChannelLink` meets the same `QmuxConnection`. A server's tunnel is accepted with the bearer's peer, and refused with CONNECTION_REFUSED (RFC 9000 section 20.1) when no slot is free; a client opens one with `open_tunnel()`, NotReady until the server's SETTINGS allow extended CONNECT. Events carry the slot as a tag, so no search maps them. A tunnel is served when its bearer is; every tunnel is reported closed before its bearer's own last service and report.
- **0-RTT** (RFC 8470). Cerid's client never asks for early data on h2. A server reading a client's early data marks the HTTP/2 input that came in it (`Http2Connection::early_input()`); a request whose HEADERS starts there is early, and an extended CONNECT then is answered 425.
- **Anything else** is answered 404 and its stream ended with NO_ERROR: the port serves WebSockets only.
- **Ends.** A connection error is HTTP/2's GOAWAY with its code, then close_notify (`Http2Failed`); the peer's GOAWAY with an error closes at once (`Peer`), without one when the last tunnel is gone (`PeerShutdown`). `close()`, the idle timeout and the peer's close_notify end every tunnel and send GOAWAY before close_notify. The connection idles only while it carries no tunnel, whose own timers count then; QX_PING keep-alive does not apply.
- **Refused openings.** A client tunnel that never opens is reported with its connection Closed for the reason: `UpgradeRefused` with the status, `Reset` with the stream's error, `Truncated`, or `HandshakeTimeout`.
- **Serving.** A tunnel is served by its events alone, so every reason to serve one is an event: bytes arrived, bytes left (its streams have room again), a timer, or `QmuxHost::wake()` (`WebSocketTunnels::wake()`). While one waits for `poll()`, `next_deadline_ns()` is 0, so the host serves the bearer at once. HTTP/2 tells a writer Writable once per wake: one that blocks again in it waits for the next room or credit. Once close_notify is out, or the peer's came first, what still waits in HTTP/2 is dropped and nothing more is written.

Evidence: `test_qmux_http2.cpp` `[qmux-h2]` (9 cases: ALPN dispatch on one server context, every configuration refusal, a request answered 404, a connection error's GOAWAY, an extended CONNECT in TLS 0-RTT answered 425 and the same request after the handshake opened, idling only without tunnels, two tunnels of 256 KiB each way as host connections with no allocation in an established turn but the streams' buffers and the order of their reports, a host with no slot left, a refused tunnel and the client's slot bound) and `crd-fuzz-net-qmux-host`, which now mixes QMux and HTTP/2 connections with tunnels ([session](../sessions/2026-11-10-4-2a-h2-bearer.md)). Interop over TLS with ALPN `h2` against the `h2` crate over rustls: `qmux_interop.py`'s `h2` transport, 44 cases both ways round on the host whose one server context lists QMux, http/1.1 and h2, each checking how the HTTP/2 connection ended; it found the five defects the bullet above closes ([session](../sessions/2026-11-10-4-2a-h2-tls-interop.md)).

<a id="browsers"></a>
## Browser constraints

Designed here, qualified under [WEB.5](../ROADMAP.md#slice-web.5):

- No raw UDP or TCP: browsers reach Cerid through WebTransport over HTTP/3, WebSocket over HTTP/1.1, HTTP/2
  (RFC 8441) and HTTP/3 (RFC 9220), and WebTransport over HTTP/2 once its draft settles. Direct Sockets (Isolated Web
  Apps on ChromeOS only) is never required.
- The server side is part of `crd-net` (4.2a): it maps every browser path onto the same sessions, channels and
  capabilities as native clients, accepts both `:protocol` spellings and negotiates the WebTransport draft revision
  through the NET-STD register.
- No ECN, DSCP, socket options or path control: browser sessions take the congestion control the browser runs, and
  the server's channel budgets and priorities still apply.
- No client certificates and no access to the key store: browser principals authenticate with capability tokens
  from a web sign-in, bound to the session; servers check the Origin of every session request.
- Certificates: public endpoints use Web PKI certificates (with ECH); `serverCertificateHashes` (short-lived
  certificates of at most 14 days) is allowed for development and for game servers that rotate them.
- Per-origin connection limits and the browser's datagram size bound the channel layout: a browser session
  multiplexes all its channels over one WebTransport session.
- Browser peer-to-peer runs over WebRTC data channels through NET-REACH; the threading model of a WebAssembly build
  (cross-origin isolation) is WEB.5's.

<a id="crypto"></a>
## Cryptographic provider policy

- **Owned interface, vetted providers.** `crd-crypto` defines the interface (AEAD, KEM, signatures, KDF, keyed PRF,
  CSPRNG, key store, TLS and QUIC handshake integration); providers implement it. Allowed providers are maintained,
  reviewed implementations: AWS-LC (with mlkem-native), OpenSSL 3.5 LTS or 4.x, BoringSSL, and verified primitives
  (libcrux, HACL*) where a provider lacks one. Cerid writes no cryptographic primitive. Provider downloads need the
  user's approval (NET.2).
- **Identified algorithms.** Every algorithm is named by its NET-STD register identifier; code never hard-codes an
  algorithm choice outside the policy ([agility](#agility)). Swapping a provider never changes the wire format.
- **Defaults** (pinned by NET.2): X25519MLKEM768 key exchange, SecP384r1MLKEM1024 for high assurance, ML-DSA
  (RFC 9881) with a classical companion for Cerid-issued service and code-signing certificates, AES-GCM or
  ChaCha20-Poly1305 chosen by CPU capability, HKDF.
- **Randomness** comes only through `crd-crypto`: the provider's DRBG seeded from the operating system
  (BCryptGenRandom, getrandom) with CPU jitter as a second source ([P2](#provider)).
- **Keys.** Long-term keys live in hardware where available (TPM 2.0, Secure Enclave, Android Keystore, YubiKey-class
  keys), with a software fallback protected by the platform (DPAPI, the Keychain, the Secret Service): the
  [key store](#key-store). Keys and secrets are Restricted in every diagnostic record, zeroed on release and never
  logged.
- **Debug keys never ship.** RFC 9850 key logging and NET-DEBUG capture keys exist only in non-shipping builds and
  are refused at runtime when built in; a CI guard proves it (T22).
- **Export control** of everything above is [COMPLY.1](../ROADMAP.md#slice-comply.1)'s: its inventory is generated
  from the provider registry and the NET-STD algorithm entries.

<a id="provider"></a>
### The provider interface

`crd-crypto` implements the interface in [provider.hpp](../../engine/foundation/crypto/include/crd/crypto/provider.hpp)
over the pinned AWS-LC (NET.2, 2026-11-01): randomness, constant-time equality and zeroing, key identifiers,
AES-128-GCM, AES-256-GCM and ChaCha20-Poly1305, HKDF with SHA-256 and SHA-384 and HMAC over their hashes (`kdf_mac`,
MLS's MAC), ML-DSA-44/65/87, Ed25519 and ECDSA
signatures (`ProviderVerifier` is the production `SignatureVerifier` of the policy generations), X25519, P-256 and
P-384 key agreement, ML-KEM-768 and ML-KEM-1024 key encapsulation and the SipHash-2-4 table PRF. Every operation
names its algorithm by register identifier; the length tables (`aead_key_bytes`, `hkdf_hash_bytes`,
`signature_sizes`, `agreement_sizes`, `kem_sizes`) answer only for their own class; every
buffer has its exact length; failures zero their secret outputs; key objects zero their material when cleared or
destroyed and are read-only, so shared across threads, after `init`. `provider_algorithms()` is a policy's ceiling
(`PolicyConfig::supported`). Decisions (numbered for the tests):

- **P1. AWS-LC is the provider.** It is maintained, FIPS 140-3 validated in its FIPS branch, carries formally verified
  pieces (mlkem-native and mldsa-native, s2n-bignum's proven assembly, fiat-crypto's field arithmetic), implements
  every algorithm of the register's identifiers and holds the TLS 1.3 stack with QUIC integration, ECH and certificate
  compression that the handshake slice needs, under Apache-2.0 and ISC terms. It is pinned as a package (5.12.0,
  `cmake/pins.json`), built from its pregenerated sources without Perl or Go, linked privately into `crd-crypto` only,
  and exported link-only beside `Cerid::crypto`. BoringSSL, OpenSSL (a Perl-driven build) and the verified libraries
  (HACL*, libcrux: no TLS stack) are the alternatives the provider interface keeps open.
- **P2. Randomness** is the provider's NIST SP 800-90A CTR_DRBG, seeded from the operating system's source with CPU
  jitter entropy as a second independent source and reseeded on fork; no other generator exists in the engine.
- **P3. Assembly on every lane.** AWS-LC's own assembly (AES-NI, VAES, AVX2 and AVX-512 paths, ARMv8 crypto) runs on
  Linux, Android and Windows; Windows x64 assembles with the pinned NASM, acquired by the configure like every
  package, and Windows ARM64 with clang's integrated assembler: under `cl.exe` the configure names clang's GNU driver
  (`--target=aarch64-pc-windows-msvc`; Visual Studio's LLVM, else an LLVM installation, else PATH) as its one ASM
  compiler before any package enables the language, and fails without one. Its above-floor code runs only behind its
  own CPU capability checks, which the ISA isolation guard reviews
  ([ADR-0134](../decisions/0134-runtime-cpu-dispatch.md)).
- **P4. Encodings.** ML-DSA keys and signatures as FIPS 204 encodes them, signed purely with an empty context and
  hedged; Ed25519 as RFC 8032; ECDSA public keys as uncompressed SEC 1 points and signatures as strict DER
  Ecdsa-Sig-Value (the TLS 1.3 and X.509 forms; BER and malleated forms are refused); X25519 as RFC 7748 with an
  all-zero secret refused (`WeakSecret`); EC agreement peers and ECDSA keys as uncompressed points on the curve (the
  invalid-curve defence; the form byte is checked by Cerid, because AWS-LC also decodes the hybrid form 0x06/0x07 at
  that length). On a forged opening the provider zeroes the output (`EVP_AEAD_CTX_open` clears it on every failure,
  and the tests hold any provider to it). Seeds: ML-DSA's 32-byte xi, Ed25519's private key, the ECDSA scalar in
  [1, n - 1].
- **P5. Symbols.** Every symbol AWS-LC's libcrypto and libssl define for the linker carries the prefix `crd_awslc_`,
  and their C++ lies in `bssl::crd_awslc` (AWS-LC's `BORINGSSL_PREFIX`, since 2026-11-03), so a program that links the
  package beside OpenSSL, BoringSSL or another AWS-LC binds each call to its own library. The configure writes AWS-LC's
  three renaming headers (C, assembly, NASM) from the committed `cmake/aws-lc-symbols.txt` with
  `scripts/provider-prefix.py`, which reads ar archives of ELF, COFF and Mach-O objects itself (no Go, no first
  unprefixed build), and names the prefix on every AWS-LC command and every unit that includes its headers, so an
  existing tree rebuilds. The list is the union of every lane's definitions read from built libraries (Windows x64,
  Linux GCC and Clang with ASan and TSan, Android x86_64 and arm64); a global struct whose C++ members AWS-LC defines
  (`ssl_st`) is renamed by its tag, and `X25519`, which the engine's `AlgorithmId::X25519` shares, by a function-like
  macro, so only its calls are renamed. A definition the linker merges (a COFF COMDAT of selection any, a weak C++
  inline or template) never collides and is left alone; AWS-LC's weak `sdallocx` merges with jemalloc's on purpose.
  The `crd-check-provider-symbols` CTest judges the built libraries on every lane: a definition without the prefix
  fails it, naming the `collect` command that adds it. `crd-crypto-coexist-tests` links crd-crypto and the pinned
  OpenSSL 4.0 into one program (with `CRD_BUILD_TLS_VS_OPENSSL`): both libraries' SHA-256 and AES-256-GCM agree,
  OpenSSL completes its own TLS 1.3 connection, and crd-crypto's TLS and QUIC handshake tests run beside it.
- **P6. The hybrid groups** (X25519MLKEM768, SecP256r1MLKEM768, SecP384r1MLKEM1024) run inside the provider's TLS
  stack ([TLS sessions](#tls-sessions)); `provider_algorithms()` lists them since 2026-11-01, when each key share was
  read off the wire against the groups' layout with the provider interface's own primitives and every group
  interoperated with OpenSSL both ways (3.5.9, and since 2026-11-02 4.0.3), so no generation could enable them
  earlier.
- **P7. ML-KEM** (FIPS 203; `crypto.ml-kem`, class `0x07`). Encapsulation keys and ciphertexts as FIPS 203 encodes
  them and 32-byte secrets; the private input is the 64-byte seed d || z (`KemKey::from_seed`, through the provider's
  deterministic key generation, its only route from a seed), never the expanded decapsulation key, so a malformed
  private key cannot exist and Wycheproof's expanded-key vectors are outside the profile. `kem_encapsulate` checks the
  encapsulation key as section 7.2 requires (every coefficient below q; AWS-LC's import only copies the bytes, so the
  provider's own key check runs before encapsulating and a failing key is `BadKey`, told apart from a provider
  failure). Decapsulation of a
  ciphertext of the right length never fails: a ciphertext not made for the key yields the implicit-rejection secret
  in the same time (section 6.3), and the protocol notices only when keys derived from it fail to authenticate.
  ML-KEM.Encaps_internal, which takes the randomness m, stays out of the interface (section 6.2); the encapsulation
  vectors' known answers are checked through the provider's own deterministic encapsulation, the encapsulation
  `kem_encapsulate` runs with a fresh m.
- **P8. The table PRF** is SipHash-2-4 (`crypto.siphash`, class `0x08`, the provider's `SIPHASH_24`): every table an
  adversary can fill (connection identifiers, address buckets, object tables) is indexed by `PrfKey::hash` under a
  128-bit secret key (T10). A table generates its key (`PrfKey::generate`); processes that must agree, such as the
  servers behind one load balancer, share one (`PrfKey::init`, k0 then k1 little-endian, the paper's byte order). A key
  that holds none answers `NotReady`, never a hash under a public key. The key and the hash allocate nothing.
- **P9. Boards.** `crd-crypto-board` (`CRD_BUILD_CRYPTO_VS_PEERS`, Linux) times crd-crypto, AWS-LC called directly,
  BoringSSL (a dated release, prefixed `crd_bssl`) and OpenSSL 4.0 in one process on the same work: AEAD sealing and
  opening, an ephemeral X25519 agreement, ML-KEM-768, Ed25519, ECDSA P-256 and ML-DSA-65, and TLS 1.3 full handshakes,
  resumptions and records with one profile on every arm, the records moved through the caller's buffer as a transport
  would. Every arm's results are checked against every other's before anything is timed. The direct AWS-LC arm
  measures crd-crypto's own cost: a gap to it is crd-crypto's to close; a gap to BoringSSL or OpenSSL with AWS-LC level
  is the provider's, named on the board ([2026-11-03](../bench/2026-11-03-net-2-crypto-boards.md)).

The oracle is Project Wycheproof (C2SP/wycheproof, pinned as a test package and read at run time): every AES-GCM,
ChaCha20-Poly1305, HKDF, X25519, ECDH P-256 and P-384, Ed25519, ECDSA and ML-DSA vector (keygen from seed, verify,
sign-then-verify), every ML-KEM-768 and ML-KEM-1024 vector (keys from seeds, decapsulation with implicit rejection,
encapsulation with the modulus check) and every SipHash-2-4 vector, with RFC 8032's deterministic signatures, FIPS
180-4's SHA-256 example and the refusal of every vector outside Cerid's profile (other nonce, tag and key lengths,
compressed points, context strings, expanded ML-KEM decapsulation keys).

<a id="key-store"></a>
### The key store

[key_store.hpp](../../engine/foundation/crypto/include/crd/crypto/key_store.hpp) keeps a principal's long-term keys
and the secrets a fleet shares (NET.2, 2026-11-02). Each platform's interface was read first: DPAPI
(`CryptProtectData` and `CryptUnprotectData`, user scope, optional entropy, no prompt), the freedesktop Secret Service
(items in a collection, session algorithms `plain` and `dh-ietf1024-sha256-aes128-cbc-pkcs7`, unlock prompts), the
Keychain and Secure Enclave (P-256 only), TPM 2.0 (ECDSA P-256/P-384, sealing, NV counters), the Android Keystore and
PIV tokens of the YubiKey class (ECDSA P-256/P-384, Ed25519 on recent firmware). No device holds ML-DSA, every one
holds ECDSA. The decisions (numbered for the tests):

- **K1. Private material stays inside.** Signature, agreement and KEM private inputs are generated in the store, or
  imported once (a key made offline), and are used only through `StoredSigner` and the provider key objects the store
  loads (`agreement_key`, `kem_key`); no call reads them out. Secrets (AEAD keys, HKDF secrets such as a fleet's ticket
  and token sealing keys, SipHash keys) are read out (`secret`), since every server of the fleet holds them. Each key
  is named by its NET-STD algorithm identifier; its identifier is `key_id_of` its public key, a secret's HKDF-SHA256 of
  it under "cerid key id", so neither reveals it.
- **K2. One master key, one protector.** A store's 32-byte master key comes from the provider's randomness and is
  guarded by a `KeyProtector` (protect, recover, forget), which the store names in its file and opens only with:
  `Application` protection (the application's own key, a cloud key service, a deployment secret), `Platform` (the
  operating system's per-user vault) or `Hardware` (sealed to a device). `PlatformKeyProtector` is DPAPI on Windows:
  user scope, `CRYPTPROTECT_UI_FORBIDDEN`, its entropy the label "cerid key store master 1" and the store's
  identifier, so a reference recovers only in its own store and only for its user; DPAPI cannot forget. On Linux it is
  the Secret Service (K10), which can, and on Android the Android Keystore (K15), which can too. `TpmKeyProtector` is
  `Hardware` protection (K11 on Windows, K13 on Linux); on macOS the Keychain is the platform protector (K16). On a
  platform without one a protector answers `Unavailable`, and the store is never written unprotected.
- **K3. One sealed file.** A store is a directory created owner-only (`create_private_directory`: mode 0700, or a
  protected DACL with one inheritable entry for the user) holding the file `keys`, a durable save of crd-platform
  (atomic replace, envelope checksums, no older generation kept so an erased key is not kept either), and the lock
  file. The payload is a header (magic, format, store identifier, sequence, protector name, the master key's
  reference, a pending reference, a fresh 32-byte salt) and the body, every generation ordered by name and generation,
  sealed with AES-256-GCM under the key and nonce HKDF-SHA256 derives from the master key and the salt (the
  construction of the session tickets and address tokens), the header its associated data. A file that fails the
  save's checks or the framing is `Damaged`, one that does not authenticate `Forged`, an authentic one that breaks the
  store's rules (order, generations, lengths, identifiers) `Malformed`.
- **K4. Names and generations.** A name is 1 to 64 bytes of `[a-z0-9._-]`, starting with a letter or digit, and
  holds generations 1, 2, ... of one algorithm: only the last may be `Current` (it signs, and a fleet seals with it),
  every earlier one is `Retired` (it opens, decapsulates and verifies, never signs) or `Revoked`. Times are the
  caller's (`now`).
- **K5. Rotation, revocation and destruction.** `rotate` adds the next generation as Current and retires the previous
  one (`rotate_import` takes a fleet's next secret). `revoke` erases a generation's private material and keeps its
  public key and identifier, so a revocation can name it; revoking the Current generation leaves the name without one
  until it rotates. `destroy` removes a name. Both replace the master key when the protector can forget
  (`forgets()`): the store is saved under the new key with the old reference pending, the old key forgotten, then
  the pending reference cleared, and an interrupted replacement is completed by the next change before anything else.
  An earlier copy of the store file then no longer opens. A protector that cannot forget (DPAPI) cannot give that
  guarantee and says so. `erase` ends a whole store: under the lock its newest save's master keys (a pending one too)
  are forgotten first, so a file that cannot be removed no longer opens either, then the file is removed and the store
  closed; the directory and its lock file stay for `create`.
- **K6. Writers.** Each change takes the store's lock (`FileLock`: LockFileEx, flock), reads the newest save, applies
  itself to it and replaces the file, so writers in several processes never lose one another's changes. An open store
  refuses a save older than the one it holds (`Replayed`) or another store put in its place (`Forged`). Lookups and
  loads are read-only and run on several threads at once.
- **K7. Secrets in memory.** The master key and every private input are zeroed when an entry, a read snapshot or the
  store is released; the plaintext body is laid out in place in the save's buffer, sealed there and the buffer zeroed.
- **K8. Placement.** A key is kept in the sealed file (`Software`) or in a device that signs without releasing it
  (`Hardware`, ECDSA signature keys only: no device holds ML-DSA, agreement or KEM keys for a store). Without a device
  that holds the curve `HardwarePreferred` falls back to the file and `HardwareRequired` is `Unsupported` (K12). A
  principal's hybrid identity is its ML-DSA key in the file and its ECDSA key in a device. `StoredSigner` hides the
  placement from every signer of a Cerid artefact; `TlsCredential::init(StoredSigner)` binds a software key to the TLS
  stack, and a device key through the provider's private-key method (`SSL_PRIVATE_KEY_METHOD`, K12).
- **K9. Errors.** `NotFound`, `Exists`, `Revoked`, `Unavailable` (no protector service), `Denied` (the protector
  will not recover: another user's or store's reference, a locked vault, a refused prompt), `Damaged` and
  `StorageFailure` (a file that cannot be written, locked or created) joined `CryptoError`.
- **K10. The Secret Service (Linux).** `PlatformKeyProtector` is "secret-service" there, read from the Secret Service
  API 0.2 (`freedesktop.secret-service` in the standards register). libdbus-1 is loaded at run time (`libdbus-1.so.3`
  through crd-platform's `DynamicLibrary`), so nothing links it and a system without it, a session bus or a service
  answers `Unavailable`. Each call opens a private connection (never the process's shared one) and, where a secret
  crosses it, its own `dh-ietf1024-sha256-aes128-cbc-pkcs7` session: provider.hpp's `SecretTransportKey`, which no
  policy can name (it has no algorithm identifier); the service's value must lie in [2, p - 2]. The master key is an
  item of the default collection (made if there is none) with the attributes `xdg:schema`
  "org.cerid.KeyStore.Master", the store's identifier and a random 16-byte handle; the reference is a format byte and
  the handle, so a reference copied into another store, or forgotten, finds nothing (`Denied`), as does a second item
  with its attributes. `forget` deletes the item: this protector forgets (K5's guarantee holds on Linux). A prompt
  belongs to the connection that asked for it, so one call keeps one connection throughout; by default no prompt is
  shown and a locked collection or item is `Denied`. `PlatformKeyProtector(prompt_milliseconds)` lets the service show
  its unlock or confirmation prompt and waits that long for its `Completed` signal; dismissed or unanswered is `Denied`
  (on Windows it only lifts `CRYPTPROTECT_UI_FORBIDDEN`). Every reply's signature is checked before it is read.
  Proven against the pinned gnome-keyring 46.1 (`tools/gnome-keyring-linux-x64`) in a session bus and scratch home of
  their own, unlocked and locked (`secret_service_session.py`, the `crd-crypto-secret-service` CTests).

- **K11. The TPM 2.0 protector (Windows).** `TpmKeyProtector` is "tpm-pcp": the Microsoft Platform Crypto Provider
  (NCrypt), which offers the TPM's asymmetric keys only (no sealing, AES or HMAC key reaches a user through it, probed
  2026-11-03 on this PC's Intel PTT TPM). Each master key gets its own persisted, decrypt-only RSA-2048 key named for
  the store and a random 16-byte handle; RSA-OAEP with SHA-256 wraps the master key under the label "cerid master 1",
  the store's 16-byte identifier and a closing zero byte (a TPM closes a label with a zero byte itself, so the label
  carries one and wrapping and unwrapping agree wherever they run; a TPM takes labels only up to its largest digest, 32
  bytes with SHA-256 alone, and answered `TPM_RC_SIZE` to a 58-byte one). The reference is a format byte, the handle and
  the 256-byte wrapped key; it holds no public key, so the store file alone carries no modulus, but a copy of the user's
  profile does (the provider's key blob, its public half in the clear): against a quantum adversary this protector rests
  on RSA-2048, as DPAPI's blobs and the Secret Service's keyring files rest on their own protection. A changed handle or
  another store's identifier names no key, and a changed wrapped key fails OAEP inside the TPM (the label binds the
  store too): both `Denied`. `forget` deletes the key (`forgets()` is true, so K5 holds on Windows too; the provider
  keeps a key as a blob its TPM wraps, so a profile backup taken before the deletion still holds it). A store under it
  opens only on the machine whose TPM holds the key. `available()` opens the provider and reads its platform type.
  Linux's is K13. Evidence (2026-11-03, [session](../sessions/2026-11-03-net-2-tpm-protector.md)): the TPM cases of
  `test_key_store.cpp` on this PC's Intel PTT TPM (a runner without one skips the hardware case), no TPM key left after
  the run, and a forget that deletes nothing caught.

- **K12. Device keys; the TPM's on Windows.** A `KeyDevice` holds ECDSA P-256 and P-384 keys and signs digests with
  them: `create` (its reference, a handle of at most 64 bytes and never key material, and its public key),
  `sign_digest` (r || s) and `forget`. A store takes one device at `create` or `open`; a `Hardware` entry keeps the
  device's reference in place of a private input, sealed with the rest, and the public key the identifier binds. A
  device that lacks the curve (`Unsupported`) sends a `HardwarePreferred` key to the file and refuses a
  `HardwareRequired` one; any other failure fails the change, so an absent or failing device is never hidden by a
  fallback. A rotation stays in the device; an import never enters it. Revocation, destruction and `erase` delete a
  device key before the save that drops it, so an interruption leaves an entry whose key no longer signs, which
  repeating the change completes, never a revoked key that still signs; a key made for a change whose save fails is
  deleted again. A store opened without its device lists its `Hardware` keys, signs with none (`Unavailable`) and
  refuses every change to them. `DeviceSigner` hashes the message (SHA-256 for P-256, SHA-384 for P-384), has the
  device sign the digest, encodes r || s as P4's DER Ecdsa-Sig-Value and verifies it under the stored public key before
  giving it out, so a device that signs with another key or faults is caught. `TlsCredential::init(StoredSigner)` has
  the device sign the self-signed certificate (the signature algorithm set, the TBSCertificate re-encoded and signed,
  the finished certificate verified under its key) and gives each context its own copy of the signer behind the
  provider's private-key method, so every CertificateVerify is signed in the device. `TpmKeyDevice` is "tpm-pcp": one
  persisted sign-only key per `Hardware` generation through the Platform Crypto Provider, named "Cerid signer" with the
  store's identifier and a random 16-byte handle (the reference: a format byte and the handle), its public key read
  once at creation; each signature opens its own key handle (the provider's handles are not documented as thread safe,
  and the TPM serialises its commands). The provider's user keys answer to any process of the user, as DPAPI does; the
  TPM keeps them from leaving the machine. Linux's is K13; elsewhere it answers `Unavailable`. Evidence
  (2026-11-03, [session](../sessions/2026-11-03-net-2-tpm-signers.md)): the device cases of `test_key_store.cpp` (a
  simulated device on every lane; this PC's Intel PTT TPM holding P-256 and P-384 keys and signing a TLS handshake),
  five source mutations caught, and `crd-fuzz-crypto-key-store`'s restatement and model extended to device keys.

- **K13. The TPM 2.0 on Linux.** `TpmKeyProtector` and `TpmKeyDevice` are "tpm-tss2" there, through the TCG's Enhanced
  System API: libtss2-esys.so.0, libtss2-tctildr.so.0 and libtss2-mu.so.0 are loaded at run time and kept loaded,
  compiled against the headers of the pinned tpm2-tss 4.0.1 (the ESYS 3.0.2 ABI of Ubuntu 24.04), so a system without
  them or without a TPM answers `Unavailable`. `TpmConnection` names the TPM: a TCTI configuration of at most 255 bytes,
  empty for tss2's default order (the kernel's resource manager first); Windows ignores it. Each call opens its own
  TCTI and ESYS context under one process-wide lock, reads `TPM_PT_PERMANENT` and answers `Unavailable` when the owner
  hierarchy has an authorization (so no failed owner authorization ever reaches the dictionary-attack logic: Linux
  leaves it empty, an administrator who sets one opts out), creates the TCG ECC P-256 storage root template
  transiently (one owner seed, one key) and starts an HMAC session salted to it with AES-128-CFB parameter encryption:
  a master key written or read, an index's authorization and a key's authorization cross the bus encrypted (salting to
  a storage root whose certificate is not checked defeats a passive bus observer, not an active interposer). What a
  store keeps lives in an ordinary NV index at a random handle of the owner's range of the TCG handle registry
  (0x01000000 to 0x013FFFFF; another handle on `TPM_RC_NV_DEFINED`, eight attempts; `TPM_RC_NV_SPACE` is
  `StorageFailure`) with `AUTHREAD`, `AUTHWRITE`, `NO_DA` and `WRITEDEFINE`, written once in chunks of
  `TPM_PT_NV_BUFFER_MAX` and write-locked; an index is used only when it is exactly that (SHA-256, no policy, written,
  locked), so another owner's index at a reused handle is `Denied`. The protector's index holds the master key itself:
  `forget` deletes it, and nothing outlives it (unlike K11's profile blob). The device's holds the TPM-wrapped private
  and public areas (tss2's marshalling) of a sign-only ECDSA P-256 or P-384 key it created under the storage root
  (`FIXEDTPM`, `FIXEDPARENT`, `SENSITIVEDATAORIGIN`, `USERWITHAUTH`, `NODA`, `SIGN_ENCRYPT`, ECDSA with the curve's
  hash; a curve absent from `TPM_CAP_ECC_CURVES` is `Unsupported`); a signature reads the blob, checks its public area
  against the template, loads it, signs the digest and flushes it. Every authorization is HMAC-SHA256 under the
  reference's 32 random bytes of a label ("cerid tpm master 1", "cerid tpm signer index 1", "cerid tpm signer key 1")
  and the store's identifier, so another store's identifier derives another value: `TPM_RC_BAD_AUTH`, `Denied`, and
  (`NO_DA`, `NODA`) no dictionary-attack count. A reference is a format byte, the index's handle (in the owner's
  range, or `Denied` unasked) and the secret: 37 bytes. `forget` reads one byte with the derived authorization before
  `TPM2_NV_UndefineSpace` under the owner, so an index that is not this reference's is never deleted (`None`). Each
  call creates the storage root: an ECC key generation in the TPM, the price of keeping no persistent handle (a TPM
  holds few persistent objects, shared by the whole machine). tss2 writes its own warnings to stderr for refusals the
  code expects (a forgotten index, another store's authorization); `TSS2_LOG` silences them, and the protector never
  sets a library's environment. Evidence (2026-11-03, [session](../sessions/2026-11-03-net-2-tpm-linux.md)):
  `crd-crypto-tpm-swtpm` (tests/foundation/crypto/tpm_simulator_session.py) runs every key store case against the
  pinned swtpm 0.7.3 and tss2 libraries (tools/swtpm-linux-x64, scripts/install-swtpm.py), the TPM's protector and
  device cases among them (a TLS handshake and three concurrent signers), then gives the owner hierarchy an
  authorization and finds both `Unavailable`.

- **K14. PKCS #11 tokens.** `Pkcs11KeyDevice` ("pkcs11") holds a store's ECDSA keys in any PKCS #11 token: an HSM, a
  smart card or USB token through its vendor's module, SoftHSM. `Pkcs11Token` names the module (a library path, loaded
  at run time through crd-platform's `DynamicLibrary`), the token's label (exactly one present token must carry it) and
  the user PIN (fixed storage, zeroed with the object; empty only for a token with a protected authentication path).
  crd-crypto compiles against the OASIS Standard's 3.2 headers (`packages/pkcs11`) and calls only the 2.40 function
  list, so modules from 2.20 on answer. A module is initialised once per process (`CKF_OS_LOCKING_OK`; a module already
  initialised by another user in the process is accepted) and never finalised or unloaded. One process-wide lock orders
  every call and each call opens its own session. Login state belongs to the token and the whole application, and
  `C_Logout` in any session logs all of them out, so the device logs the user in only when no session of the process
  has, never logs out, and lets the token close the login with its last session. A PIN is tried once per device: a
  refused one (`CKR_PIN_INCORRECT`, `_INVALID`, `_LEN_RANGE`, `_LOCKED`, `_EXPIRED`) makes every later call through
  that device, and its copies, `Denied` without a login. A token that reports its PIN locked, on its final try or due
  for a change is `Denied` before any login, so the device never spends a token's last attempt. A key is a
  `CKM_EC_KEY_PAIR_GEN` pair: public `CKA_TOKEN`, verify only; private `CKA_TOKEN`, `CKA_PRIVATE`, `CKA_SENSITIVE`, not
  `CKA_EXTRACTABLE`, sign only (no decrypt, unwrap or derive). Its `CKA_ID` is a random 16-byte handle and its
  `CKA_LABEL` is "cerid key store " and the store's identifier in hexadecimal. After generation the private half must
  read back sensitive, never extractable, always sensitive, never extractable since generation and signing; otherwise
  both halves are destroyed and the change is `Denied`. The public key is the DER OCTET STRING of `CKA_EC_POINT` around
  the curve's uncompressed point, every length checked (a token that answers otherwise: `ProviderFailure`, both halves
  destroyed). The reference is a format byte and the handle: 17 bytes. A signature finds the private key by class,
  type, handle, label and curve (`CKA_EC_PARAMS`), so another store's reference or a key of another curve is `Denied`.
  It signs the digest with `CKM_ECDSA` (r || s, its length checked); a key the token makes reauthenticate
  (`CKA_ALWAYS_AUTHENTICATE`) takes the PIN once more as `CKU_CONTEXT_SPECIFIC`. `forget` destroys every object whose
  handle and label both match, so another store's reference deletes nothing. Return values map to `Unsupported` (no
  EC generation or ECDSA, the curve, a template the token refuses), `Denied` (login, a key handle or a function the
  token does not permit), `StorageFailure` (the token is full) and `Unavailable` (no module, no single token of the
  label, a removed or failing device). **The PIV profile** (`Pkcs11Token::piv`, device "pkcs11-piv"): PIV cards
  through Yubico's ykcs11 (read 2026-11-03 and 2026-11-04 in yubico-piv-tool 2.7.3's ykcs11.c, objects.c and
  token.c: `C_GenerateKeyPair` needs the security officer's login, the management key in hexadecimal or the PIN of a
  PIN-protected one, and takes the slot from the first byte of `CKA_ID`, 1 to 25; it ignores labels and usages and
  writes the slot's certificate with the key; `C_DestroyObject` deletes a slot's certificate, never its key; the
  last session closes the login). The token carries the security officer's secret beside the PIN, held and zeroed
  the same way and tried once per device by the same rules (`CKF_SO_PIN_LOCKED`, `_FINAL_TRY`, `_TO_BE_CHANGED`
  first). A key takes the first retired key-management slot (`CKA_ID` 5 to 24, PIV slots 82 to 95) that holds no
  certificate (a token `CKO_CERTIFICATE`; ykcs11's attestation certificates are session objects), since PIV's data
  model pairs every key in use with its certificate; none free is `StorageFailure`, and slots 1 to 4 and 25 are never
  touched. After generation the key must read back made on the token (`CKA_LOCAL`, which this profile and the
  Objects one both require: ykcs11 reports even an imported key sensitive and never extractable) and its point
  well-formed, else the slot is overwritten at once. The reference is a format byte (2), the slot and a 16-byte tag:
  SHA-256 over "cerid key store piv slot", the store's identifier, the slot and the slot's public key. Signing and
  forgetting read the slot's public key and compare the tag in constant time before any login, so another store's
  reference, or a slot another key has since taken, is `Denied` and spends nothing. Forgetting overwrites the slot
  with a P-256 key nobody holds and deletes its certificate, which frees the slot. The card's key can also agree
  keys (a PIV slot's capability, not a template's); the device never asks it to. Evidence (2026-11-04,
  [session](../sessions/2026-11-04-net-2-piv-profile.md)): three cases of `test_key_store.cpp` on a PIV test card
  (`tests/foundation/crypto/piv_module.cpp`, a PKCS #11 module that presents one card as ykcs11 does, its
  cryptography the test's AWS-LC keys) on win-debug, linux-gcc-debug and linux-gcc-asan: the profile's bounds and
  references, slots taken and freed around another application's, a TLS handshake, the store and slot bindings,
  forgetting and reuse, erasure, a full card, and eleven refusals (the security officer's secret refused once and
  never on its final try, a read-only session, no EC generation, a failing or removed card, an imported key, a
  malformed point, a refused PIN, a short signature, a key that asks for the PIN each time); four source mutations
  each caught. The SoftHSM run passes with `CKA_LOCAL` required. A YubiKey 5 against the real ykcs11 is the one
  physical item. Evidence (2026-11-03,
  [session](../sessions/2026-11-03-net-2-pkcs11-device.md)): the PKCS #11 cases of `test_key_store.cpp`. The contract
  case runs on every lane: fields out of range, an absent module, a library that is no PKCS #11 module, every refusal
  before the token. `crd-crypto-pkcs11-softhsm` (tests/foundation/crypto/pkcs11_token_session.py) runs every key store
  case against a fresh token of the pinned SoftHSM 2.6.1 (tools/softhsm-linux-x64, scripts/install-softhsm.py): P-256
  and P-384 keys, a TLS handshake, three concurrent signers, the store and curve bindings, revocation and erasure. The
  token must hold no object afterwards. A wrong PIN is then recorded by OpenSC's pkcs11-spy as exactly one refused
  `C_Login`.
- **K15. The Android Keystore.** `PlatformKeyProtector` and `PlatformKeyDevice` are "android-keystore" on Android
  (2026-11-03, the user's order that NET.2 proves them in the emulator). The Keystore is a Java API, so crd-crypto calls
  it through the application's own Java VM: `JNI_GetCreatedJavaVMs` from libnativehelper (public NDK from API 31,
  loaded at run time), the calling thread attached for the call when it is not and detached after, every local
  reference in the call's frame, every Java exception cleared where it is raised (an `AEADBadTagException`,
  `UnrecoverableKeyException` or `InvalidKeyException` is `Denied`, any other `Unavailable`). A process without a VM (a
  plain executable) answers `Unavailable`. Each master key gets its own non-exportable AES-256-GCM key (encrypt and
  decrypt only, the Keystore choosing every nonce) under the alias "cerid.master." and the store's identifier and a
  random handle in hexadecimal; the associated data is "cerid key store master 1" and the store's identifier. The
  reference is a format byte, the handle, the 12-byte nonce and the 48-byte wrapped key (77 bytes); forgetting deletes
  the alias. A device key is a sign-only ECDSA pair (`DIGEST_NONE`: the store hashes) under "cerid.p256." or
  "cerid.p384.", the store's identifier and a handle, so a key of the other curve or store is never found; its public
  key is read from its X.509 SubjectPublicKeyInfo and its DER signatures become r || s (`ecdsa_public_of_spki`,
  `ecdsa_raw_of`). Keys are made in StrongBox where the device has one (AES and P-256; StrongBox holds no P-384 key)
  and in the TEE when it answers `StrongBoxUnavailableException`. The master key crosses into a Java byte array for one
  call and is overwritten there before it returns. The proof runs where products run: an instrumentation APK (no
  Gradle: the pinned JDK, build-tools and API 31 platform, scripts/android-apk.py) loads the key store case as a JNI
  library in the app's own VM, uid and `untrusted_app` SELinux domain; `app_process` from a shell would run as shell
  or root, which proves keystore2's permissions for the wrong caller (the crd-crypto-keystore-app CTest).
- **K16. The Keychain and the Secure Enclave (macOS).** `PlatformKeyProtector` is "keychain" on macOS (2026-11-03, the
  user's order that NET.2 proves it on GitHub's macOS runners): Security.framework's item interface (C over
  CoreFoundation, no Objective-C). Each master key is a generic password item of the service "org.cerid.KeyStore.Master"
  whose account is "cerid.master.", the store's identifier and a random 16-byte handle in hexadecimal, accessible only
  while the Mac is unlocked and never in a backup or on another device (`WhenUnlockedThisDeviceOnly`). It goes into the
  data-protection keychain when the process holds that keychain's entitlement (a signed application) and into the user's
  default file keychain otherwise (an unsigned tool or test, told apart by `errSecMissingEntitlement`); the reference is
  the format byte that names which (1 the file keychain, 2 the data-protection one) and the handle, so `recover` and
  `forget` ask the keychain that holds it, and a reference of another store or handle finds nothing (`Denied`). `forget`
  deletes the item (`forgets()` is true). By default no prompt is shown: a locked file keychain asks for its password
  whatever `kSecUseAuthenticationUI` says (the macOS lane hung on it, 2026-11-04), so a file-keychain lookup searches
  only the unlocked keychains of the user domain's search list and an item is added only while the default keychain is
  unlocked (a locked one is `Denied`; `forget` that finds nothing while a locked keychain was left out is `Denied` too,
  never None, or K5 would drop a reference whose key survives), and queries carry `kSecUseAuthenticationUIFail` (another
  application's item is `Denied`). `PlatformKeyProtector(prompt_milliseconds)` lets the Keychain show its unlock or
  access prompt; the Keychain offers no bound, so the call waits for the user's answer. No keychain (a daemon without a
  user session, a default keychain whose file is gone) is `Unavailable`. `PlatformKeyDevice` is "secure-enclave": a
  permanent P-256 key of the data-protection keychain made in the enclave (`kSecAttrTokenIDSecureEnclave`, usable for
  signing only while the Mac is unlocked) under the application tag "cerid.p256.", the store's identifier and a handle
  (the reference: format byte 2 and the handle); it signs digests (`ECDSASignatureDigestX962SHA256`, DER to r || s) and
  forgetting deletes the key. The enclave holds P-256 alone, so P-384 is `Unsupported` (K12: a `HardwarePreferred` P-384
  key goes to the file). `available()` makes an ephemeral enclave key. Proof: the macOS runner lane (`macos-x64-debug`)
  runs the vault cases in a scratch keychain that is the user's default and only one for the run, unlocked, seeded then
  locked, and with its file gone (keychain_session.py, the crd-crypto-keychain CTests). A virtual machine has no enclave
  and an unsigned test keeps no enclave key, so the enclave's own keys need a real Mac with Apple silicon or a T2 chip
  and a test signed with a keychain entitlement: the one physical item, named once.

Evidence (2026-11-02, [session](../sessions/2026-11-02-net-2-key-store.md)): `test_key_store.cpp` (12 cases: every kind
of key through its whole life, every refusal, every changed byte of a store, an older and a substituted store, writers
in four threads, DPAPI on Windows, a TLS credential from a stored signer), `test_private_directory.cpp` and
`crd-fuzz-crypto-key-store` (a sealed body and a raw payload against restatements of K3, changes against a model of
K4 and K5), on win-debug, linux-gcc-debug and linux-gcc-asan, with seven source mutations each caught.

<a id="tls-13-profile"></a>
### The TLS 1.3 profile

TLS 1.3 is RFC 9846, which obsoletes RFC 8446 and keeps its version and wire format (`tls.v13`; the
[full re-research](../research/2026-11-01-tls-13-rfc-9846-re-research.md#delta) of 2026-11-01 maps each change). The
provider implements it; NET.2's conformance tests prove each point below of every allowed provider and of Cerid's own
record layers, never by trust:

- **TLS 1.3 only.** No Cerid endpoint negotiates an earlier version; a ClientHello without TLS 1.3 is refused with
  `protocol_version`.
- **Fresh key shares.** Every connection generates its own share, the ML-KEM half of a hybrid share included; a
  peer that reuses one is tolerated (RFC 8446 allowed it), never relied on.
- **Key usage limits.** Every record layer Cerid runs (TLS records, QUIC packets under RFC 9001's confidentiality and
  integrity limits, and the authenticated raw UDP path) counts the records protected under each key and updates the
  key before the limit (for AES-GCM, 2^24.5 full-size records); 0-RTT data, which cannot be rekeyed, stays below it.
  A receiver never enforces its peer's limit.
- **Key updates.** The epoch never exceeds 2^48-1; a sender has at most one `update_requested` outstanding; a
  KeyUpdate is protected with the old keys, and records under the new keys are accepted only after it. A key update
  is also where a session adopts a new policy generation ([agility](#agility)), so swaps count in the same epoch.
- **Tickets.** A client without a ticket store ignores NewSessionTicket; a server issues a new ticket with every
  connection; a client never reuses a ticket and never offers one across connections meant to be uncorrelated (T07,
  T15). External PSK identity labels are random; a PSK is shared by one client and one server only, or through an
  importer (RFC 9258).
- **Alerts.** `user_canceled` is followed by `close_notify`. Toward a peer not yet authenticated, a server answers
  with `general_error` where a specific alert would reveal whether an identity or capability exists; a PSK-only
  server treats an unknown identity and a wrong binder alike. Authenticated peers receive the specific alert.
- **Raw public keys and pinned credentials** are bound out of band; the server checks that `server_name` names its
  identity, or both sides use `external_id_hash` (RFC 8844), against misbinding.
- **GREASE.** Every build's ClientHello carries RFC 8701's reserved values (`ietf.grease`), chosen per connection, in
  its cipher suites, supported groups, supported versions and key shares and as two extensions; a ClientHello sent
  again after a HelloRetryRequest keeps them, and a server ignores them and never negotiates one.
- **Registered values.** Groups, signature schemes and extensions are the register's codepoints, with IANA's
  "Recommended" value recorded ([registers](registers.md#recommended-column)); a discouraged ("D") codepoint is never
  accepted. ML-DSA certificates sign with the `mldsa44`/`mldsa65`/`mldsa87` schemes (`tls.ml-dsa`); NET.2 decides
  the classical companion (a dual certificate, or a composite scheme once one is registered).

<a id="protocol-model"></a>
### The protocol model

NET.2's model clause: Tamarin models of Cerid's sessions in
[tests/foundation/crypto/model](../../tests/foundation/crypto/model), proven in CI by
[check-protocol-model.py](../../scripts/check-protocol-model.py) with the pinned Tamarin 1.12.0 and Maude 3.5.1
(`tools/tamarin-linux-x64`, scripts/install-tamarin.py; the `crd-crypto-protocol-model` CTest on the
linux-gcc-public-checks lane). Every lemma a model holds is listed in the checker and must verify; a wellformedness
warning, an incomplete or falsified proof, a lemma added or removed unlisted, or a design anchor the model cites that
no longer exists fails the check.

- **The full handshake** (`tls_handshake.spthy`): the hybrid group with its classical companion (S3), keys pinned by
  name and mutual authentication (S4, S5), ephemeral compromise split into a classical (X25519) and a post-quantum
  (ML-KEM) break. Proven: the handshake completes; stripping the hybrid share cannot downgrade a client to the
  classical group with an honest server; injective agreement on the handshake secret and group both ways; the
  handshake secret and both traffic secrets stay secret unless the peer's key was revealed before the handshake ended
  (forward secrecy) or both kinds of key exchange are broken (the hybrid guarantee).
- **The traffic key epochs** (`tls_key_update.spthy`, S7): one direction's chain from a traffic secret the handshake
  model proves secret, records under the current key at their sequence number, KeyUpdates under the old key, and
  either end's current key revealed at any time. The chain is unbounded: epoch e's key is a private `chain(root, e)`
  and the adversary's one computation over it is HKDF-Expand-Label's step from a key it holds to the next, so the
  induction runs over epochs (natural numbers). Proven for chains of any length: forward security of the updates (a
  key leaks only by its own or an earlier key's reveal), records and KeyUpdates accepted only as sent at their epoch
  and sequence number unless their key or an earlier one was revealed, and, as the guarantee's bound, no healing
  after a compromise. That a record is accepted once is the adversarial-bytes test's (test_tls.cpp: a replayed,
  reordered or earlier-key record fails).
- **Resumption and early data** (`tls_resumption.spthy`, S9, S16, S17): tickets sealed under a ticket key with a
  fresh salt and sent under the session's traffic key, a client store that hands each ticket out once, psk_dhe_ke
  resumption with the binder and early data, the server's single-use ticket filter, and reveals of the ticket key,
  either end's session state and either key share at any time. Proven: a PSK becomes known only after its ticket key
  or issuing session was revealed; a server accepts the same early data at most once unless its ticket key was
  revealed (a session reveal allows no replay); early data is accepted only as its client sent it and stays secret
  unless its PSK leaked; injective agreement on the resumed handshake secret both ways (the server's side also
  allows a broken key exchange: Tamarin did not terminate without that disjunct, which an attack needs together with
  the PSK); both resumed traffic secrets are forward secret; and, as the bound, a ticket key revealed after the early
  data was sent exposes it. One link of the chain is modelled: a resumed session issues tickets by the same rule, and
  its traffic secret lemmas give its master secret the guarantee the link assumes of a full session's, so the chain
  composes (Tamarin's unrolled chain did not terminate).
- **Address validation** (`quic_address_validation.spthy`, S13, S16): addresses an adversary can send to from any
  claimed source but read only where it owns the path, a fleet's token keys with rotation (the newest seals, the one
  before it opens) and reveals, Retry and NEW_TOKEN tokens with their associated data as `token_associated` builds
  it, validation by a token or by the handshake, NEW_TOKEN tokens published, and the single-use filter. Proven: an
  address is validated only after a datagram the server sent there reached the client there, unless the adversary
  owns that path or a token key leaked (no amplification toward a spoofed address); each kind is accepted only with
  the kind, version, address and, for Retry, port and connection IDs it was minted for; a NEW_TOKEN token is accepted
  once; a token from before the last rotation opens and one from before the last two never does; and, as the bound,
  a replayed Retry token is accepted again within its binding. Time (lifetimes, skew) and unlinkability are
  test_quic_token.cpp's.
- **The binding to the code** is [state learning](#state-learning): the implementation's machine, learned, holds the
  lemmas' trace properties.

<a id="state-learning"></a>
### State learning

The models prove the protocol; state learning proves that the code runs the protocol the models describe (protocol
state fuzzing: de Ruiter and Poll, USENIX Security 2015; Fiterau-Brostean et al. for SSH and DTLS).
[check-state-machine.py](../../scripts/check-state-machine.py) learns each end's `TlsSession` as a Mealy machine
through `crd-crypto-tls-sul` (tests/foundation/crypto/state), a system under learning that maps abstract inputs onto
a real session (the subject) and an honest peer of crd-crypto's, and their outcomes onto abstract outputs.

- **The alphabet.** What the subject sends reaches the peer; what the peer sends waits in a queue the learner drives:
  `deliver` it, `drop` it, `replay` the last delivery. The other inputs are each end's calls: data, a key update with
  and without a request, close. The subject's update bound is 3, so the bound is part of the machine. An output is the
  call's result, both ends' states (a failed end with the alert it sent) and what the step caused: data read, a
  KeyUpdate received, an update made by the session itself. Forged handshake messages are outside this alphabet; the
  fuzz harness and the adversarial-bytes tests carry them.
- **Learning.** L* for Mealy machines with Rivest and Schapire's counterexample analysis, the W-method with one extra
  state as the equivalence oracle (exact against every machine of at most one more state) and 2000 seeded random words
  beside it; every answer is cached in a trie, a sample is asked again outside the cache, and a different answer is a
  failure (a nondeterministic system is never learned). Each query starts fresh sessions, so copies of the SUL
  (`--jobs`, four in the CTest) share every batch, and the queries go in from a writer thread while the answers are
  read, whatever the pipes' buffers.
- **The reviewed machine.** Each end's learned machine is committed (`tls_server.mealy`, `tls_client.mealy`) after
  review; a learned machine that differs fails with the shortest input word that tells the two apart, so every change
  of behaviour is reviewed before `--write` accepts it.
- **The properties**, run as monitors over the product of the learned machine and the monitor, each violation with its
  shortest witness: `records_authentic` (record_authentic, update_authentic: data and KeyUpdates are accepted only
  from a delivery in order, never from a replay or after a drop, and no data before the handshake ends),
  `handshake_in_order` (handshake_completes and agreement: established only by the peer's flights in order),
  `terminal` (a failed session keeps its alert; a closed one never reopens or reads), `update_bound` (fewer own updates
  than the bound) and `requests_answered` (updates_complete: a requested update is answered, nothing else updates by
  itself, and an end asks again only after its request was answered, RFC 9846 section 4.7.3).

Evidence: the `crd-crypto-state-learning` CTest (every desktop lane); the learner's own tests in
test-repository-tools.py (random machines learned exactly, a combination lock found only within the W-method's bound,
nondeterminism and malformed files refused, each property's violation found with its shortest witness).

<a id="tls-sessions"></a>
### TLS sessions

[tls.hpp](../../engine/foundation/crypto/include/crd/crypto/tls.hpp) runs TLS 1.3 over the provider's TLS stack
(AWS-LC's libssl, linked privately into `crd-crypto` beside libcrypto; NET.2, 2026-11-01). Decisions (numbered for the
tests):

- **S1. Sans-I/O.** A `TlsSession` is fed the bytes its transport received (`receive`) and hands back the bytes to send
  (`pending`, `take`); it never sees a socket, so TCP, QUIC's crypto stream, NET-SIM's virtual sockets and a session in
  the same process drive it alike. At most `kTlsMaxBufferedBytes` (64 KiB) of received and of outgoing bytes wait in a
  session; more is `Full` with nothing taken (bounded admission's per-session share).
- **S2. Contexts and sessions.** A `TlsContext` is built once from a `TlsConfig` and is read-only, serving sessions on
  any thread; each session copies the settings its callbacks read (pins, accepted signature algorithms, the server
  name), so clearing a context never strands a live session.
- **S3. Algorithms by identifier.** Groups, the peer's signature algorithms and AEADs are `AlgorithmId`s the provider
  implements, checked by class before the provider sees them and mapped to the register's TLS codepoints. The
  server's group order decides; a client shares its first group and its first group of the other kind (post-quantum
  or classical), and a server whose preferred group has no share sends a HelloRetryRequest, so a hybrid group both
  sides hold is never traded for a classical one. The AEAD is the client's first one the server accepts, or
  ChaCha20-Poly1305 for a server without AES instructions (the provider's rule); `tls_aead_preference()` orders a
  client's AEADs by its CPU.
- **S4. Pinned keys, not authorities.** A peer is accepted when the SHA-256 of its certificate's public key in the
  provider interface's encoding (`key_id_of`) is pinned and its algorithm accepted; the certificate is the key's
  carrier, and the handshake's CertificateVerify proves possession. A `TlsCredential` issues the self-signed carrier
  for a `SigningKey` (X.509 v3, the serial from the key identifier, the name as DNS subjectAltName and, when it fits
  RFC 5280's 64-character ub-common-name, as common name too, else with an empty subject and a critical subjectAltName;
  valid from the epoch with no expiry: trust and rotation come from the pins). A client always authenticates its
  server; a server with pins asks every client for a credential (mutual authentication). AWS-LC implements no RFC
  7250 raw public keys, so the carrier certificate stands in for them on the wire.
- **S5. Names and alerts.** A client names the server it expects (`server_name`); a server with a name refuses any
  other with `general_error`, and refuses an unpinned client key with `general_error` too, so an unauthenticated
  client learns neither which names nor which keys exist. Every alert sent and received is reported, as is a
  HelloRetryRequest (read from the ServerHello's random).
- **S6. Limits.** 0-RTT is off unless both ends configure it ([S17](#early-data)): early data carries only
  operations a schema declares idempotent (the TLS 1.3 profile, T07), which the server-authorized message schemas
  bind ([S18](#message-schemas)). `close()` is for an
  established session (a handshake is abandoned with `clear()`). The QUIC integration is [S11](#quic-handshake)
  and its address-validation tokens [S13](#address-validation); Encrypted Client Hello is [S14](#ech); the exporter
  that binds capabilities to sessions is [S15](#capability-tokens).
- **S7. Key usage limits and key updates.** A session counts the records protected under its sending key (the
  provider's write sequence, which a new key resets) and updates the key before `key_update_records()` records: the
  negotiated AEAD's limit (`tls_key_usage_limit`: floor(2^24.5) for AES-GCM, every 64-bit sequence number for
  ChaCha20-Poly1305), or a lower `TlsConfig::key_update_records` of at least 3. Each key keeps room for its own
  KeyUpdate and one alert, so data takes at most `key_update_records() - 2` records; `send()` updates the key between
  records and counts the updates' bytes against the outgoing bound, and a message is sent whole or not at all.
  `update_keys(request_peer)` updates on demand; while a request is outstanding (sent, not yet answered by a peer
  KeyUpdate) a second one updates only the session's own key (RFC 9846 section 4.7.3). The provider answers a peer's
  request by itself; `read()` moves the answer into the outgoing bytes at once when they have room, else ahead of the
  next record or update, and every bound counts it. KeyUpdates are counted each way (`key_updates_sent`,
  `key_updates_received`); a receiver never enforces its peer's limits. The session's own count never passes
  `max_key_updates` (2^48-1, or lower by configuration): an update of its own that would reach it, by `send()` or on
  demand, sends `close_notify` instead and returns `Closed` (the last update is kept for a peer's request, which the
  provider would answer unasked), and an answer that reaches it closes the session after it; the session resumes on a
  new connection.
- **S8. Closure.** The provider can send `close_notify` only after the handshake and no warning alert at all, so a
  Cerid session never sends `user_canceled`: a handshake is abandoned with `clear()`, which RFC 9846 section 6.1
  allows (the alert's `close_notify` rule binds only a sender). A peer's `user_canceled` is ignored (reported in
  `alert_received()`), and its `close_notify`, during the handshake too, makes the session `Closed`, never `Failed`;
  `close()` of a session its peer closed during the handshake answers `Closed` and sends nothing. More than four
  warning alerts in a row fail the session with `unexpected_message` (the provider's bound).
- **S9. Tickets and resumption.** A server issues one ticket with every connection, a resumed one included, and sends it
  with the handshake's last flight (the provider holds a ticket until its server writes, so the session releases it with
  a zero-length write). The context's ticket method seals it, not the provider's built-in keys (which rotate inside one
  process and cannot be shared): the ticket key's 16-byte name (HKDF-SHA256 of the key with an empty salt, expanded
  under "cerid tls 1.3 ticket name"), a random 32-byte salt, then the provider's serialized session sealed with
  AES-256-GCM under the key and nonce HKDF-SHA256 derives from the ticket key and that salt ("cerid tls 1.3 ticket
  seal"). Every derived key seals one ticket, so no count of tickets has to be shared across the servers of a fleet; the
  name only selects the key. Servers given the same `ticket_key` resume each other's tickets; a rotation keeps the
  former key as `previous_ticket_key`, which opens and never seals; a server without a key draws one at `init()` that
  only its context opens. A ticket under an unknown name, too short or forged is ignored and the handshake runs in full;
  only a provider failure fails it. A server keeps no session cache, so no unauthenticated peer fills its memory.
  Tickets live `ticket_lifetime` (two days unless configured, at most seven: RFC 9846 section 4.6.1); a resumption's
  ticket keeps the longer of its remaining lifetime and the configured one, and never outlives the seven days after the
  full handshake that authenticated the peer (the provider's non-renewable authentication timeout). A client keeps each
  ticket for the lifetime its server states.

  A client session started with a `TlsTicketStore` hands it every ticket it reads, serialized, with its context's
  `TlsBinding`, and takes one when it starts: the store hands a ticket out once (single use, T07), and the session
  offers it only when it parses as a TLS 1.3 session of this binding that has not expired; anything else is dropped
  and the handshake runs in full. Without a store a client offers nothing and ignores NewSessionTicket. The caller keeps
  one store per correlation domain, so connections meant to be uncorrelated share no ticket (T15). The binding is the
  SHA-256 of the role, the server name in lower case, the own key, the pins and the accepted signature algorithms
  (sets), and it is the provider's session ID context, which both ends check: a server whose pins, name, credential or
  algorithms changed resumes no ticket it issued before, so a client key no longer pinned authenticates in full and is
  refused (`general_error`), and another credential never answers for the key a ticket proved. Resumption is
  psk_dhe_ke only: a fresh key share and the same group negotiation (a HelloRetryRequest included, the ticket offered
  again with a new binder), so a hybrid group both sides hold is kept. A resumed session reports `resumed()`, its group
  and AEAD and the peer key the ticket's handshake proved; it takes the round trips of a full handshake, and its
  server's flight carries no Certificate or CertificateVerify (over 8,000 bytes fewer with an ML-DSA-65 key).
- <a id="certificate-compression"></a>**S10. Certificate compression** (RFC 8879, `tls.certificate-compression`). A
  client decodes its server's Certificate compressed with zstd or zlib (`TlsConfig::certificate_compression`, offered
  in that order by default); a server may compress its own with them. The codecs are the engine's (crd-compression:
  the pinned zstd, the engine's own zlib); brotli is not offered, since the engine has no brotli codec. A server makes
  its Certificate message once at `init()` (an empty request context and one entry without extensions, the bytes the
  provider writes for the credential), compresses it with each algorithm it may use (zstd at its highest level) and
  keeps a form only when its CompressedCertificate (the form and 8 bytes of header) is smaller than the plain message;
  the kept forms, smallest first, live in the provider context and are copied into each handshake, so no handshake
  compresses and a client never receives a form larger than the plain message. A client decodes into a buffer of
  exactly the claimed length: a claim above `kTlsMaxCertificateBytes` (64 KiB, the limit a plain Certificate has too,
  RFC 8879 section 5) is refused by the provider, a zlib claim DEFLATE's 1032:1 cannot reach before anything is
  reserved (one 3-byte zstd block header already reaches the bound), and a decoding of any other length, a corrupt frame
  and a wrong Adler-32 fail the handshake; any valid form is accepted, even one larger than the plain message. The
  provider answers a refused form with `decode_error` where RFC 8879 section 4 names `bad_certificate` (its alert, not
  Cerid's choice; the handshake fails either way). The provider's server never asks for a client's Certificate
  compressed, so clients compress nothing. `certificate_compression()` reports the algorithm a session sent or
  received (0 for a plain Certificate and a resumption). An empty list turns compression off, for a context whose
  record padding must not depend on the credential (RFC 8879 section 5). Measured (the server's first flight,
  ServerHello to Finished, the client offering both against offering none): Ed25519 1,651 to 1,612 bytes (zlib),
  ML-DSA-44 7,668 to 7,615, ML-DSA-65 10,086 to 10,044 and ML-DSA-87 13,362 to 13,297 (zstd), ECDSA P-256 and P-384 by
  zlib. A pinned
  carrier saves tens of bytes: its key and signature are random and only the names and the DER structure compress. So
  certificate compression does not bring a post-quantum flight under QUIC's amplification limit (three times the
  client's bytes); address-validation tokens and resumption do, and are measured with the QUIC integration.

Evidence: `test_tls.cpp` (every group and signature algorithm, each key share read off the wire and checked against
its group's layout with the provider's own X25519, ECDH and ML-KEM modulus check, the hellos' GREASE values read off
the wire, HelloRetryRequest, pins both ways, names, alerts, bounds, close_notify, key updates under record budgets, on
demand, with one request outstanding and at the update bound, a peer's `user_canceled` and `close_notify` during the
handshake, tickets and resumption (one ticket per connection, single use, the wire's pre_shared_key and
psk_key_exchange_modes and the ticket format, bindings, a careless store, a fleet's shared key and its rotation, a
drawn key, another credential, a client no longer pinned, tickets changed at rest in each field and past their
lifetime, the lifetime a client keeps, a HelloRetryRequest), certificate compression (the offer read off the
ClientHello, the forms and flight sizes per signature algorithm, the algorithm both ends allow, none, a resumption,
the bounded decoder, and a server of the provider's own stack sending a valid form larger than the message, a form of
another length, one that is no zstd frame and one with a wrong Adler-32), credentials named up to 253 bytes,
adversarial records, every configuration refusal, one context on four threads), the `crd-fuzz-crypto-tls` target (a
fixed ticket key, a forged ticket in a ClientHello, tickets a client's store hands out, compressed Certificates against
restated claim bounds and Adler-32), and `tls_interop.py` against the pinned OpenSSL (`CRD_BUILD_TLS_VS_OPENSSL`,
Linux; built with the pinned zstd and the system's zlib; since 2026-11-02 the `crd-crypto-tls-interop-openssl` CTest of
the complete-tier `linux-gcc-public-checks` lane, beside the package consumer test that builds an application against
`Cerid::crypto`): every hybrid group both ways, a HelloRetryRequest both ways,
hybrid kept beside a classical share both ways, mutual authentication, an unpinned key refused, a TLS 1.2 client
refused with `protocol_version`, key updates both ways (a Cerid client updating before every record under a
three-record budget, asking for an update and not asking, and an OpenSSL client asking a Cerid server), resumption both
ways across processes, and certificate compression both ways with zstd and with zlib, an end that decodes none, and
OpenSSL servers installing hostile forms (a claim one byte off either way, claims over the bound, an unreachable zlib
claim) and seeded corruptions of real forms; the driver checks the key shares, Cerid's GREASE values and each
compress_certificate offer on the wire and each end's KeyUpdate counts and compressed Certificates against the other's.

<a id="quic-protection"></a>
### QUIC packet protection

[quic.hpp](../../engine/foundation/crypto/include/crd/crypto/quic.hpp) is RFC 9001 section 5 for QUIC versions 1
and 2 (RFC 9369) over the provider interface: HKDF-Expand-Label and the AEAD keys of `provider.hpp`, and for header
protection only the provider's AES block and ChaCha20 stream functions. The handshake decides which secrets exist
([the QUIC handshake](#quic-handshake) of `tls.hpp`); framing, connection IDs and recovery are `crd-net`'s (4.2a).

- **Initial secrets** for the client-chosen Destination Connection ID (0 to 20 bytes) under each version's salt.
- **Packet keys** (`QuicPacketKey`): the AEAD key and IV from a traffic secret with "quic key" and "quic iv"
  ("quicv2 ..." for version 2), the suite named by its AEAD (AES-128-GCM and ChaCha20-Poly1305 with SHA-256,
  AES-256-GCM with SHA-384). A packet is one buffer, the header (associated data, its packet number encoded) then the
  payload and room for the tag, sealed and opened in place under the IV exclusive-or the packet number; a failed
  open zeroes the payload. `update()` derives the next key phase with "quic ku" and leaves the current key intact for
  reordered packets.
- **Usage limits** (RFC 9001 section 6.6) are enforced in code: a key counts what it seals and refuses (`Exhausted`)
  at 2^23 packets for AES-GCM (ChaCha20-Poly1305's limit lies beyond every packet number), or at a lower limit the
  transport sets; `update_due()` turns true at three quarters so a key update completes first.
  `quic_integrity_limit` (2^52 AES-GCM, 2^36 ChaCha20-Poly1305) is counted by the connection across all its keys,
  so a key counts nothing on open and a receiver never enforces its peer's limit.
- **Header protection** (`QuicHeaderKey`, "quic hp", kept across key updates): the mask from AES-ECB or ChaCha20 over
  the 16-byte sample 4 bytes past the packet number's start; a packet too short to sample is `BadLength`, never
  partly protected. Removal reports the packet number's length and truncated value; nothing it exposes (key phase,
  reserved bits) may change connection state before the AEAD opens.
- **Packet numbers**: the encoder's length covers twice the unacknowledged range (RFC 9000 appendix A.2, 0 when no
  4-byte encoding reaches it) and the decoder takes the candidate closest to the expected number within [0, 2^62)
  (appendix A.3).
- **Retry integrity tags**: AES-128-GCM under each version's fixed key and nonce over the pseudo-packet, built on the
  stack; a Retry is at most 1,472 bytes (the UDP payload of a 1,500-byte IPv4 path; a larger one is refused rather than
  given a heap buffer) and its tag is compared in constant time.

Nothing allocates; open, header protection and the Retry functions are read-only and run on several threads, while
init, update and seal take the sender's exclusive access. Evidence: `test_quic.cpp` (RFC 9001 and RFC 9369 appendix A
byte for byte: both Initial secrets, the client's 1,200-byte and the server's Initial packets sealed, protected and read
back, both Retry tags with every bit of the packet and the original connection ID authenticated, the ChaCha20-Poly1305
short header packet and its key update against the "ku" secret; RFC 9000's packet number examples and every window
edge; refusals, limits, a changed byte anywhere in a packet, random round trips in every suite and version, and four
threads on one key) and the `crd-fuzz-crypto-quic` target (header protection refused exactly when unsampleable and
restored by a round trip, an opened packet re-sealing to its input, Retry verdicts against the computed tag, packet
numbers against a restatement of appendix A.3, and seeds whose verdicts the harness checks).

<a id="quic-handshake"></a>
### The TLS handshake over QUIC

`QuicHandshake` ([tls.hpp](../../engine/foundation/crypto/include/crd/crypto/tls.hpp)) runs the TLS 1.3 handshake of
the same contexts over QUIC (RFC 9001 sections 4 and 8, `quic.tls`) through the provider's QUIC method; a stream
session and a QUIC handshake derive from one handshake state, so pins, names, groups and HelloRetryRequest, tickets,
certificate compression and every provider callback are shared code. Decisions:

- **S11. The QUIC handshake.** Sans-I/O as S1: `provide(level, bytes)` takes the CRYPTO data the transport received
  at an encryption level, in order (the transport reassembles CRYPTO frames by offset), and `pending(level)` and
  `take(level, ...)` hand back the CRYPTO data to send per level, at most `kTlsMaxBufferedBytes` across the levels (a
  flight beyond it fails the handshake). The levels carrying CRYPTO data are Initial, Handshake and Application; the
  Early level carries none and has the client's 0-RTT keys only ([S17](#early-data)). Each level's secret of each side (`has_keys`) becomes the `QuicPacketKey`
  and `QuicHeaderKey` of the connection's version through `derive_keys`, once: the secret is zeroed as it is handed
  out, so no raw secret leaves `crd-crypto`, and `QuicPacketKey::update` derives every later key phase; Initial keys
  are `quic_initial_secret`'s. A level's write secret comes before the peer's read secret, so a packet can always be
  acknowledged at its own level, and a server's Application write secret comes before its client's Finished
  (half-RTT; the client is not yet authenticated). The transport parameters (1 to `kQuicMaxTransportParameterBytes`,
  the connection's own) are set at `init()` and travel in `quic_transport_parameters` (57, never the drafts' 0xffa5);
  `peer_transport_parameters()` gives the peer's as received, and their encoding and checks are the transport's
  ([4.2a](../ROADMAP.md#slice-4.2a)); a hello without them fails with `missing_extension`. Data at a level the
  handshake does not read now fails it without an alert (the transport's PROTOCOL_VIOLATION); data past the level's
  `receive_limit()` (at least 4096 bytes, RFC 9000 section 7.5) is `Full` with nothing taken (CRYPTO_BUFFER_EXCEEDED).
  A sent alert is reported with the level it was written at (`alert_level`); the transport closes with CRYPTO_ERROR,
  `quic_crypto_error(alert)` = 0x0100 plus the alert, at that level and, before the handshake is confirmed, at the
  lower levels its peer may still read only (RFC 9000 section 10.2.3). There is no TLS KeyUpdate in QUIC (RFC 9001
  section 6): a peer's fails the handshake with `unexpected_message`, and stream-only calls (`send`, `read`, `close`,
  `update_keys`) do not exist on a QUIC handshake. A server's NewSessionTicket goes out at the Application level with
  its last flight (the provider flushes it), and a client provides it there after the handshake. Tickets are kept and
  offered under a QUIC binding (SHA-256 of "cerid quic binding" and the context's binding), which is also the session
  ID context, so tickets of a context's stream sessions and QUIC handshakes never meet (the provider would not resume
  one on the other transport).
- **S12. Application protocols** (RFC 7301, `tls.alpn`). `TlsConfig::application_protocols` (at most
  `kTlsMaxProtocols`, each 1 to 255 bytes and listed once, at most `kTlsMaxProtocolListBytes` on the wire) is a
  client's offer in its order and a server's list in its preference; the server selects its first protocol that the
  client offers (section 3.2). With protocols on either end the two agree or the handshake fails with
  `no_application_protocol` (120) and `PeerRefused`: a server refuses a client that offers none or none of its own, and
  a client refuses a server that selects none (over a stream, after its Finished, so the server reads the alert). A
  QUIC handshake needs at least one (RFC 9001 section 8.1). `application_protocol()` reports the agreement. Like the
  extension itself, a ticket does not bind the protocol: every handshake negotiates it afresh. The game and project
  channels of D3 are separate protocol identifiers.

Measured (CRYPTO bytes, X25519MLKEM768, the server's Initial and Handshake data): the ClientHello is 1,450 bytes, so
with its packet header and tag it exceeds the 1,200-byte minimum Initial datagram and needs two Initial packets, the
transport's to send (4.2a); a full server flight is 1,580 bytes with an Ed25519 key, 1,648 and 1,746 with ECDSA
P-256 and P-384, and 7,580, 10,010 and 13,267 with ML-DSA-44, -65 and -87 (compressed certificates); a resumed one is
1,259 bytes after a 1,704-byte ClientHello. A server sends at most three times what its client sent before it
validates the client's address: with the two Initial datagrams a hybrid ClientHello takes, at least 7,200 bytes, or
8,832 when both fill a 1,500-byte path. Every classical flight and every resumption fits in one round trip; an ML-DSA
flight does not fit two minimum datagrams' limit, and ML-DSA-65 and -87 not even two full ones', so a post-quantum
server validates its client's address first ([address-validation tokens](#address-validation), measured there in
round trips) or resumes.

Evidence: `test_quic_handshake.cpp` (every group and AEAD, every signature algorithm with mutual authentication, each
level's keys opening the other end's packets in both versions; the levels each message and secret arrives at; a
HelloRetryRequest at the Initial level; unpinned keys refused with their alerts at their levels; application protocols
over QUIC and over a stream, agreed, refused both ways and required; a ClientHello without transport parameters; the
flights against the amplification limit; tickets under the QUIC binding that never cross transports; a TLS
KeyUpdate, data at levels not read and garbage; the receive limit; refusals; four threads), the `crd-fuzz-crypto-tls`
target's QUIC mode (CRYPTO data per level, never established, no client Application secret, every held secret
derived once), and `tls_interop.py` against OpenSSL's QUIC TLS interface (`SSL_set_quic_tls_cbs`): the hybrid
groups both ways in versions 1 and 2, each of the three cipher suites, a HelloRetryRequest and mutual authentication
both ways, protocol selection and refusal both ways, an unpinned key, resumption and certificate compression both ways,
with the hellos read off the wire and, for each of the four secrets, a packet sealed and a mask made under the keys
each end derives (RFC 9001 section 5 through crd-crypto on one end and OpenSSL's HKDF and ciphers on the other)
compared byte for byte.

<a id="address-validation"></a>
### Address validation tokens

**S13. Address validation tokens** ([quic.hpp](../../engine/foundation/crypto/include/crd/crypto/quic.hpp), RFC
9000 section 8.1). A QUIC server validates a client's address statelessly, before it sends more than three times what
it received (threats T01 to T03): the tokens of a Retry packet and of NEW_TOKEN frames hold everything the server
needs back, sealed under a key the servers of a fleet share. `crd-crypto` mints and checks the tokens
(`QuicTokenKeys`, `ReplayFilter`, `quic_token_kind`); the transport (4.2a) builds the Retry
packet around a token with `quic_retry_tag`, carries tokens in Initial packets and NEW_TOKEN frames, and puts the
claims' original connection ID into `original_destination_connection_id` and the Retry's into
`retry_source_connection_id` (RFC 9000 section 7.3).

- **Format.** One clear byte names the format and the kind (0x11 Retry, 0x12 NEW_TOKEN; section 8.1.1 requires the two
  to be told apart, and the clear kind decides, before anything is authenticated, between closing with INVALID_TOKEN
  for a Retry token that does not validate, section 8.1.2, and proceeding as without a token for any other, section
  8.1.3), then the sealing key's 4-byte public name, a 16-byte random salt (128 bits of entropy, section 8.1.4, and
  what makes every token unique, section 8.1.3), then the sealed claims (the issue time, 8 bytes, and a Retry token's
  original Destination Connection ID with its length) and the 16-byte AEAD tag: 45 bytes for a NEW_TOKEN token and 46
  plus the original connection ID for a Retry token (54 for an 8-byte ID, at most 66).
- **Sealing.** Each token is sealed with AES-256-GCM under its own key and nonce, HKDF-SHA256 of the fleet key
  salted with the token's salt (the construction of TLS tickets, decision S9, shared with them through
  `provider_internal`'s sealing keys). A random nonce under one long-lived key would bound a fleet to 2^32 tokens a
  key it cannot count across servers; a derived key seals one token, so the servers share no count and no nonce ever
  repeats. The cost is three HMAC-SHA256 computations and one AES key schedule per token, the same as a ticket's.
- **Binding.** The associated data is the clear bytes, the QUIC version (a client uses a token with the version it
  came from, section 8.1.3) and the client's IP address; a Retry token also binds the UDP port and both connection IDs
  of the client's next Initial: the Retry's Source Connection ID, now its Destination, and the client's own Source,
  which it may not change (section 17.2.5.2). A NEW_TOKEN token binds no port (section 8.1.3: it changes between
  connections) and no connection ID. Nothing linkable is readable: the address and the original connection ID are
  sealed or only authenticated (section 8.1.3).
- **Time.** Tokens carry the fleet's clock (Unix seconds, passed in; no clock is read here). A Retry token is accepted
  for 30 seconds (a client repeats it in every Initial, and four retransmissions from a one-second probe timeout fit),
  a NEW_TOKEN token for a configured lifetime (one day unless set, at most seven), each from 10 seconds before it was
  issued (servers' clocks differ); outside that it is `Expired`.
- **Rotation.** The keys hold a sealing key and the one before the last rotation, which only opens: a fleet rotates
  every server to the same next key, and tokens issued under the previous one stay valid until they expire. A token
  under any other key, like any change to a token or anything it is bound to, is `Forged`: a server never tells a
  stale key from a forgery.
- **Replay.** A NEW_TOKEN token is accepted once (section 8.1.4) when the server checks it against a `ReplayFilter`
  ([S16](#anti-replay)): a split-block Bloom filter (one cache-line block a token, one bit in each of its eight 64-bit
  words, 16 bits a token) indexed by the token's authenticated random salt, so no keyed hash is needed and only valid
  tokens enter it. Four slots by issue period: the last, this and the next period (a token may come from the future by
  the clock skew) and the one after, which is cleared before it begins. A false positive (about 0.1% at capacity) only
  costs its client the validation; one token checked on two threads at the same instant may be accepted by both, and a
  check after either refuses it. A Retry token is limited by its 30-second lifetime and its port and connection ID
  binding.

Measured with real handshakes (`test_quic_handshake.cpp`, X25519MLKEM768, the flights packed into the Initial and
Handshake packets and 1,200-byte datagrams a transport sends, 8-byte connection IDs, RFC 9002's 12,000-byte initial
window): the client's first flight is two datagrams (2,400 bytes, so 7,200 bytes may come back unvalidated), with a
Retry token or a NEW_TOKEN token as well. A Retry packet is 93 bytes (its 54-byte token), one datagram well inside the
3,600 bytes the triggering datagram allows. The server's flight is 2,400 bytes with a classical key and 7,963, 10,484
and 13,910 bytes with ML-DSA-44, -65 and -87. Round trips to the server's last handshake byte:

| Server key | Unvalidated | After a Retry | With a NEW_TOKEN token |
| --- | --- | --- | --- |
| Ed25519, ECDSA P-256 and P-384 | 1 | 2 | 1 |
| ML-DSA-44 and ML-DSA-65 | 2 (the amplification limit) | 2 | 1 |
| ML-DSA-87 | 2 (the amplification limit) | 3 (the initial window) | 2 (the initial window) |

A Retry buys a server statelessness under load for one round trip; it never saves one. A NEW_TOKEN token saves the
post-quantum handshakes the round trip the amplification limit costs them, up to ML-DSA-65; ML-DSA-87's flight passes
the initial congestion window itself, which is the transport's to size (4.2a).

Evidence: `test_quic_token.cpp` (both kinds bound to exactly their address, port, connection IDs, version and kind;
every changed bit and every other length; the lifetimes and the skew at their edges and the clock's extremes; a
fleet's shared key and two rotations; every refusal; 512 unique tokens with nothing readable; single use, periods and
slot reuse, a 2^18-token filter's false positives, 55 and 44 in 52,428 probes on two runs; four threads), the round
trips above, the `crd-fuzz-crypto-quic` token mode (the verdict of every input against the format restated over the
provider's HKDF and AEAD; seeds sealed by the restatement, each refused one traced to its reason), and nine source
mutations, each caught. A token is the server's own: no peer reads one, so interoperability is the Retry packet's
(the transport's, 4.2a, against the peers NET.5 names).

<a id="ech"></a>
### Encrypted Client Hello

**S14. Encrypted Client Hello** ([tls.hpp](../../engine/foundation/crypto/include/crd/crypto/tls.hpp), RFC 9849,
`tls.ech`; threat T15). A client encrypts its true ClientHello to its server's ECH key, so the server name, the
tickets it offers and its credential cross the wire only inside it; the outer ClientHello names the configuration's
public name. The provider runs the protocol (AWS-LC's ECH, shared mode: one server decrypts and serves); Cerid
decides who holds which key, what a client may send, and what a rejection lets it do.

- **Keys.** A `TlsEchKey` is a DHKEM(X25519, HKDF-SHA256) private key (RFC 9180) and the ECHConfig that publishes it:
  version 0xfe0d, a config_id, HKDF-SHA256 with AES-128-GCM or ChaCha20-Poly1305 (the client picks by its CPU), a
  maximum_name_length and the public name, a DNS name that no IPv4 parser reads as an address (section 6.1.7).
  `tls_ech_config_list` makes the ECHConfigList a service publishes (its DNS HTTPS record, RFC 9848, or Cerid's
  service discovery). Servers of a fleet share the private key, as they share a ticket key.
- **Rotation.** A server context holds its current keys, which it sends as retry configurations, and the keys before
  its last rotation, which it still decrypts with and no longer sends (RFC 9849 section 4.1); at most four, with
  distinct config_ids, so the provider tries one key per offer.
- **A client never leaks the name it was told to hide.** A client given a list offers ECH with its first usable
  configuration. The provider proceeds without ECH when none is usable (another KEM, a mandatory extension, an
  IPv4-like public name); Cerid's context refuses a list without a configuration of version 0xfe0d, and its session
  refuses to start (BadConfig, nothing sent) unless the provider reported encrypting an inner ClientHello, which it
  does only when the outer one offers ECH.
- **Rejection.** A server that cannot decrypt an offer (a stale configuration) completes the handshake under the
  public name and sends its retry configurations; the client authenticates that handshake by its pins (Cerid trusts
  pinned keys, not certificate names: the pins are its reference identity for the public name too), sends no
  credential, aborts with `ech_required` and reports `EchRejected` with `ech()`: `Retry` (retry once, with
  `ech_retry_configs()` passed to the next `TlsSession::init` or `QuicHandshake::init`, never stored: section 6.1.6),
  `Disabled` (the server sent no configuration of this version: whether to reconnect without ECH, revealing the name,
  is only the caller's decision) or `Refused` (a retried connection rejected again: the server's configurations
  disagree). A rejection a pinned key does not authenticate is `PeerRefused` and its configurations are never used.
- **The public name is not a destination.** A server with a name answers its keys' public names only for that
  recovery: a handshake that completes under a public name alone (a client without ECH naming it) is refused with
  `general_error`. A rejected client's own Finished ends that way too, behind which its `ech_required` arrives.
- **GREASE.** A client without a list sends a GREASE ECH extension (`ech_grease`, on by default; section 6.2), so its
  hellos look like ECH offers; a server ignores it and serves its own name.
- **Padding.** The provider pads the inner ClientHello's server name to the configuration's maximum_name_length and
  the whole to 32 bytes (section 6.1.3): two names 48 bytes apart give equal hellos under a maximum that covers both.
- **What the outer hello still shows.** The public name, the key shares (compressed into the inner hello by
  ech_outer_extensions) and, from AWS-LC, the application protocols (ALPN), which it treats as public; Cerid's
  protocol identifiers name a protocol family, never a service. AWS-LC adds no GREASE `pre_shared_key` beside a
  resuming inner hello (section 6.1.2's SHOULD): every outer hello lacks one, so resumption stays hidden among ECH
  offers but not among hellos without ECH. The ECH key exchange is classical X25519 (the only KEM
  RFC 9849 and both providers define for it): a harvest-now-decrypt-later adversary could later read an inner
  ClientHello's metadata, never the session, whose keys come from the hybrid groups. The register tracks post-quantum
  HPKE for ECH (`tls.ech`).

Measured (`test_tls_ech.cpp`, X25519MLKEM768, the ClientHello's CRYPTO bytes over QUIC): 1,444 without ECH, 1,666 with
GREASE and 1,635 with ECH under a 32-byte maximum_name_length; a 12-byte and a 58-byte name give 1,606 and 1,670
bytes without a maximum and 1,670 each under 64. Every form stays within the two 1,200-byte datagrams a hybrid
ClientHello already takes, so ECH costs no round trip; a rejection costs one new connection.

Evidence: `test_tls_ech.cpp` (the ECHConfig layout and every refused key, name and list; every group; a
HelloRetryRequest that keeps encrypting; resumption inside the inner hello with no PSK outside; a stale configuration
rejected and retried with and without mutual authentication; a second rejection refused; the previous key; an
unpinned rejection; a server without ECH; the public name refused without ECH; GREASE; the padding; lists the client
skips or cannot use; QUIC accepted, rejected and retried; the server name absent from every byte a client sends), the
`crd-fuzz-crypto-tls` ECH mode (any list: the context's verdict against the restated list shape, and a session that
either refuses to start or sends an outer ECH offer without the server name, over records and QUIC; hostile outer
hellos to a server holding two keys), five source mutations (four caught; the fifth, GREASE left on beside a list, is
equivalent: the inner-hello report, not the wire, decides), and `tls_interop.py` against OpenSSL 4.0's ECH: offers
both ways over records and from a Cerid client over QUIC versions 1 and 2, a HelloRetryRequest both ways, stale
configurations rejected and retried with the configurations each library sent, both servers' previous keys, a server
without ECH, and GREASE both ways, with the outer hello read off the wire and the server name absent from every
visible byte. OpenSSL 4.0.3's client cannot offer ECH over its QUIC TLS interface (its transport parameters are a
custom extension its ECH cannot copy, internal_error before it sends anything), so a Cerid server's QUIC ECH is proven
against Cerid clients.

<a id="capability-tokens"></a>
### Capabilities

**S15. Capabilities** ([capability.hpp](../../engine/foundation/crypto/include/crd/crypto/capability.hpp), D5). The
authority a principal holds is a token `crd-crypto` issues, delegates, presents and verifies; NET.3 maps each message
of a schema to an operation bit and charges its budget at admission (S6, S7), and the session layer (4.2a) presents
the token over its session's control channel and renews it there.

- **Identities.** A principal (user, device, service, server, agent) is named by its long-term key: the SHA-256 of
  the public key in the provider interface's encoding (`KeyId`), the identifier TLS pins. A token names its subject
  (the principal the grant is about) and its holder (the key that presents it), which may differ: a user's grant held
  by one of the user's devices.
- **Token.** Magic `CRDCAPTK`, a format byte with an N-1 reader, then the root: a random 16-byte token identifier,
  issue and expiry times (at most one day apart: minutes for game and agent tokens, hours for collaboration), the
  policy generation the issuer held, the 16-byte audience (the service that admits it), the subject, the holder
  (algorithm, key, binding) and the grant. A grant is a scope (its kind, the session type, and a 16-byte identifier),
  at most 16 object ranges in canonical form (ascending, a gap of at least one object between two, none meaning every
  object of the scope), a 64-bit operation set and a budget (operations and bytes per second, objects held). Every
  integer is big-endian; decoding is exact, bounded (48 KiB a token) and allocation-free, every malformed field
  refused with its own error.
- **Hybrid issuers and rotation.** The issuing service signs the root with every key of its issuer set whose issuing
  window holds the issue time, the signatures in the signature list policy generations use (one shared codec,
  `signed_artifact`). At least one post-quantum and one traditional key must cover the issue time (D7's hybrid
  rule), or the token is refused (`UntrustedIssuer`). Rotation is a new pair whose window starts where the old one
  ends: a token keeps verifying under the keys that covered its issue time until it expires, and a key whose window
  ended more than a day ago can only sign tokens that have expired.
- **Attenuation.** A holder delegates offline by appending a block (an expiry, the next holder, a grant) signed with
  its own key over every byte of the token before the block's end, with its public key beside the signature, whose
  hash must be the holder named before (`WrongHolder`). A block may only narrow: the same scope, each range inside one
  of the parent's ranges, a subset of the operations, every budget and the expiry at or below the parent's, and a
  Peer binding kept (`Widened`). At most four blocks. The cost per block with an Ed25519 holder is 185 bytes plus
  16 a range, with ML-DSA-44 3,821 plus 16 a range.
- **Session binding.** A token is bound to its holder's key, and each presentation to its session: with a Proof
  binding the holder signs `CRDCAPPR`, the session's binding and the SHA-256 of the token; with a Peer binding the
  session's mutual authentication is the proof (the TLS peer key and algorithm must be the holder's). The binding is
  32 bytes of the session's exporter (RFC 9846 section 7.5; RFC 9001 section 4 over QUIC) under the session type's
  own label, `EXPERIMENTAL Cerid capability world` and its project, room, upload, tool and service siblings (RFC 5705
  section 4 leaves labels beginning with EXPERIMENTAL to private use without registration). D3's separate key labels
  per session type follow: a proof made in a project session never binds a game session. The design's earlier
  wording bound the token itself to one session; binding the holder's key instead keeps a token valid across the
  reconnections of its lifetime and makes delegation possible, while a stolen token without its key, or a proof
  replayed in any other session, is still useless (`Unbound`).
- **Service links.** An audience configured `peer_only` admits Peer tokens only (`PeerRequired`), so every service
  link is mutually authenticated by the session and bound to the authenticated key.
- **Revocation generations.** Magic `CRDREVOK`: a monotonic generation number, issue and expiry times (at most seven
  days), a cut-off (every token issued before it is revoked: a mass revocation after a compromise), the oldest policy
  generation still honoured (tokens issued under an older one are revoked: the follow-up to a remote disable), and
  ascending lists of revoked token identifiers (at most 4,096) and keys (at most 512, matching the subject and every
  holder of a chain), signed like a token by the issuer keys covering its issue time. `CapabilityAuthority` adopts
  them as `PolicyStore` adopts policy generations (a floor the caller persists, rollback refused before any signature
  is checked, conflict, replay, issue skew, expiry, issue order) and fails closed: without a current generation, or
  past its expiry, nothing is admitted (`RevocationStale`). Every admission and every renewal verifies again.
- **Policy.** Every signature algorithm on a token (the issuers' and every holder's) must be accepted by the session's
  policy snapshot (`AlgorithmRefused`), so a remote disable reaches tokens at once.
- **Order.** `verify` checks the configuration, the decoding, the audience and session type, the audience's lifetime
  bound, each block within its parent, the issue time (300 seconds of skew) and the chain's expiry, peer-only, the
  revocation generation, the issuer set, the policy, the issuers' signatures, each block's signer and signature, and
  the presentation. Everything that needs no signature comes first, so a forged token costs a server no verification.

The bytes a token costs, measured (`test_capability.cpp`): a root with two ranges is 207 bytes; ML-DSA-65 and Ed25519
issuer signatures add 3,446 (3,653 in all); an Ed25519 holder's proof is 100 bytes. A token is sent once per session
and per renewal over the session's reliable control channel, never in a datagram.

Evidence: `test_capability.cpp` (every hybrid issuer pair of ML-DSA-44, -65 and -87 with Ed25519, ECDSA P-256 and
P-384, every holder algorithm; every malformed field, bound and prefix; the magics of tokens, revocation generations
and policy generations refused by each other's decoders; every way of widening; four blocks and a fifth refused; a
forged, a re-signed and a widened block; every verification refusal at its boundary in the contract's order; rotation;
every revocation listing and the adoption rules; a proof bound to a real TLS session and refused in another connection,
another session type's label and an unfinished session; a service link over mutual TLS refusing an anonymous session,
another key and a Proof token; four verifying threads beside a revoking one), the exporter tests in `test_tls.cpp` and
`test_quic_handshake.cpp` (equal ends, the bounds, unique per connection and per resumption, unchanged by key
updates, the six labels distinct), the OpenSSL interop (each library's exporter and world binding equal on every
established connection, over records and QUIC), and `crd-fuzz-crypto-capability` (both decoders against restated
layouts; generated lives against a restated containment rule and a model of the verification order; any flipped bit of
a verified token refused).

<a id="anti-replay"></a>
### Anti-replay

**S16. Anti-replay** ([replay.hpp](../../engine/foundation/crypto/include/crd/crypto/replay.hpp), threat T07). A
receiver keeps two kinds of record so that an authenticated message an attacker captured and sends again is refused;
both are checked before anything is decrypted and written only after the message authenticated, so a forgery moves
nothing. One owner holds both, for every channel that needs them (QUIC packets and 0-RTT tickets now, the media and
datagram counters after).

- **Sequence numbers: `ReplayWindow<Bits>`.** QUIC packet numbers (RFC 9000 section 12.3: a receiver discards a
  packet unless certain it has not processed its number in that space) and any later counter-numbered channel. The
  largest number accepted and a ring of `Bits / 64` words (RFC 6479): raising the largest clears only the words it
  passes (at most the whole ring), never shifts, so `accept` is O(1) and touches one cache line in the common case.
  The `kSpan = Bits - 64` numbers that end at the largest are remembered exactly; an older one is `Stale` (it cannot
  be told from a replay), a remembered one `Duplicate`, anything else `Fresh`. Held inline, no allocation, one
  receiver. QUIC's `QuicPacketWindow` is 256 bits (48 bytes, a span of 192 packets) per packet number space, and its
  largest gives `quic_decode_packet_number` its expected number: a packet 192 behind a later one was declared lost by
  RFC 9002 long before (three later packets, or 9/8 of a round trip), so dropping it costs at most the retransmission
  already under way. quiche keeps 128 bits; msquic, ngtcp2 and picoquic keep the ranges they acknowledge. The receive
  path is: header protection off, decode against the window, `check` (a duplicate costs no AEAD open, admission stage
  S4's one open per datagram), open, `accept`; a key update keeps the space's window.
- **Single-use identifiers: `ReplayFilter`.** Random, authenticated 16-byte identifiers used once in any order over a
  lifetime: QUIC NEW_TOKEN tokens (S13) and the tickets a server that accepts 0-RTT opens (S17, RFC 8446 section 8.1). The split-block
  Bloom filter by issue period S13 describes, generalized from it unchanged: its user checks that the period covers
  the identifier's lifetime and its issuers' clock skew (`QuicTokenKeys::validate` refuses a filter shorter than the
  NEW_TOKEN lifetime or `kQuicTokenClockSkew` as `NotReady`).
- **Scope.** A record covers one receiver; the servers of a fleet share none, so an identifier one server accepted is
  accepted once more by each other (RFC 8446 section 8's zones). That is why early data carries only operations their
  schema declares idempotent, fleet-wide, and why a ticket's single use in one server's filter is defence in depth
  beside the provider's freshness check (RFC 8446 section 8.3: AWS-LC refuses early data whose ticket age is more than
  60 seconds off), not the guarantee.

Evidence: `test_replay.cpp` (windows of 128, 256 and 1,024 bits against the restated contract over twelve random walks
of 4,000 in-order, reordered, duplicated, replayed and far-jumping numbers, from 0, 2^40 and just below 2^62; the
span's last remembered and first Stale number; a ring position reused by a number one word on; a jump past the whole
ring; the number range's extremes and QUIC's last packet number; checks that record nothing; clear; the filter's
periods, slot reuse after a long silence, refusals and false positives at capacity), `test_quic.cpp` (600 packets
sealed and header-protected, received with reordering, every seventh duplicated and every fiftieth replayed 300 packets
later: each opened once, every duplicate and replay dropped before its AEAD, and a forged packet claiming a number far
ahead opened, refused and leaving the window where it was), `test_quic_token.cpp` (a filter shorter than the clock
skew refused for short-lived tokens), the `crd-fuzz-crypto-quic` window mode (every verdict, the largest and `any()`
against the restated contract for each window size over hostile operation sequences; three seeds), and five source
mutations, each caught (the Stale bound off by one, passed words left set, a Duplicate accepted, the clearing one word
short, the filter's period not covering the skew); the four window mutations by the fuzz corpus too.

<a id="early-data"></a>
### Early data

**S17. Early data (0-RTT)** ([tls.hpp](../../engine/foundation/crypto/include/crd/crypto/tls.hpp), RFC 9846 sections
2.3, 4.2.10 and 8; RFC 9001 section 4.6; threat T07) is the provider's 0-RTT under Cerid's rules, off unless both ends
set `TlsConfig::early_data`:

- **Tickets say what they allow.** A server that accepts early data issues tickets whose early_data extension allows
  `kTlsEarlyDataBytes` (14,336, the provider's, below one record: 0-RTT data never comes near a key's usage limit) over
  records and any amount (`kQuicEarlyDataBytes`, 0xffffffff, RFC 9001 section 4.6.1) over QUIC. A client keeps each
  ticket as Cerid's ticket record (a version byte, that allowance read off the NewSessionTicket, the server's QUIC
  transport parameters and the provider's session), and a record that does not parse is never offered. A client
  offers 0-RTT on a ticket that allows it; `send_early()` sends whole messages within the allowance or nothing.
- **Single-use tickets.** Every ticket carries its issue time, sealed with the session state; a server that accepts
  early data must hold a `ReplayFilter` whose period covers its ticket lifetime and the provider's freshness window
  (`kTlsMaxTicketAgeSkew`), so a ticket the provider would still take is never too old for the filter. The ticket's
  identifier is the first 16 bytes of its salt (random, and authenticated by the opening: the salt derives the
  sealing key), filed by the sealed issue time; a ticket the filter has seen, or a false positive (0.1% at
  capacity), is ignored and the handshake runs in full (`Replayed`), so an attacker's replay of a captured first
  flight gets no early data from that server, and the full handshake's ticket allows 0-RTT again. The scope is one
  server (RFC 8446 section 8's zones): another server of a fleet accepts the same replay once, which is why only
  operations their schema declares idempotent run on early data.
- **One wall clock (2026-11-22).** Cerid's ticket, replay and policy checks and the provider's ticket lifetimes and
  ages read crd-time's `WallClock` (each context's current time callback), so a process on simulated time pins one
  clock for both (`WallClock::pin`: tests, fuzz targets, NET-SIM). The callback counts from 2020-01-01 (the provider
  only compares its own readings; its seconds are a 32-bit `long` on Windows, so until 2088, not 2038). A client whose
  clock stepped back past a ticket's arrival offers it to no one, as one from the future; before, a fuzz oracle failed
  at a WSL clock step with no input that replayed.
- **The provider's refusals.** The provider refuses early data whose client's ticket age is more than 60 seconds
  from the server's (`Stale`, RFC 8446 section 8.3), after a HelloRetryRequest, on another application protocol,
  from a server without early data and under another early data context (`Rejected`; over QUIC the provider's
  comparison, over records Cerid's sealed digest, [S18](#message-schemas)); the resumption stands. A client learns
  only `Rejected`; its early bytes are gone, and it sends them again after the handshake. The provider forgets every
  value it predicted, so `complete()` reads the group, AEAD, peer key and protocol again.
- **Replayable bytes reach the caller marked.** A server's early bytes come only from `read_early()`, never from
  `read()`, before the handshake ends: the handshake's checks (the pins of a resumed client included) run when the
  ServerHello is sent, before the first early byte reaches the caller. `read_early()` peeks before it reads: bytes the
  provider returns while the handshake still runs are early ones, and a peek that ran into the client's Finished
  completes the handshake and leaves the first 1-RTT bytes pending for `read()`.
- **QUIC.** The Early level has the client's 0-RTT secret only (a client's from `init()` while `Offered`, a server's
  once it accepted; zeroed on a client its server refused), handed out once by `derive_keys` like every other. A
  server names its early data context at `init()`: the transport parameters a client remembers and the application
  protocol's settings, encoded the same way on every connection (RFC 9000 section 7.4.1); the provider compares it
  byte for byte with the ticket's. A client's ticket record keeps the server's transport parameters from the ticket's
  connection, which `remembered_transport_parameters()` gives the transport for its 0-RTT packets; the transport
  (4.2a) checks that the accepted connection's parameters lower none of them.

Evidence: `test_tls_early.cpp` (14 cases: early bytes read as they come, after the Finished, one byte at a time, none
at all and with the first 1-RTT bytes beside the Finished; a replayed first flight refused by its server and accepted
by another of the fleet; a ticket offered twice refused, the bytes sent again and the next ticket used; ticket ages 30
and 57 seconds off accepted, 63, 120 and 3,600 refused, and a ticket from the future offered to no one; a
HelloRetryRequest, another protocol and a server without early data refusing it; early data off unless both ends
configure it; the allowance exact; the pins known before the first early byte; a changed early record failing with
bad_record_mac; every configuration refusal; one context and filter on four threads; over QUIC the 0-RTT keys of both
ends agreeing in versions 1 and 2 with the remembered parameters, another context, a HelloRetryRequest and a replayed
Initial refusing it, and the context's refusals), `crd-fuzz-crypto-tls`'s early data modes over records and QUIC (a
client that offered and a server that accepted, each fed hostile bytes after a real resumption), `tls_interop.py`
against OpenSSL 4.0.3 (both ways over records accepted and refused with the bytes sent again, a HelloRetryRequest both
ways, both ways over QUIC with the 0-RTT secrets' probes equal, and another early data context refusing it), and
twelve source mutations, each caught.

<a id="message-schemas"></a>
### Message schemas

**S18. Server-authorized message schemas**
([capability.hpp](../../engine/foundation/crypto/include/crd/crypto/capability.hpp), D5, threat T07; the user's order
of 2026-11-01: "I WANT NETWORK PARTS TO BE COMPLETELY DONE AND TESTED!"). What an
operation bit of a grant means, and whether it may run on replayable bytes, is decided by the audience's issuers,
never by a client:

- **The artefact.** Magic `CRDSCHEM`, a format byte with an N-1 reader, the session type (`ScopeKind`), the schema's
  16-byte identifier (which NET.3's generated messages name), its revision (major for incompatible changes, minor for
  compatible additions), the audience, the issue time, the policy generation the issuer held, the declared operations
  (a 64-bit set: what the bits of `Grant::operations` mean) and the idempotent ones (a subset: a second run changes
  nothing), then the signature list. 78 bytes before the signatures; decoding is exact (`TrailingBytes`), bounded
  (`kMaxSchemaBytes`, every signature at its bound) and allocation-free, every malformed field refused with its own
  error; issuing refuses a kind outside its set, a zero identifier or audience, no operation, or an idempotent
  operation not declared (`BadField`) before anything is signed.
- **Verification** (`CapabilityAuthority::verify_schema`) runs in this order: the configuration, the decoding, the
  audience and kind (`WrongAudience`), the issue time (`NotYetValid` past `kMaxIssueSkew`), the revocation generation
  (`RevocationStale` without a current one; `Revoked` when issued before its cut-off or under an older policy
  generation than it honours), the hybrid issuer set covering the issue time (`UntrustedIssuer`), the policy snapshot
  (`AlgorithmRefused`) and every required issuer's signature. The verified schema (`AuthorizedSchema`) carries the
  SHA-256 of its signed bytes: signatures are not part of it, so the same content signed again has the same digest
  and any change of content another. A service verifies its schema again under each revocation generation it
  applies, as it verifies tokens at every renewal.
- **The verdict** (`authorize_operation`, allocation-free, constant in the operations): `OtherSchema` for a
  capability of another audience or session type, `Undeclared` for no operation or one the schema does not declare,
  `Replayable` for early data asking for an operation it does not declare idempotent (a delivery other than
  `Established` is judged as replayable), `NotGranted` when the capability does not hold every operation on the
  object, else `Admitted`. The schema judges before the grant, so a client learns nothing about its grant from an
  early refusal. A client asks `AuthorizedSchema::early()` before it sends an operation with `send_early()`.
- **Early data is bound to the schema.** A server that accepts early data names its early data context at every
  session's `init()`, over records too (`TlsSession::init`, at most `kTlsMaxEarlyDataContextBytes`; missing,
  oversized or given where early data is not accepted is `BadConfig`): the schema's digest and any setting a replayed
  operation must see unchanged. Over QUIC the provider compares the context with the ticket's (RFC 9000 section
  7.4.1). Over records Cerid seals the context's SHA-256 into every ticket beside the issue time; a ticket of another
  context turns early data off for that handshake only (the provider's per-connection switch, set while the ticket
  is opened and restored as soon as the 0-RTT decision is made, so the connection's own tickets allow it again) and
  spends no `ReplayFilter` entry: the resumption stands, its early data is `Rejected`, and the client sends its
  operations again after the handshake under the new schema. A schema change therefore never lets an operation run
  on early data that the new schema does not declare idempotent, even for a client that still holds the old schema.
  (AWS-LC's `SSL_SESSION_copy_without_early_data` cannot serve here: its copy drops the ticket's age_add, and a
  ticket without it resumes nothing.)
- **The authority on early data** (`CapabilityAuthority::verify_early`). The provider exposes no early exporter, so
  early data presents only what the resumed ticket's handshake proved: the peer key, known before the first early
  byte (S17). A Peer token over a resumed, mutually authenticated session is verified there; a Proof token is
  `Unbound` in early data and is presented after the handshake, as is any token on a session that accepted no early
  data. Fleet-wide, a replay reaches each server once (S16's scope); only idempotent operations run on it.

Evidence: `test_capability.cpp`'s schema cases (the issued size and every decoded field; the digest equal to the
SHA-256 of the signed bytes, equal for a second signing and different for another revision; every malformed field
refused before signing and on decoding, every proper prefix `Truncated`, the format, kind, operations, idempotent
set, trailing byte, unsigned and oversized lists; tokens, revocation generations and schemas refusing each other by
magic; the verification order through each refusal, with every 97th byte flipped refused; a table of 15 operation
verdicts, both other-schema cases and the names; and over a real resumed, mutually authenticated TLS session: nothing
presented before early data is accepted, a Peer token admitting idempotent operations in early data and refusing a
replayable one, a Proof token `Unbound` there and admitted after the handshake, and a schema change refusing the old
ticket's early data while resuming, the new ticket allowing it under the new verdicts), `test_tls_early.cpp` (a
records ticket of another context resuming without early data, spending no filter entry, and the next ticket
allowing it under the new context and refused under the old; the records context's refusals), the
`crd-fuzz-crypto-capability` schema modes (decode against a restated layout; a generated life against a model of the
verification order, the restated verdict rule and a flipped byte), `tls_interop.py` (a Cerid server under another
schema's digest refusing OpenSSL 4.0.3's early data over records while resuming), and source mutations, each
caught.

<a id="wire-formats"></a>
### Wire formats

**S26. Generated bit-packed wire formats** (NET.3, threats T07, T09 and T11; [P-8](../research/2026-10-27-networking-and-crash-pipeline-2026-comparison.md#p-8);
the user's order of 2026-11-01: "AS SECURE AND FAST AND COMPACT AS POSSIBLE"). Every message of every session type comes
from one authored schema through `scripts/gen-wire-schemas.py`; nothing hand-writes a decoder.

- **The model.** A schema is a JSON document (`cerid-wire-schema/1`, `engine/foundation/net/schemas/`): its 16-byte S18
  identifier, authored once and stable across revisions; its session type; its revision; its operations; its channels with
  the design's declared budgets; enums, structs and messages. It is the model REFLECT.2's producers converge on (the user's
  order: a network row never waits for a later system). `transport` is the one session type below S18: its messages
  present the capabilities, so no capability authorizes them, and it declares no operation.
- **The layout.** Fields follow each other with no tags, most significant bit first (`containers.wire-bits`): bool, uint of
  1 to 64 bits, range (the offset from its minimum, in the bits its span takes), varuint and zigzag varsint (groups of
  a declared 1 to 32 bits behind a continuation bit, the shortest form only), enum, f32, f64 (finite unless declared
  otherwise, so a NaN never reaches a simulation), hesap-net's bounded float and smallest-three quaternion, bytes, text
  (UTF-8, checked) and list of any type. Optional fields spend one bit. Bytes and text are byte-aligned with their padding
  checked, so they can be viewed. One message has one encoding: a padding bit, a trailing byte, an overlong integer or a
  range's unused code is refused, so a decoded message re-encodes to its input.
- **Revisions.** A message carries no revision: the session announces the minor it writes (`RevisionAnnounce`, zero bytes
  per message). A minor only appends fields to a message or to a struct declared `extensible` (aligned, its length in
  bytes, its body padded), never to a plain struct, whose elements carry no overhead. A reader takes the default of a
  field its writer's minor lacks, and skips what a newer writer appended; an encoder asked for an older minor refuses a
  set field that minor lacks rather than dropping it. The digest of every minor's layout is recorded in the schema's
  `history` and checked: any change to a recorded revision (width, order, bound, default) fails the generator and needs
  a new major; a rename does not.
- **Bounds decided before code exists.** The generator refuses recursion, nesting past 8, a zero-sized element, a message
  above its channel's `max_message_bytes` and a duplicate identifier. It publishes each message's minimum and maximum
  size, its channel and its operation bit (`MessageDesc`) for admission, and the fields of the S18 artefact
  (`WireSchema`), so the signed schema and the code cannot disagree on what exists.
- **Decoding.** Linear in the bytes, no allocation: every element takes at least one bit, so a claimed count cannot
  multiply work. Bytes and text are spans of the input, and a list keeps where its validated elements lie and re-reads
  them when walked; its validating pass runs each element codec's generated `check`, the decode's verdict without the
  floats and quaternions it would rebuild (hesap-net's `bounded_valid` and `smallest_three_valid` share the decode's
  arithmetic, so the verdicts agree on every word). A list given storage (`WireList::into`, kept across decodes and
  through struct fields) is decoded once into it as it is validated; the elements are the caller's only when the whole
  message is accepted, and a list longer than the storage is viewed as without it (2026-11-08).
- **Admission** is [S27](#frames).
- **Evidence.** Each schema gets a generated fuzz target. The generator's reference interpreter, which shares no code
  with the C++ it emits, computes known answers: `test_wire.cpp` holds the generated encoder and decoder to its bytes and
  its verdicts on damaged messages at every minor, older and newer writers included.

Later slices of [NET.3](../ROADMAP.md#slice-net.3): [baseline deltas](#baseline-deltas), [the integrity hash](#integrity-hash),
[padding](#padding), [the state-hash exchange](#state-hashes) and [coded bodies](#body-coding) with the tool that trains their models landed, and the serializer budget board ([2026-11-08](../bench/2026-11-08-net-3-serializers.md)); a cheaper validating pass, cheaper deltas (word runs halved their cost on 2026-11-08) and two more peers remain. crd-net does not link crd-hesap-net, which is not a packaged library: a target holding
a schema with quantised fields links `crd-net-quantized`, whose header sits outside crd-net's installed headers.

<a id="frames"></a>
### Frames and admission

**S27. Frames, stages S6 and S7, quotas and reassembly** (NET.3, threats T07, T09 and T11;
[frame.hpp](../../engine/foundation/net/include/crd/net/frame.hpp),
[admission.hpp](../../engine/foundation/net/include/crd/net/admission.hpp),
[reassembly.hpp](../../engine/foundation/net/include/crd/net/reassembly.hpp)). No socket and no session here: 4.2a's
transport hands these functions a stream's or a datagram's plaintext after S4 and S5, and the time.

- **The layout.** Every number is the wire formats' 7-bit varuint, shortest form only. A carrier names its route once: the
  channel's number in the session's flat table of its schemas' channels, times four, plus the form (one byte for up to 32
  channels). A stream is that route, then `[message][length][object?][hash?][expanded?][body]` frames. A datagram is the route, then
  one message running to its end (form Whole, no length), two or more sized frames (Listed: one is Whole's, so one message
  has one encoding), or one fragment (`[message][total][object?][hash?][expanded?][chunk][sequence][index][piece]`). The object is
  there only when the message has an operation bit, the hash as [S29](#integrity-hash) says, the expanded size as
  [S32](#body-coding) says. The length counts everything
  after itself, so a reader can step over a message a newer writer added, whose description it lacks; a length shorter
  than the object and hash it was read past is `Malformed`.
- **Order.** A stream or datagram refusal costs at most one header read: route and carrier, the principal's datagrams, the
  message's description by binary search, its revision and channel, the declared length against its least and most (a newer
  writer may pass this reader's most, never the channel's). Then S6 and S7.
- **S6.** The channel's messages and bytes, the principal's messages and bytes, the capability's operations and bytes, each
  a virtual-scheduling gate; then the principal's pending messages; then, for a frame that really arrives in pieces, its
  length from the principal's reassembly quota. Nothing is spent until all of it holds, so a refusal here can be retried
  and says when (`retry_at_ns`). A rate of zero is none at all. A gate is one 64-bit next-arrival time: exact on a simulated
  clock and in integer nanoseconds, a message larger than the credit passes a clear gate and pays by the wait.
- **S7.** Everything has been charged: refused traffic is not free. A schema above S18 needs its verified artefact (checked
  against the generated identifier, kind and major at `bind()`) and a current capability, or `NoCapability`, then
  `authorize_operation` with the message's bit, the object and the `Delivery`. A transport schema runs below S18 only for
  a message with no operation on a control channel; anything else is `Undeclared`. Nothing has read a field of the body, and
  on a refusal nothing will: it gives back its pending place and reservation, and no buffer ever existed. The session
  withdraws a capability that expires or is revoked (`set_capability(nullptr)`); a renewal keeps what was spent.
- **Actions.** Every verdict is counted and none answers the peer. A reliable channel cannot lose what it declared: a limit
  holds its reader back (`Wait`, nothing consumed, so flow control reaches the sender), broken framing or a broken protocol
  ends the session (`Close`, GoAway ProtocolError), and an S7 refusal or a newer message is stepped over (`Skip`, by its
  length, with no buffer). An unreliable channel only drops. A refused stream is the stream's own end, not the session's.
<a id="quotas"></a>
- **Quotas.** One `PrincipalQuota` per principal across its sessions and loops, every counter atomic: streams, datagrams,
  messages, bytes, reassembly bytes, pending messages, the capability's budget and its objects. Priorities keep headroom:
  a limit leaves a channel the whole at priority 0 and an eighth less for each step down, so lower classes fill first and
  overload sheds them first. Priority 0 keeps its own channel gates but the principal's other traffic
  cannot close it (it is charged all the same): a session at its budget can still renew its capability. `SendBudget` is the
  sender's side of the same rule: over its share a reliable message waits and an unreliable one is shed.
- **Reassembly.** A frame all in hand is a view of the input, copying nothing. Only one that arrives in pieces takes a
  buffer, of exactly its declared length, from an injected allocator's `try_allocate`, after S6 and S7: a refused message
  costs no memory, and an allocator's refusal holds the reader back. A header split across reads waits in 29 bytes of carry
  (its numbers have bounded widths). Fragments carry their message's whole description in each piece, so any may arrive
  first, and hold to one shape: at least two pieces, at most 256, a chunk of at least 64 bytes, each piece exactly a
  chunk or what is left, so overlaps do not exist and a slot is a fixed bitmap. A slot pool bounds the messages in pieces;
  the oldest gives way to a newer one, a timeout gives it up, a State channel's newest message supersedes every older one, and
  a window of 64 sequences keeps a finished or given-up message from opening again. Every piece must agree with its first
  (message, object, total, chunk, delivery) or it is dropped; a repeat is written once.
- **Revisions.** A transport schema is readable before its announcement, at its first minor, which is how
  `RevisionAnnounce` travels (so it is always written at minor 0); a schema above S18 reads nothing before its announcement,
  and a second announcement that differs ends the session.
- **Evidence.** `test_admission.cpp`: known bytes of every header form; each refusal at its boundary with what it spends; a
  stream at every split against the generated session control messages and their decoders, zero copies when whole; a
  hostile path (loss to 30%, duplication, reordering) delivering each message intact at most once; quotas under threads.
  `crd-fuzz-net-admission`: a restated layout and rule decide every verdict and frame, splits read as whole does, every budget
  comes back. Source mutations, each caught ([session](../sessions/2026-11-07-net-3-admission.md)).

<a id="baseline-deltas"></a>
### Baseline deltas

**S28. What changed since a message both sides hold** (NET.3, threats T07, T09 and T12;
[delta.hpp](../../engine/foundation/net/include/crd/net/delta.hpp)). A message the schema declares `delta` travels as the
fields that differ from a baseline. The codec works on encoded bytes, not values: the baseline is the very bytes the receiver
holds, so a quantised field compares by its code and is never quantised twice, unchanged fields need no re-encoding, and a
receiver rebuilds one ordinary encoding of the message that the generated decoder then validates and views, so a delta adds no
second decoder and no lifetime on a baseline. The generator writes one table per message and one interpreter (`delta_encode`,
`delta_apply`) walks them. No allocation. Each table row also names its run: the siblings from it on, of one revision, whose
encodings always take the same bits (fixed-width values, plain structs and fixed-count lists of them; never a varint, whose
width a hostile baseline's continuation bit would change). A run is compared, copied and skipped as 64-bit words: the
writer finds the first bit that differs and codes the fields before it as their zero bits, the reader counts the leading
zero change bits and copies those fields' bits from the baseline in one move. The layout is unchanged, so are the vectors.

- **The layout.** Each field a writer's revision has gets one changed bit before it, in field order, so a newer writer's
  fields land after everything an older reader knows and revisions compose as they do for messages. A changed optional then
  says whether it is present, and a value that appears travels whole. A changed fixed-width field is its new code, a changed
  single bit nothing more (its bit is its news), a changed varint its value, bytes and text their whole field. A field declaring
  `delta_group` sends the difference instead: wrapped to the field's width and folded so a small step either way is a small
  number, in groups of that many bits. A plain struct recurses. An extensible struct aligns and carries its delta's length, so an
  older reader steps over what it does not know.
- **Lists.** By position: the count, a changed bit per shared element, then new elements whole. With `delta_key` the list is a
  map: the head field of a plain struct, a uint, range or varuint, ascends strictly (encoders and decoders refuse anything else,
  `KeyOrder`). A merge walks both sides: `0` keep, `10` changed (the key costs nothing), `110` insert, `111` remove, and once
  either side runs out what is left needs no operation. An insertion must stand below the next old key and above everything
  already passed, so a removal followed by re-inserting the key has no encoding.
- **One delta has one encoding.** A field said to have changed that has not is `Unchanged`, at every kind and depth; every
  number is shortest-form and every padding bit zero. A delta of nothing is legal and is the bits it takes to say so. A reader
  older than its writer takes what it knows and ignores the rest, and its result decodes at the writer's revision.
- **Hostile input.** Work is linear in the baseline and the delta: every element costs a delta bit or consumes baseline. What
  comes out passes the generated decoder before anything keeps it. Output is held to the message's most by the fixed room it is
  written into, and [S32](#body-coding) charges what a small delta expands to.
- **The frame's body.** `[sequence, 16 bits][distance back to the baseline, varuint, zero for a whole message][hash of the whole
  message, 32 bits][delta or message]`. A delta message's description bounds this body, so admission (S27) needs no new rule;
  `write_frame` and `decode_frame` refuse a delta message, whose body only `DeltaWriter` and `DeltaReader` read.
- **Baselines.** `BaselineStore` keeps encoded messages by sequence in memory fixed at construction: a ring of bytes and a table
  of slots, the oldest given up. `DeltaWriter` (one per peer and stream) sends what changed since the newest message the peer
  acknowledged that the store still holds, or the whole message when there is none or the delta is no smaller, which also bounds
  how long it spends: past the message's size it gives up. A server encodes a tick once and one store serves every client.
  `DeltaReader` drops what is not newer than what it has, so a repeat or an overtaken delta costs nothing. `BaselineAck` on
  session control names what it holds; an acknowledgement of something never written, or older than the newest, changes nothing.
- **Recovery needs no message.** A writer only ever uses a baseline its peer acknowledged and the reader acknowledges only what it
  kept, so loss, reordering and repeats leave the two agreeing on some baseline; if the reader has since given it up it says
  `MissingBaseline` while its acknowledgement of its newest message moves the writer on, or the writer has given that one up too
  and sends the message whole.
- **Integrity.** The hash is taken over the whole message at the writer and checked on what the reader rebuilt, so it catches a
  writer's memory fault or a baseline that differs, which the AEAD tag cannot see (`Mismatch`: nothing delivered or kept). A
  reader older than its writer cannot rebuild the fields it lacks, so it validates what it rebuilt instead.
- **Evidence.** The generator's reference interpreter computes values, not bits, and shares no code with the C++: bytes and
  verdicts for every message at every revision, damaged deltas and rebuilt messages included. `test_delta.cpp` spells each form's
  exact bits and each refusal, and runs writers and readers on a path with up to 70% loss, repeats and reordering.
  `crd-fuzz-wire-delta-test`: a rebuilt message's delta is the input, and any two messages' delta rebuilds the second.
  `crd-fuzz-net-delta-stream`: any bodies, and a script of deliveries ([session](../sessions/2026-11-07-net-3-baseline-deltas.md)).

S29 to S31 hold to `test_frame_integrity.cpp` and `test_state_hash.cpp`, and to `crd-fuzz-net-admission`'s restated layout and
`crd-fuzz-net-state-hash` ([session](../sessions/2026-11-07-net-3-integrity-padding.md)).

<a id="integrity-hash"></a>
### The plaintext integrity hash

**S29. What the AEAD tag cannot see** (NET.3, threat T12; [P-15](../research/2026-10-27-networking-and-crash-pipeline-2026-comparison.md#p-15);
[frame.hpp](../../engine/foundation/net/include/crd/net/frame.hpp)). The tag proves a packet arrived as it was sealed. A sender's
memory or pipeline fault is sealed as valid, so a frame also carries a hash taken at serialisation and checked after decryption.

- **The field.** 32 bits, most significant first, after the object: the low half of XXH3-64 over the body, seeded with
  `(message << 32) ^ object`, so a fault in the header's numbers shows too. Its width is fixed, so `write_frame` encodes behind a
  header of known size and fills it in after. A fragment carries its whole message's hash in every piece, like the rest of
  the message's description; a piece that names another is `FragmentConflict`.
- **Who has one.** `frame_shape()` decides from the channel and the message. A channel has it unless it declares
  `"integrity": false`, which only a Media channel may (the generator refuses any other): a codec's bitstream conceals its own
  errors, and 4 bytes are a large share of a 60-byte voice frame. A delta message has none: [S28](#baseline-deltas)'s body hashes
  the whole message it rebuilds, which also covers the delta.
- **When.** After S7, once the whole body is here: a view of the input, a stream's buffer at its last byte, a fragmented message
  at its last piece. Nothing has decoded it. It costs the XXH3 of bytes already admitted and charged.
- **What a mismatch does.** `IntegrityFailed`, counted, with the frame's pending place, reservation and buffer given back and
  nothing delivered. An unreliable channel drops it, and a Listed datagram reads on, its lengths having framed the rest. A
  reliable channel closes (GoAway ProtocolError): it cannot lose a message its sender believes delivered.

<a id="padding"></a>
### Padding

**S30. What a packet's size says** (NET.3, threat T15; [frame.hpp](../../engine/foundation/net/include/crd/net/frame.hpp)). Every
channel states `padding_block` in its schema (the generator refuses a channel without one, and anything but zero or at least
16). Traffic pads to the next multiple, so lengths inside a block look alike. What a block is worth depends on the class; these
are the values a schema starts from:

| Class | Block | Why |
|---|---|---|
| Control | 128 | Renewals and generation handshakes are rare, and their sizes name what happened |
| Transaction | 256 | The size of an edit or an idempotency record says what was edited |
| Event | 64 | Chat lengths |
| Input | 32 | Which inputs a player pressed, at small cost per packet |
| Media | 32 | Variable-rate voice sizes leak speech; constant-rate Opus needs none |
| Bulk | 4096 | An asset's size identifies it |
| State | 0 | Bandwidth dominates, and a snapshot's size says little the server does not already show |

- **A path that controls its packets** (QUIC's PADDING frames, TLS record padding, raw UDP) pads each packet to `padded_size()`,
  with the largest block among the channels whose frames it holds, at most the path's room. It costs no reader anything and
  covers what the packet shares with acknowledgements and other channels. [4.2a](../ROADMAP.md#slice-4.2a)'s packet assembly calls it.
- **A path that does not** (a browser's WebTransport, WebSocket and data channels: [no path control](#browsers)) pads in band, and
  a native reader reads it the same on every path.
  - A datagram: `pad_datagram()` puts `route(Padded)[count][count zeros]` before the datagram's own route and frames, moving them
    behind it, towards the same size. `open_datagram` takes it off, so the frames below it change nothing. It is refused
    (`BadPadding`) on a channel that declares no block, with a set bit, a count of two blocks or more, or an inner route that is
    Padded again or names another channel.
  - A stream: `write_stream_padding()` writes message zero, which no schema has (identifiers start at one), as
    `[0][length][length zeros]`, bringing the bytes about to be flushed to a multiple. The reader checks the zeros in pieces and
    steps over them without a buffer; a set bit or a length of two blocks closes the stream. On a channel that declares no block
    message zero stays `UnknownMessage`.
- **Padding is not free.** Its bytes are charged to the channel and the principal: a stream's frame as it arrives, held back like
  any frame when a gate is closed, and a datagram's prefix after its checks, so the gates close the frame behind it. A reader
  never requires padding: it protects the sender's own traffic.

<a id="state-hashes"></a>
### State hashes

**S31. Finding the first difference** (NET.3, threat T12; [state_hash.hpp](../../engine/foundation/net/include/crd/net/state_hash.hpp)).
Peers of a lockstep or rollback session report what they confirmed with `StateHash{step, hash, chain}` on session control.
[4.2c](../ROADMAP.md#slice-4.2c)'s policies supply the hashes and choose the steps; what a divergence does is
[HW-RESILIENCE.3](../ROADMAP.md#slice-hw-resilience.3)'s. `StateHashExchange` compares them, in memory fixed at construction.

- **The chain.** `chain = XXH3-64(step, hash little-endian; seed: the chain before)`, from zero. One message confirms everything
  recorded before it, so a report may be sparse: agreement at a step means agreement on every step up to it.
- **Order.** A report and its step arrive in either order, and a peer ahead of this side waits in a fixed ring, the oldest giving way
  (counted), since a later chain covers it. A report of a step this side gave up or never recorded is `NotHeld` and changes
  nothing; a repeat or a step going back is `Stale`. Reports cost at most one binary search each, and each report is compared once.
- **The verdict.** The first difference is said exactly once, as `Diverged`, naming the newest step agreed, the step that showed it
  and both hashes: the hashes differ at that step, or only the chain does, so a step in between did. Nothing is compared after it,
  while records still produce reports so the peer sees it too. `restart()` starts both sides over after a resynchronisation.
- **Evidence.** `test_state_hash.cpp`, and `crd-fuzz-net-state-hash`: an unbounded restatement decides every verdict, chain and
  divergence of any script of records and honest or damaged reports.

<a id="body-coding"></a>
### Coded bodies

**S32. Dictionaries and entropy coding, under caps** (NET.3, threats T09 and T15;
[coding.hpp](../../engine/foundation/net/include/crd/net/coding.hpp),
[entropy.hpp](../../engine/foundation/compression/include/crd/compression/entropy.hpp),
[zstd.hpp](../../engine/foundation/compression/include/crd/compression/zstd.hpp)). A channel may declare models, and its bodies
then travel coded when that pays. The codecs are crd-compression's (capability `compression.codecs`); crd-net binds them to
channels.

- **What a schema says.** `models` on a channel: from which minor (`since`), the kind (`dictionary` or `entropy`), the XXH3-64 of
  the model's source and `max_ratio`. They join their revision's layout digest, so both ends of a revision hold the same model.
  Both ends code with the newest model of the lower of their two revisions: it costs nothing on the wire, and an older peer is
  never sent what it cannot read. A product ships a better model as a new minor. `bind()` refuses a session that does not hold
  every declared model, by hash and kind, with a coder to use them. A channel with no model at a revision has no coded frames at it.
- **One message at a time, against a fixed model.** Nothing is kept between messages, for three reasons. A shared window would tie
  each frame to every frame before it, and admission must be free to refuse one (S7) or step over one (a newer writer's) without
  reading it. Compressing under encryption leaks through sizes (CRIME, BREACH) when a window mixes a secret with bytes an attacker
  chose; here a window holds one message and a public model. And a session keeps no window's memory, so a million idle sessions
  cost none. What is left is an oracle inside one message, so the generator refuses models on Control and Transaction channels, which
  mix credentials and peer-chosen bytes, on Media, whose bodies are a codec's output, and on a transport schema. Padding (S30)
  counts what is sent, after coding.
- **Two kinds.** A dictionary is zstd against a dictionary both ends hold (`zstd_train_dictionary`), for what a reliable channel
  carries: frames without a magic number, content size, dictionary identifier or checksum, all memory static (`ZstdDictionary`,
  `ZstdMessageCoder`). Entropy is a range variant of asymmetric numeral systems (Duda, arXiv:1311.2540) with a model trained once
  (`EntropyTrainer`), for small bit-packed bodies: 12-bit frequencies in four contexts chosen by the byte before (zero, below 16, low
  nibble zero, other), one state of three bytes, no allocation. A coded message has one encoding: a decode must end on the starting
  state with every byte used. One state rather than an interleaved pair because a second state costs three more bytes on every
  datagram, and a snapshot's message is far too short to gain from it. On simulated snapshot deltas of 56 bytes a frame, in a scratch
  run with the model trained on other ticks: order-0 0.71, whole order-1 0.70, four contexts 0.62, and zstd with a 4 KiB dictionary
  1.08, whose tables and block headers a message this small never repays.
- **The frame.** `[expanded]` after the hash, on a channel coding at the session's revisions: what the body decodes to, or zero
  for a body stored as it is, which stays a view of the input. A writer stores a body that coding did not make smaller or that
  would pass the ratio. The hash (S29) is over the message, not the bytes that carried it, so it also covers the decode.
- **Caps before anything is reserved (T09).** `read_frame` holds a coded body to being smaller than what it declares and within
  `max_ratio` (`BadExpansion`), and what it declares to the message's least and most, a newer writer to the channel's most
  (`Undersized`, `Oversized`). That costs one header read: no gate spent, no buffer.
- **What it costs (S6).** A coded frame costs what it expands to on the channel's, the principal's and the capability's byte gates,
  so a ratio buys no budget. Its output is reserved from the principal's held bytes alongside reassembly, and its buffer of exactly
  that size is allocated after S7 passes, so a refused frame costs no memory and an allocator's refusal holds the reader back.
  Decoding must produce exactly the declared size. `BadExpansion` closes a reliable channel and drops on an unreliable one.
- **Deltas.** A delta message keeps its own body (S28), `[sequence][distance][hash][expanded][payload]`: the header's numbers
  and hash are incompressible, so only the payload is coded, whole messages too. A reader decodes nothing for a `Stale` frame or a
  `MissingBaseline` one. What a delta rebuilds cannot be declared without spending bytes on every frame, and its work is bounded by
  the message's most anyway, so `Admission::read_delta` holds a closed byte gate first (`Throttled`, the same frame read again at
  `retry_at_ns`) and charges what it did expand to afterwards, paid by the wait that follows.
- **Training a model.** `ceridc model train --kind entropy|dictionary --samples <dir> --out <model>` trains on a
  directory of messages, one per file in name order, holding exactly what the channel codes (an encoded message, or a
  delta's payload as `delta_encode` writes it): `EntropyTrainer` for entropy, `zstd_train_dictionary` into
  `--dictionary-bytes` (default 4096, from 256 to 1 MiB) for a dictionary. Every `--holdout`th file (default 5; 0 for
  none) is left out of training and measured apart, so the report says what the model does on messages it never saw.
  `ceridc model measure --model <f>` measures any model, a raw dictionary included. Both load the model through
  `BodyModel`, code every sample with `BodyCoder` exactly as a writer would (stored as it is when coding does not make
  it smaller), decode each back, and print the hash, the bytes sent against the plain bytes in each set, the widest
  ratio, and the schema's `models` entry with `max_ratio` the least power of two above that ratio (a message coded
  wider is only stored); a dictionary trained on less than ten sample bytes per byte of room, which zstd asks for, is
  reported `small-corpus`. The model is written last, whole or not at all; every refusal is typed and writes nothing.
  Samples are bounded (64 MiB a message, 1 GiB together); a run trains once, so the same samples give the same bytes.
- **Evidence.** `test_entropy.cpp`: bytes from `scripts/gen-entropy-vectors.py`, a restatement sharing no code, every state a
  one-byte message can decode from, the cost held within 1% of the model's entropy. `test_zstd_messages.cpp`. `test_coded_frames.cpp`:
  each form at every split, each cap at its boundary with what it spends, gates charged the expanded size, every byte of a coded frame
  flipped, bind's refusals, deltas on a path with loss, repeats and overtaking. `crd-fuzz-compression-messages` and
  `crd-fuzz-net-coded-frames`: a restated header rule and decode decide every verdict, every budget comes back
  ([session](../sessions/2026-11-07-net-3-coded-bodies.md)). `test_ceridc_model.cpp`: trained on the coded-frame tests'
  deltas the tool writes the model `coding_test.json` pins, byte for byte; a measured raw dictionary reports the hash
  that schema pins; sent bytes equal crd-net's coder's; training is deterministic; each refusal, and the real binary
  ([session](../sessions/2026-11-08-net-3-model-training.md)).

<a id="key-logging"></a>
### Key logging

**S19. RFC 9850 key logging exists only in non-shipping builds**
([tls.hpp](../../engine/foundation/crypto/include/crd/crypto/tls.hpp),
threat T22; RFC 9850 read 2026-11-02, register entry `tls.keylog`). A test decrypts its own captures; nothing else
may hold a session's keys:

- **The sink.** `TlsConfig::key_log` (a function and its user pointer) receives each line the provider writes for
  every session and QUIC handshake of the context, `<label> <client random> <secret>` in lower-case hex without a
  terminator, on the thread driving the session inside the call that derived the secret. The exporter secrets
  (EXPORTER_SECRET, and EARLY_EXPORTER_SECRET should a provider log it) reach it only with `key_log_exporters`, RFC
  9850 section 6's separate authorization: they yield every exporter value a channel binding or capability binding
  relies on. No environment variable turns logging on (section 6: whoever
  controls the launch would control the keys); a line is a key and never enters a diagnostic record.
- **Compiled out of shipping.** `CRD_TLS_KEY_LOG` (crd-crypto's private definition from the shipping condition) is 0
  in a shipping build: the forwarding code is not compiled, the provider's key log functions are poisoned in
  tls.cpp (`#pragma GCC poison`, which clang and clang-cl read too, and MSVC's `#pragma deprecated` under `/WX`), so
  any use fails to compile, and a
  context given a sink is refused (`BadConfig`), never silently left unlogged. `tls_key_log_compiled()` answers
  which build this is; crd-crypto-tests derives its own expectation from the shipping condition and checks it on
  every lane, the shipping lanes included (the CI guard).
- **The labels.** The provider logs CLIENT_EARLY_TRAFFIC_SECRET (a client offering early data, a server accepting
  it), both handshake traffic secrets, both application traffic secrets and EXPORTER_SECRET, with the inner
  ClientHello's random once ECH is accepted and the outer one's otherwise. It never logs EARLY_EXPORTER_SECRET,
  ECH_SECRET or ECH_CONFIG (the ECH HPKE context is the provider's), which RFC 9850 lets an implementation omit; the
  register entry records it, and the provider is not patched.

Evidence: `test_tls.cpp` (the build's expectation and every refusal; both ends' lines equal for each AEAD, the
ClientHello's random on each, the server's EncryptedExtensions and the client's first application record opened
under the logged secrets by an HKDF-Expand-Label written from the RFC, and only under them; every exporter value
derived from EXPORTER_SECRET), `test_quic_handshake.cpp` (in QUIC versions 1 and 2 and each AEAD, a packet sealed
under the keys of each logged secret opening under the reading end's keys), `test_tls_early.cpp` (the early secret
at the client and at an accepting server only), `test_tls_ech.cpp` (the inner random when accepted, the outer one at
both ends when rejected) and `tls_interop.py` (each established connection's lines equal to OpenSSL 4.0's key log
both ways, over records and QUIC, with ECH and with early data).

<a id="tls-policy"></a>
### The policy generation in sessions

**S20. Every session runs under the installation's policy generation**
([tls.hpp](../../engine/foundation/crypto/include/crd/crypto/tls.hpp), threats T04 and T05, decision D7; 2026-11-03).
The generation's rules ([policy wire](#policy-wire)) are enforced where keys are agreed, not only stored:

- **The store.** `TlsConfig::policy` names the installation's `PolicyStore` and `policy_scope` the sessions'
  scope: `CeridServices` for a Cerid service's own links, `Everywhere` otherwise. A scope without a store, or one
  this build does not know, is `BadConfig`. Without a store a context uses its lists as configured (tests and tools;
  a product always names one).
- **Each session takes a snapshot when it starts** (TlsSession and QuicHandshake alike) and keeps from the context's
  groups, AEADs and peer signature algorithms those the generation does not refuse at that time in its scope, the
  preferred ones first, each kind in the configured order, set on its own provider connection. So a refused
  algorithm leaves a client's offer and a server's acceptance (a peer offering only it finds no common group, no
  common AEAD or no signature the client verifies), a server's preference follows the generation, and a ticket whose
  server key is of a refused algorithm resumes nothing (the pinned-key check reads the session's narrowed list). A
  session whose own credential is refused, or with a list left empty, is `PolicyRefused` before a byte is sent; a
  store without a usable generation refuses everything (freshness, decision 3 of the policy wire).
- **Running sessions** keep their keys until their next key update (the live swap of [agility](#agility)). At that
  moment, a stream session's own update (`update_keys`, or the one `send()` makes before its records, checked
  before any record so a refused send writes nothing) and the peer's KeyUpdate (`read()`), the session checks its
  negotiated group, AEAD, peer key algorithm and credential against the store again (`check_policy`) and, when one
  is refused, queues close_notify and is Closed with `PolicyRefused`. QUIC has no TLS KeyUpdate: its transport
  calls `check_policy` before each `QuicPacketKey::update` and closes the connection on `PolicyRefused` (4.2a).
- **HPKE and MLS suites** follow the same generation: ECH's by [S21](#tls-ech-policy) and a group's cipher suite by
  [M14](#mls-policy).

Evidence: `test_tls_policy.cpp` (a server's preference following the generation; a preferred AEAD leading a
client's offer; a refused group out of a client's offer and a server's acceptance; refused AEADs and a refused server key; every `PolicyRefused` before a byte, a
refused credential serving again under the next generation and an empty store; Cerid service contexts refusing
classical-only key exchange while other contexts accept it, and the scope's configuration refusals; a ticket of a
refused server key not resuming; a generation applied mid-session reaching it at its own key update, at the update
`send()` makes and at the peer's, and an allowed one changing nothing; a QUIC handshake under the policy and its
transport's check), `test_policy.cpp` and `crd-fuzz-crypto-policy` (scopes, format 2 and the N-1 reader).

<a id="tls-ech-policy"></a>**S21. ECH's HPKE suites run under the policy generation**
([tls.hpp](../../engine/foundation/crypto/include/crd/crypto/tls.hpp), threats T04 and T15, decision D7; 2026-11-03). A suite is judged as a whole: `PolicySnapshot::status` over its
algorithms is Refused when one is, Preferred when all are, Accepted otherwise (an HPKE KEM is named as decision H2
names it, so DHKEM(X25519) is X25519: classical-only key exchange).

- **A client** given ECH configurations (its list or a server's retry configurations) hands the provider, at each
  session's start, only those of version 0xfe0d whose KEM it implements (DHKEM(X25519, HKDF-SHA256)) and whose every
  cipher suite it could pick (HKDF-SHA256 with AES-128-GCM, AES-256-GCM or ChaCha20-Poly1305) the generation allows in
  the context's scope: the provider, not Cerid, picks among a configuration's suites, so one refused suite drops the
  configuration. The preferred configurations lead, each kind in the list's order. A client left with none is
  `PolicyRefused` before a byte, as it would never send a hello without ECH; so once classical-only key exchange is
  refused for Cerid services, a service client given ECH configurations starts nothing until its provider's ECH takes
  a post-quantum KEM.
- **A server** cannot steer the suite a client picks from what it publishes, so a server context whose ECH keys (the
  previous ones included) publish a refused algorithm runs no session (`PolicyRefused`), as one with a refused
  credential does. `TlsEchKey::init` therefore takes the AEADs a key publishes (one to three, AES-128-GCM and
  ChaCha20-Poly1305 by default) and writes the ECHConfig itself; `hpke_codepoints` and `hpke_suite_of` map a suite to
  the HPKE registries and back.

Evidence: `test_tls_ech.cpp` (a key's AEAD list in its ECHConfig and its refusals; a client skipping a configuration
with one refused suite, leading with a preferred one and keeping the list's order; a Cerid service client refused
where another client offers ECH; every AEAD or the KDF refused; retry configurations filtered, refused and accepted;
a server publishing a refused AEAD refused and one publishing allowed ones serving) and `test_policy.cpp` (the combined
status).

<a id="hpke"></a>
### Hybrid public key encryption

**H1. HPKE is RFC 9180's construction over the provider's primitives**
([hpke.hpp](../../engine/foundation/crypto/include/crd/crypto/hpke.hpp), `crypto.hpke`). MLS encrypts path secrets,
Welcome secrets and external initialisations with HPKE in base mode, single shot (RFC 9420 section 5.1.3), and its
suites need DHKEM over P-256 and P-384 as well as X25519. AWS-LC's HPKE has DHKEM(X25519) and ML-KEM only, and no
DeriveKeyPair, so one implementation of the RFC's steps serves every KEM: DHKEM (section 4.1) over `AgreementKey`,
its DeriveKeyPair (section 7.1.3; rejection sampling of the scalar for the NIST curves) and the key schedule
(section 5.1) over HKDF, the first message of a context over `AeadKey`. No primitive is Cerid's; the provider's own
HPKE stays inside its TLS stack for ECH.

- **Interface.** A KEM is named by its group (`X25519`, `Secp256r1`, `Secp384r1` for DHKEM(X25519, HKDF-SHA256),
  DHKEM(P-256, HKDF-SHA256) and DHKEM(P-384, HKDF-SHA384)), the KDF by an HKDF identifier and the AEAD by its own
  (`HpkeSuite`); the RFC's codepoints are generated from the register. `HpkeKey` (generate, `derive`, `from_private`
  in SerializePrivateKey form, `public_key`, `open`, `export_secret`), `hpke_seal` and `hpke_export`: SetupBaseS and
  SetupBaseR with the context's Export (section 5.3; exporter_secret from the key schedule, then LabeledExpand "sec"
  with the exporter context, 1 to 255 Nh bytes), which an MLS external joiner's init secret is (RFC 9420 section 8.3).
  Only sequence number 0 exists: MLS opens one message per context, and no consumer needs a context's later messages
  (or the PSK and authenticated modes). The encapsulation, decapsulation and key schedule are each written once and
  shared by sealing, opening and exporting.
- **Validation** (section 7.1.4). An EC encapsulation or recipient key must be an uncompressed point on the curve
  (`BadKey`); an X25519 one giving the all-zero secret is `WeakSecret`; a ciphertext that does not authenticate is
  `Forged`; every refusal zeroes the outputs. A DHKEM's DeriveKeyPair takes at least Nsk bytes.
- **Secrets and allocation.** The DH output, the shared secret, the key schedule's secret, key and nonce live on the
  stack of one call and are zeroed before it returns. A labelled input is laid out in a 256-byte inline buffer and,
  beyond it, once from the default allocator (an MLS group context as info); the buffer is zeroed on release.

Evidence: `test_hpke.cpp` against RFC 9180's `test-vectors.json` (as the pinned AWS-LC carries it): the six
base-mode vectors of the profile (DHKEM(P-256) and DHKEM(X25519) with HKDF-SHA256 and each AEAD) for DeriveKeyPair
of both key pairs, the private keys' serialization, the opening of the first message and its 18 exported values (an
empty, a one-byte and a word exporter context each), a later message refused, and the 26 other base-mode suites
refused as outside the profile; round trips over six suites (P-384 with both KDFs and both AEAD families included)
with every changed input forged; exports of 1, Nh and 255 Nh bytes agreeing on both sides of the six suites, another
context, info, length, key or KDF deriving another secret; an info beyond the inline buffer; every refusal;
`test_mls.cpp`'s crypto-basics and key-schedule vectors (DHKEM(P-384) opening and DeriveKeyPair); and
`crd-fuzz-crypto-mls`'s round trips with any bit changed.

**H2. The post-quantum KEMs** (draft-ietf-hpke-pq-05, `crypto.hpke-pq`; the hybrids of
draft-irtf-cfrg-concrete-hybrid-kems-03 over draft-irtf-cfrg-hybrid-kems-12's CG framework, `crypto.hybrid-kems`):
the post-quantum MLS suites (`mls.pq-ciphersuites`, M2) and every later HPKE consumer need them, and no provider in
the policy has them with DeriveKeyPair, so `hpke.cpp` composes them from the provider's ML-KEM (`KemKey`, seeds d ||
z), key agreement and SHA-3 (`sha3_256`, `shake256`, `crypto.sha3`), as H1 does DHKEM.

- **Names.** A KEM is named by the provider identifier of its components, so no identifier is added: `MlKem768` and
  `MlKem1024` are ML-KEM-768 and ML-KEM-1024 (0x0041, 0x0042); `X25519Mlkem768`, `Secp256r1Mlkem768` and
  `Secp384r1Mlkem1024` are MLKEM768-X25519 (X-Wing, 0x647A), MLKEM768-P256 (0x0050) and MLKEM1024-P384 (0x0051), as
  `X25519` names DHKEM(X25519, HKDF-SHA256). A TLS hybrid group under the same identifier concatenates its secrets
  (`tls.hybrid-kex`); the HPKE KEM is the combiner's construction, which only HPKE computes. ML-KEM-512 (0x0040) is
  below the policy's ML-KEM-768 floor and the single-stage SHAKE and TurboSHAKE KDFs (0x0010 to 0x0013) serve no MLS
  suite: both are refused as outside the profile.
- **Keys.** An ML-KEM's private key is its 64-byte seed and a hybrid's the 32-byte seed SHAKE256 expands into
  seed_PQ || seed_T (Group_T.Nseed: 32 for X25519, 128 for P-256, 48 for P-384), the ML-KEM key of seed_PQ and the
  scalar Group_T.RandomScalar(seed_T) (the first Nscalar-byte chunk in [1, n - 1]); `HpkeKey` keeps the expanded
  halves, which zero themselves on clear, move and destruction, and `from_private` takes the seed. DeriveKeyPair is SHAKE256's
  LabeledDerive(ikm, "DeriveKeyPair", "", Nsk) under the KEM's suite_id (draft-ietf-hpke-hpke-03 section 4.4: ikm,
  "HPKE-v1", suite_id, the label with its two-byte length, L). Its input is at least 32 bytes, the strength of every
  such KEM, not Nsk: an MLS suite of HKDF-SHA384 derives node keys from 48-byte secrets, fewer than an ML-KEM's
  64-byte Nsk (RFC 9180's "SHOULD have length at least Nsk" is a recommendation MLS itself does not meet).
- **Encap and Decap.** ML-KEM's are FIPS 203's (an encapsulation key failing the input check is `BadKey`; a
  ciphertext of the right length always decapsulates, by implicit rejection, so a changed one is `Forged` at the
  AEAD). A hybrid encapsulates to ek_PQ with ML-KEM, takes an ephemeral scalar from Group_T.Nseed fresh random bytes,
  sends ct_PQ || ct_T and keys the schedule with SHA3-256(ss_PQ || ss_T || ct_T || ek_T || label). A NIST-curve
  element or recipient half off the curve is refused explicitly (`BadKey`: a public input, the generic draft's
  section 4.2); an X25519 half is any 32 bytes and its all-zero result is the secret RFC 7748 computes, which the
  combiner binds, as X-Wing specifies (`AgreementKey::derive` leaves those zeros in its output when it reports
  `WeakSecret`): refusing it would split a group whose other members follow the specification. Nsecret is 32 bytes;
  the key schedule is RFC 9180's over the suite's HKDF.
- **Checks.** `hpke_check_public_key` is the check a long-lived key gets once when it enters shared state: the
  agreement's check for a DHKEM, FIPS 203's input check for ML-KEM (`check_kem_public_key`) and for a hybrid's
  post-quantum half, the curve check for its NIST-curve half. MLS's leaf, init and node keys go through it.
- **No derandomized encapsulation.** The draft's vectors fix the encapsulation randomness (ikmE) to check a sender
  byte for byte; Cerid offers no entry point that takes it, so no caller can reuse an ephemeral. The vectors hold the
  recipient side byte for byte (DeriveKeyPair, the serialized seeds, Decap, the combiner, the key schedule, every
  message and export), and the sealing side is held to it by round trips: every byte of `enc` reaches the
  recipient's combiner or ML-KEM decapsulation.

Evidence: `test_hpke.cpp` against draft-ietf-hpke-pq's `test-vectors.json` at its draft-ietf-hpke-pq-05 tag
(`hpke-pq-vectors` in `cmake/pins.json`): the five vectors of the profile (ML-KEM-768, ML-KEM-1024, MLKEM768-X25519,
MLKEM768-P256 and MLKEM1024-P384 with HKDF) for DeriveKeyPair, the serialized private key (z included, through
implicit rejection), the opening of the first message, the nine later messages refused and the 25 exported values,
and the eight others refused as outside the profile; round trips and exports over the five KEMs; the lengths of
every KEM; DeriveKeyPair's 32-byte floor; moves; implicit rejection; an ML-KEM key failing FIPS 203's input check;
X-Wing's all-zero element and recipient half; NIST-curve halves off the curve; the P-256 half's rejection sampling
(a seed whose first scalar chunk lies above the order); `test_provider.cpp` against FIPS 202's examples for SHA3-256
and SHAKE256; `crd-fuzz-crypto-mls`'s HPKE mode over every suite of the profile.

<a id="mls"></a>
### MLS

**M1. Cerid implements MLS** (RFC 9420; [mls.hpp](../../engine/foundation/crypto/include/crd/crypto/mls.hpp),
`mls.protocol`) over the provider interface, in `crd-crypto` beside the TLS and QUIC integration it shares keys and
policy with. The vetted implementations are Rust (OpenMLS, AWS's mls-rs) or C++ with exceptions, owning STL containers
and an OpenSSL dependency (Cisco's MLSpp); none fits the engine's allocators, error model and zero-allocation message
path, and none has the post-quantum suites behind Cerid's policy generations. MLS is a protocol over primitives the
provider already runs (HPKE per H1, HKDF, AEAD, signatures), as TLS's key schedule is over the provider's; the MLS
working group's test vectors, which OpenMLS, MLSpp and the other implementations generate and check, hold every layer
to the byte, and live interoperability with OpenMLS and MLSpp (M4) proves the whole.

**M2. The profile.** The suites whose every algorithm the provider implements: 0x0001
MLS_128_DHKEMX25519_AES128GCM_SHA256_Ed25519 (mandatory to implement), 0x0002 MLS_128_DHKEMP256_AES128GCM_SHA256_P256,
0x0003 MLS_128_DHKEMX25519_CHACHA20POLY1305_SHA256_Ed25519 and 0x0007 MLS_256_DHKEMP384_AES256GCM_SHA384_P384 (the
high-assurance suite). 0x0004 to 0x0006 need X448, Ed448 or P-521, which no provider in the policy implements, and
are refused. The suites' hash is their KDF's (`kdf_hash`), as is the MAC's. The post-quantum suites of
draft-ietf-mls-pq-ciphersuites-08 (`mls.pq-ciphersuites`, pinned 2026-11-02 at -07, re-pinned 2026-12-15 at -08 with
the same codepoints) are in the table since 2026-11-02, over
HPKE's KEMs (H2): 0x0010 and 0x0011 (X-Wing, Ed25519; AES-128-GCM with SHA-256, AES-256-GCM with SHA-384), 0x0012
and 0x0013 (MLKEM768-P256, ECDSA P-256; the same two), 0x0014 (MLKEM1024-P384, ECDSA P-384), 0x0015 to 0x0017
(ML-KEM-768 with Ed25519 and with ECDSA P-256, ML-KEM-1024 with ECDSA P-384; AES-256-GCM, SHA-384), and 0x0020 to
0x0022 (X-Wing with ChaCha20-Poly1305 and ML-DSA-44, ML-KEM-768 with ML-DSA-65, ML-KEM-1024 with ML-DSA-87; SHA-384),
ML-DSA signing purely with an empty context and its keys in FIPS 204's encoding, as the draft says. IANA does not list
their codepoints yet, so the register keeps them unverified and the table names them through
`iana::unverified`; since 2026-11-03 the entry is implemented under the register's dated `awaiting_iana` record
(user order 2026-11-03, [registers](registers.md#awaiting-iana)), which switches to IANA's values when it lists
them. A post-quantum suite's keys and messages are an
order of magnitude larger: an HPKE public key or encapsulation of up to 1665 bytes (MLKEM1024-P384), and an ML-KEM's
encapsulation is shorter than its public key (Nenc 1088 against Npk 1184 for ML-KEM-768), so every kem_output (an
UpdatePath's, a Welcome's, an ExternalInit's) is sized by Nenc and every key by Npk; a signature public key of up to
2592 bytes and a signature of up to 4627 (ML-DSA-87). One buffer of each maximum (`kMaxNodeKeyBytes`,
`kMaxEncapsulationBytes`, `kMaxSignatureKeyBytes`, `kMaxSuiteSignatureBytes`, held to the table by a test) serves every
suite on the stack; an UpdatePath's up to 31 node keys take one allocation beside the path it writes.

**M3. Layers**, each closed against its vector file before the next builds on it:

1. The presentation language (section 2.1; `deserialization.json`): minimal variable-size vector headers up to
   2^30 - 1 (`take_varint` refuses the prefix 0b11 and every longer-than-needed form), vectors as views of the input
   and presence octets of 0 or 1, over the shared `WireReader` and `WireWriter`.
2. Array-based tree math (Appendix C; `tree-math.json`) for perfect trees of 1 to 2^31 leaves: level, width, root,
   children, parent, sibling, direct path, copath and common ancestor; any size that is not a power of two and any
   node outside the tree has no answer, so a size or an index read off the wire never reaches past the tree.
3. The labelled operations (`crypto-basics.json`): RefHash, ExpandWithLabel, DeriveSecret, DeriveTreeSecret,
   SignWithLabel, VerifyWithLabel, EncryptWithLabel and DecryptWithLabel, every label prefixed "MLS 1.0 ", every
   refusal zeroing its outputs. Labels and contexts up to 256 bytes allocate nothing.
4. The key schedule (section 8; `key-schedule.json`, `psk_secret.json`): the GroupContext's encoding,
   `EpochSecrets::advance` (a member's next epoch from the previous init secret, the commit secret and the PSK
   secret) and `join` (a joiner's from the Welcome's joiner secret), which hold the joiner, welcome, sender data,
   encryption, exporter, external, confirmation, membership, resumption, authentication and init secrets and zero the
   epoch and member secrets inside the derivation; `psk_secret` over external and resumption PreSharedKeyIDs with
   their PSKLabels (a nonce is Nh bytes, at most 65535 keys); MLS-Exporter. An epoch advances from its own init
   secret in place.
5. The secret tree and the sender data keys (sections 6.3.2 and 9; `secret-tree.json`), with the receive window of
   decision M5. Each parent's two children are derived together the first time a leaf below them is needed and the
   parent's secret is zeroed, a leaf's secret once its two ratchets hold theirs, a ratchet's once the next
   generation's is held, a key once spent or once it leaves the window (section 9.2).
6. Messages ([mls_message.hpp](../../engine/foundation/crypto/include/crd/crypto/mls_message.hpp);
   `transcript-hashes.json`, `message-protection.json`, `messages.json`): the structures a handshake message carries
   (credentials, capabilities and extensions, leaf nodes, key packages, the seven proposals, commits and update paths,
   sections 5.3, 7.2, 10, 12.1 and 12.4), decoded as views of the input with every vector header minimal, every enum
   value defined and every list a sequence of its entries, and written back byte for byte; a credential or proposal
   of a type this build does not know is its type and one opaque vector, as OpenMLS reads it. Their framing (section
   6): FramedContent, the signature over FramedContentTBS (with the GroupContext for a member and a new member
   committing), PublicMessage with a member's membership tag, and MLSMessage; the senders and content types a wire
   format admits are checked where a message is protected or verified, never where it is decoded, so every valid
   encoding round-trips. PrivateMessage (section 6.3): the next generation of the sender's handshake or application
   ratchet, a fresh random reuse guard XORed into the nonce, the content sealed under the message's own header (its
   PrivateContentAAD, so the associated data is never copied) and the sender data under the keys derived from the
   ciphertext's sample; a receiver opens the sender data, then the content under `receive_key`, checks the padding is
   all zero and only then spends the generation, so a forged or malformed message spends nothing; protecting and
   opening allocate nothing and open in place. The transcript hashes and the confirmation tag (section 8.2). Semantic
   checks of leaf nodes, key packages and commits belong to the layers below.
7. The ratchet tree and TreeKEM ([mls_tree.hpp](../../engine/foundation/crypto/include/crd/crypto/mls_tree.hpp);
   `tree-validation.json`, `tree-operations.json`, `treekem.json`; decision M7): the ratchet_tree extension decoded
   (each node of the type its position holds, the last one present, extended with blanks) and written without
   trailing blanks; resolutions and filtered direct paths (section 4.1); tree hashes held per node and recomputed
   along the nodes a change touches (7.8); parent hashes, with the original sibling tree hash computed with the
   parent's unmerged leaves blanked and dropped (7.9); the join-time checks (unmerged leaves increasing, present,
   below their parent and listed by every non-blank node between; every encryption and signature key once; every
   leaf's LeafNodeTBS signature with the group id and leaf index of update and commit leaves; every non-blank parent
   parent-hash valid relative to exactly one descendant, chains starting only at commit leaves); Add, Update and
   Remove with doubling and truncation (7.7, 12.1); merging an UpdatePath (its node count, the leaf's source and
   parent hash, a fresh leaf key and no path key held elsewhere checked before anything changes, 12.4.2); and
   TreeKEM: the committer's fresh leaf key, path secrets, node keys, signed commit leaf and HPKE ciphertexts to each
   copath child's resolution without the commit's new members under the provisional GroupContext; a receiver's
   decryption at the lowest path node above it, each derived public key checked against the path's, and the commit
   secret; a Welcome's path secret implanted at the lowest common ancestor (12.4.3.1).
8. A group and joining it ([mls_group.hpp](../../engine/foundation/crypto/include/crd/crypto/mls_group.hpp);
   `welcome.json`, `passive-client-welcome.json` and the Welcomes and GroupInfos of `messages.json`; decisions M8 and
   M9): the group's extensions (each type at most once, section 13.4; required_capabilities, section 11.1;
   external_senders, section 12.1.8.1) and the default extension and proposal types every client supports; a leaf
   node checked against its group (section 7.3: its source where it appears, an encryption key every agreement can
   use, its credential with the Authentication Service, its own credential type and non-default extensions listed,
   every GroupContext extension and required capability supported, a key-package leaf's lifetime) and the credential
   types of a whole tree (section 13.3); a key package checked against its group (section 10.1, its signatures over
   the leaf and over KeyPackageTBS) and KeyPackageRef; GroupInfo, GroupSecrets and Welcome decoded and written back,
   GroupInfoTBS signed and verified; the committer's Welcome (the GroupInfo sealed under the welcome key and nonce,
   then each new member's GroupSecrets sealed to its init key with the sealed GroupInfo as context); and a member's
   group state: a new group (section 11) and one joined from a Welcome (section 12.4.3.1).
9. Proposals and commits ([mls_group.hpp](../../engine/foundation/crypto/include/crd/crypto/mls_group.hpp),
   `mls_commit.cpp`; `passive-client-handling-commit.json`, `passive-client-random.json`; decision M10): a member's
   messages of an epoch processed (section 6's framing, the membership tag or the PrivateMessage opened in place, the
   signature under the sender's leaf, an external sender's key or a new member's key package), a proposal cached
   under its ProposalRef (section 5.2) when its sender may send its type (section 12.1.8), application data read, and
   a commit's list checked as section 12.2 says (the committer's own Update or removal, repeated Updates and Removes of
   a leaf, repeated PSKs and GroupContextExtensions, an ExternalInit, a type outside the profile), applied in section
   12.3's order to a copy of the tree with each proposal checked against the new extensions (an Update's leaf, its
   signature and new key; an Add's key package; every kept member's support of new extensions), its path checked and
   merged and decrypted under the provisional GroupContext, the new tree's keys and credential types, the key schedule
   with the PSKs and the confirmation tag: the next epoch staged, which `Group::merge` makes the group's. The
   committer's side builds the same list (the cached proposals section 12.2 prefers and its own by value), the path
   when required or asked for, the commit signed and protected, the new epoch's GroupInfo signed and the Welcome with
   each joiner's path secret and every PSK. Proposals and application data are sent too (`propose`, `propose_update`,
   `protect`), and a member's own Update's key is kept until a commit adopts the leaf.
10. a. External joins ([mls_group.hpp](../../engine/foundation/crypto/include/crd/crypto/mls_group.hpp),
    `mls_commit.cpp`; no working-group vector holds one, so `test_mls_external.cpp` holds the joiner and the members
    to each other; decision M11): a member's GroupInfo of its epoch signed on demand and after each commit, carrying
    the tree and, when asked, the external_pub extension (DeriveKeyPair(external_secret)'s public key); a new member
    joins from it (`Group::join_external`): the GroupInfo's tree and members checked as a Welcome's are, the
    ExternalInit's init secret exported to the external key (section 8.3), an optional Remove of its own former leaf
    (a resync) and PSKs, the leftmost free leaf (section 12.4.2) with a fresh path, the commit signed under the
    GroupInfo's GroupContext as a PublicMessage without a membership tag, the new epoch confirmed and its GroupInfo
    signed by the joiner; members process it as any commit (the sender's key the path leaf's, the list exactly one
    ExternalInit, at most one Remove and PSKs, none by reference, the leaf placed and checked, the key schedule from
    the init secret decapsulated with the epoch's external key) and every replaced leaf, by an Update, a path or a
    resync, is accepted only as its predecessor's successor (section 5.3.1's
    `AuthenticationService::valid_successor`).
    b. Reinitialization and subgroup branching
    ([mls_group.hpp](../../engine/foundation/crypto/include/crd/crypto/mls_group.hpp), `mls_commit.cpp`; no
    working-group vector holds a ReInit commit or a resumed Welcome, so `test_mls_resume.cpp` holds the creators and
    joiners to each other and to a hand-made committer; decision M12): a ReInit proposed, committed alone and merged,
    which ends the group (sections 12.1.5, 12.2 and 12.4.2); the new group of a ReInit (`Group::reinit`) or a subgroup
    (`Group::branch`) created with its first commit of Adds, the reinit or branch PSK and a path; a joiner's checks of
    a resumed group (section 12.4.3.1: the only such PSK, from the prior group it names, epoch 1, the ReInit's or the
    prior group's parameters, and the members).
    c. HPKE's post-quantum and hybrid KEMs, the precondition of the post-quantum suites (decision H2; the
    working group's draft-ietf-hpke-pq vectors), with the register pins of the four drafts and the key check every
    MLS key now passes (`hpke_check_public_key`).
    d. The post-quantum suites in the table (M2), with every kem_output sized by Nenc and the buffers sized for
    the largest keys and signatures; every behavioural suite of the layers above runs in all fifteen suites (no
    working-group vector holds a post-quantum suite).
    e. GREASE (section 13.5; decision M13).
    f. Live interoperability with MLSpp (M4, amended): the four shared suites, both libraries in each role.
    g. Live interoperability with OpenMLS (M4, amended): the three shared suites, both libraries in each role, the
    pinned Rust toolchain and OpenMLS 0.9.2's locked crates; key packages checked as section 10 says (M13).

**M5. The receive window** (RFC 9420 section 9.2 leaves its size to the application). OpenMLS's defaults: a receiver
keeps the keys of the 5 generations below the next unconsumed one of each ratchet (late and reordered messages) and
derives at most 1000 generations ahead of it, so a forged generation costs a bounded chain before the message fails
to open; both are settable per tree, up to 1024 and 65536. A key is read without changing the tree (`receive_key`)
and spent only after its message authenticated (`consume`), so a forged message spends nothing. Generation g lives in
slot g mod the window, every slot of the window holds a kept or a spent generation, and so a spent generation is
Replayed and a dropped or too distant one OutOfWindow (a new `CryptoError`) in constant time. A tree allocates once
when its epoch starts (per leaf two node secrets, two ratchets and twice the window's slots, about 0.7 KiB with the
default window) and nothing on the message path; it has at most 2^20 leaves (about 0.7 GiB), a group size no
deployment of MLS approaches and a bound on what a hostile tree size can claim. A sender's own ratchet hands out its
generations in turn (`send_key`) and is Exhausted past 2^32 - 1, when the group must start a new epoch.

**M7. Tree state and staged keys.** A RatchetTree owns each node's encoding, so the messages it came from need not
outlive it, and holds every node's tree hash and two occupancy bits (a non-blank node below, for resolutions and
filtered direct paths; a non-blank leaf below, for truncation), recomputed along the path a change touches: the root
hash is a read, and a 2^20-leaf tree changes in O(log n) hashes. Every refusal leaves a tree as it was (checks run
before anything changes; the encodings a change writes are built first); ProviderFailure empties it rather than leave
stale hashes. A commit's keys are staged: create_update_path and process_update_path write the new leaf key, the path
keys and the path and commit secrets into a PathUpdate, which PathKeys::apply takes only once the commit is confirmed
(section 12.4.2's confirmation tag), so a commit refused late changes no key; `prune` drops the keys of nodes a
proposal blanked or replaced (section 7.5's deletion). A received path's derived public keys are compared with the
path's, so a committer cannot hand members a secret that disagrees with the keys it published. Parent-hash validity
at join takes RFC 9420's top-down form: every non-blank parent valid relative to exactly one of its children's
descendants.

**M8. Validation against a group.** What RFC 9420 leaves to the application is the caller's, never read here:
the time (`LeafPolicy::now`, so a vector's or a recording's leaves stay checkable years later), the maximum total
lifetime of a key-package leaf (section 7.2's MUST: `kDefaultMaxLifetime`, OpenMLS's default key package lifetime of
twelve weeks and its one-hour margin, so the two accept each other's packages; settable per group, the working
group's vectors use a year and forever), whether a joiner checks the lifetimes of key-package leaves already in the
tree (section 7.3's RECOMMENDED: on by default; a group whose members update less often turns it off), whether a
credential binds acceptable identifiers to its key (section 5.3.1's Authentication Service, an interface the
application implements: asked for every member's credential when joining, each added member's and each external
sender's), and which pre-shared keys and groups a member holds (a `GroupStore`). A leaf's or init key's encryption
key must be one every encapsulation can use (`hpke_check_public_key`: an uncompressed point on the curve, an
X25519 key not of small order; decision H2 for the post-quantum KEMs), checked once when it enters the group, since every later commit encrypts to it and a key
that cannot be encrypted to would stop the group; the same holds for every parent key a joiner receives. Whether a
leaf's capabilities name the group's version and cipher suite is not checked: sections 7.3 and 10.1 do not ask it,
choosing the best suite all members support is the creator's duty (section 11), and the working group's suite-7
welcome key package lists suites 1 to 6 only. Default extension and proposal types are supported whether or not a
list names them. Section 13.3's credential rule is checked over the whole tree in time linear in the leaves and their
lists (each type in use found once, each member's list marked and cleared again).

**M9. Group state and joining.** A `Group` holds one member's epoch: the GroupContext's fields (owned, so the
messages they came from need not outlive them), the ratchet tree, the member's path keys, the epoch secrets, the
secret tree and the interim transcript hash. A new group's epoch 0 comes from a fresh random init secret with no
commit or PSK secret, so its epoch secret is a fresh random value (section 11); its confirmation tag is over the empty
confirmed transcript hash. Joining runs section 12.4.3.1 in its order: the Welcome opened for the member's key
package (`open_welcome`: its KeyPackageRef, the init key checked against the package, the GroupSecrets decrypted with
the sealed GroupInfo as context, the PSKs looked up in the store and named once each, the GroupInfo opened under the
welcome key and nonce, which `welcome_secret` and `welcome_key` derive before the GroupContext is known), then the
group id the member must not already hold, the tree (the one the member fetched, or the GroupInfo's ratchet_tree
extension) whose root hash is the GroupContext's, the GroupInfo's signature under its signer leaf, the tree's
join-time checks (M7) and M8's checks of every member (on the member's own leaf, which is its package's, that is
section 13.4's rule that a joiner supports every GroupContext extension; a separate check proved redundant), the
member's own leaf (found by its encryption key, then compared whole) and its private keys, the path secret implanted
at the lowest common ancestor of the signer's and the member's leaves, the epoch's secrets and the confirmation tag.
A refusal anywhere leaves the group empty. A resumption PSK of usage reinit or branch is taken only from the prior
group the joiner names, whose rules decision M12 checks. Every Welcome of one commit must seal the same GroupInfo,
since the key and nonce are the joiner secret's.

**M10. Epoch messages and commits.** A received message is processed whole into a `ReceivedMessage` that owns its
bytes (a PrivateMessage opens in place); a commit is staged, not applied: `StagedCommit` holds the next epoch (tree,
extensions, transcript hashes, secrets, secret tree), the path's keys for the member and the committed proposals'
encodings, so the application may read the proposals and apply its own rules (section 12.2 lets it) before
`Group::merge` takes it in constant work (the past epoch's resumption PSK kept, the member's path keys pruned and the
path's applied, an own Update's kept key adopted, the cache dropped). A committer stages its own commit the same way
and merges it once the delivery service accepted it; its own commit echoed back is Replayed, and a staged commit of
an epoch the group left is OutOfWindow. Nothing of the group changes before a merge but a PrivateMessage's spent
generation (section 9.2). What RFC 9420 leaves to the application is bounded per group (`GroupConfig`): at most
`pending_proposals` cached proposals per epoch (256 by default, up to 65536; Exhausted past it, so a flood of
proposals costs bounded memory), and the resumption PSKs of `resumption_epochs` past epochs (32 by default, 56
bytes each, up to 1024), which a commit's PreSharedKey proposal may inject (section 8.6): this group's own are looked
up there first, then in the store. A member's commit includes by default every cached proposal section 12.2 prefers
(a Remove over an Update of the same leaf, the latest Update of a leaf, the first of repeated Adds of one client and
of repeated PSKs, the latest GroupContextExtensions every member supports, only proposals valid on their own) and its
own by value; an Update by value would be the committer's own and is refused. A member that saw proposals commits
before it sends application data (section 12.4: `protect` is NotReady while proposals wait). A ReInit and the PSKs
of usage reinit and branch follow decision M12. A commit from a new member is an external join (decision M11).

**M11. External joins.** A new member joins by an external commit only from a GroupInfo that carries the external_pub
extension, and only a member can publish one: the key is DeriveKeyPair(external_secret) of the epoch, which no one
outside the group derives, so the GroupInfoOptions default is the tree without the key and a group is closed to
external joins until a member publishes it (`Group::group_info`, or a commit's GroupInfo, with `external_pub`). The
joiner checks the GroupInfo as a Welcome's (its signature under the signer's leaf, the tree's root hash and join-time
checks, every member's leaf), takes its confirmed transcript hash and derives the interim hash from its confirmation
tag, which only the signature vouches for (a joiner holds no confirmation key), and checks its own commit as the
members will (the list, its leaf as a commit leaf at the leftmost free leaf, the new tree's keys and credential
types), so a commit it sends is one the members take. A joiner has no epoch before its commit, so staging buys
nothing: `join_external` leaves the group at the epoch its commit begins, and when the delivery service refuses the
commit (another commit won the epoch, OpenMLS's and MLSpp's race) the application drops the group and joins again from
a newer GroupInfo; members see the losing commit as OutOfWindow. A resync (the joiner's Remove of its own former leaf)
is accepted only when the Authentication Service judges the new credential a successor of the removed leaf's (section
5.3.1's rule, which the same check now enforces for every Update and every commit path), so a stranger cannot take a
member's place by removing it; a former state that still runs processes the commit as its own removal. The external
commit always carries a path (section 12.4.3.2), its proposals are by value only, and the receiver checks the
ExternalInit's kem_output is Npk long before any key work; a kem_output no agreement can use is BadKey or WeakSecret,
and one that decapsulates to another init secret fails at the confirmation tag (Forged). The joiner's PSKs come from
its store alone (it holds no resumption secret of the group).

**M12. Reinitialization and branching** (RFC 9420 sections 11.2, 11.3, 12.1.4, 12.1.5, 12.2, 12.4.2 and 12.4.3.1). A
ReInit is a proposal like the others (a member's `propose`, or an external sender's), valid on its own when its version
is no older than the group's and it names each extension once; its cipher suite is the new group's creator's to judge,
so a ReInit to a suite or a version this build does not implement still ends the group, and `reinit` refuses it then
(Unsupported). A commit holds a ReInit only alone (section 12.2). A member's default list takes the latest valid cached
ReInit only when nothing else is committed, by reference or by value: section 12.2 prefers the other proposals, and the
ReInit is proposed again in a later epoch. Merging a ReInit's commit ends the group (`Group::ended`): it keeps the
epoch's secrets and the ReInit, sends nothing (NotReady) and takes no message (OutOfWindow), as section 12.4.2 requires,
and a ReInit's commit never publishes the external key. Any member of the ended group creates the new group
(`Group::reinit`, section 11.2's step 3), and any member of a group, ended or not, a subgroup (`Group::branch`, section
11.3; from an ended group, a way on when its ReInit names what this build cannot create): a group created as section 11
says, then its first commit (an Add per other member, the PSK of usage reinit or branch, and a path), merged at once,
since the creator is the whole group at epoch 0 and no delivery service can refuse that commit. The PSK names the prior
group at its current epoch: for a reinit, the epoch the ReInit's commit began, as section 11.2 requires; for a branch,
the epoch the member branches from, so a member that moved on is never brought into a branch of a past epoch. It carries
a fresh Nh-byte nonce (section 11.3), and its secret is the prior group's resumption secret, never the store's. A reinit
or branch key is accepted only in that first commit (section 12.1.4) and, in a Welcome, only once and only from the
prior group the joiner names (`Group::join`'s `prior`; section 12.4.3.1). The joiner then checks what section 12.4.3.1
lists: epoch 1; for a reinit, the ReInit of the prior group's last commit and its group id, version, cipher suite and
extensions; for a branch, the prior group's version and cipher suite; and the members. Membership "according to the
application" is the Authentication Service's `valid_successor`, its judgement that two credentials present one member:
each member of the new group matches a distinct member of the prior group, and for a reinit every prior member is
matched. Section 12.4.3.1 alone asks only that every prior member be in the new group; that each new member also be a
prior one is Cerid's rule, from section 11.2's "same membership", so a peer's reinitialization that adds a member is
refused (Forged) by design. The matching costs O(n·m) judgements, since the application's equivalence has no order to
sort by. The creator checks its own new group the same way before it returns the Welcome. A reinitialization may keep
the prior group's id, and then the store's repeat check spares that id: the member takes no further part in the group
the ReInit ended.

**M13. GREASE** (RFC 9420 section 13.5). The fifteen reserved values 0x0A0A to 0xEAEA (`grease`, `random_grease`; 0xFAFA
is private use). A sender puts random ones where receivers ignore unknown values: Cerid adds an empty extension of a
random GREASE type to every GroupInfo it signs (`GroupInfoOptions::grease`, on by default, none added beside an
application's own), and an application adds them to its leaves' capabilities and extensions and its key packages'
extensions, which the API takes as written (the tests' members all do), each extension of a type the leaf's capabilities
list: section 10 makes that a MUST for a key package's extensions as section 7.2 does for a leaf's. `sign_key_package`
signs a package as written (as `sign_leaf_node` does a leaf), and `check_key_package` refuses one with an unlisted
extension type (Unsupported), as OpenMLS does: a committer that let one in would split a group whose other members check
it on the Add (MLSpp's packages break the rule by construction: TP-11). A receiver gives them no special processing: an
unknown capability and a GroupInfo's unknown extension are ignored, and a leaf's or a key package's extension of a
GREASE type is accepted when the leaf's capabilities list it. Section 13.5 forbids them in a proposal's or a
credential's type and in a GroupContext's extensions, and requires a client to compare its own capabilities without
them: Cerid compares every leaf's capabilities against what a group requires or uses that way (`supports_extension`,
`supports_proposal`, `supports_credential`), so a GREASE value is never supported. A group whose context or required
capabilities name one, a GroupContextExtensions proposal adding one and a leaf whose credential type is one are refused
(Unsupported) on both sides, though the sender's own capabilities list it, and a proposal of a GREASE type is a type
this build does not implement.

<a id="mls-policy"></a>**M14. A group's cipher suite runs under the policy generation** (threat T04, decision D7,
[S20](#tls-policy); 2026-11-03). `GroupConfig::crypto_policy` names the installation's `PolicyStore` and `policy_scope`
the group's scope (CeridServices for a Cerid service's own groups); a scope without a store, or one the build does not
know, is Unsupported, and without a store (tests and tools) the suite is not checked. `check_suite_policy` judges the
suite's KEM, KDF, AEAD and signature algorithm together at the group's clock (`LeafPolicy::now`, which
`Group::set_now` moves forward only), and refuses with `PolicyRefused`:

- `create`, `join` (after the Welcome opens and names the suite), `join_external`, and so `reinit` and `branch`;
- every epoch: a commit the member makes and one it receives are staged only under an allowed suite, the group's or,
  for a ReInit, the one it names. A ReInit to an allowed suite is how a group leaves a refused one; a ReInit to a
  refused suite is refused. The current epoch's keys stay until it ends, as a TLS session's stay until its next key
  update: application messages and proposals still flow.

Evidence: `test_mls_policy.cpp` (creation, Welcome and external joins refused and allowed per scope, the scope's
configuration refusals; a member's own and a received commit refused while application data flows; a ReInit to a
refused suite refused and one to the hybrid suite ending the group, which is created again and joined under the
generation; a dated refusal reaching the group when its clock passes the date, a clock that never goes back).

**M6. Padding** (RFC 9420 section 6.3 leaves its amount to the application). A PrivateMessageContent of L bytes is
padded with Padmé (Nikitin et al., "Reducing Metadata Leakage from Encrypted Files and Communication with PURBs",
PETS 2019; `padme_padding`): with E = floor(log2 L), the top floor(log2 E) + 1 bits of L are kept and the bits below
rounded up, so a padded length reveals O(log log L) bits instead of L's O(log L), for at most 12 % more bytes (11.6 %
at worst, at 129 bytes). The sender may pad more (a call's frames to a constant size); the receiver accepts any
length of zero bytes and refuses any other byte (section 6.3.1), so padding is never a covert channel.

**M4. Interoperability** runs as TLS's does: pinned peers built in their own projects on the public-checks lane
(OpenMLS through the pinned Rust toolchain, MLSpp against the pinned OpenSSL) and a Python driver relaying MLS messages
between a Cerid group member and each peer, so Cerid creates, joins, commits, protects and processes in groups where
the others do too; the MLS working group's gRPC harness is not used.

Amended 2026-11-02, with the first peer. Each peer is a program over its own library's interface that holds several
members and speaks one line protocol (`cerid_mls_peer.cpp`'s header), so the members of one group live in both
processes and every message one library makes the other processes; `mls_interop.py` is the delivery service and reads
every message off the wire itself. **The post-quantum suites have no codepoint in common**: Cerid's are
draft-ietf-mls-pq-ciphersuites-07's (M2), MLSpp's pinned main implements an earlier assignment (0x0008 to 0x000A over
ML-KEM hybrids, with the HPKE KEM ids 0x0041, 0x0042, 0x0050, 0x0051 and X-Wing's 0x647A) and OpenMLS 0.9 provisional
ones (0x004D to 0x004F and 0x0906, and no P-256 or P-384 hybrid). A codepoint is a suite's identity on the wire and in
every hash, so no peer agrees through an alias without a non-standard codepoint in Cerid's table: the post-quantum
suites interoperate once the peers take the draft's or IANA's codepoints (`mls.pq-ciphersuites` tracks both), and until
then interoperability runs on the RFC 9420 suites each peer shares with Cerid (MLSpp: 0x0001, 0x0002, 0x0003, 0x0007;
OpenMLS's RustCrypto provider: 0x0001, 0x0002, 0x0003, P-384 being only in its post-quantum feature). A third-party
peer's deviation is registered once and the driver keeps every other oracle (MLSpp:
[TP-9](../third-party-defects.md#tp-9), [TP-11](../third-party-defects.md#tp-11); OpenMLS:
[TP-10](../third-party-defects.md#tp-10)). TP-10 makes OpenMLS refuse every GREASE leaf and package extension and
MLSpp puts one on each of its leaves, so the two peers never share a group: each meets Cerid alone.

MLSpp (`crd-crypto-mls-interop-mlspp`, `CRD_BUILD_MLS_VS_MLSPP` on the complete-tier `linux-gcc-public-checks`
lane; MLSpp built by its own CMake against the pinned OpenSSL 4.0): in each shared suite a group created by each
library, with handshake messages public and private, whose roles alternate between the two, so that each library
adds members by value with the tree in the Welcome, commits an Update and an Add by reference for a joiner who
fetches the tree, commits an Update and a Remove by reference (the removed member told so), an external PSK and an
Add without a path, an empty commit, external joins from a GroupInfo with the tree and without it, and a resync;
after every epoch all members report the same epoch, authenticator, exporter, tree hash and roster and read each
other's application data. Every message is first delivered with each authenticated field forged (signature,
membership and confirmation tags, a PrivateMessage's sender data and content: refused, the group unchanged), an
application message again (refused as replayed) and one of the past epoch (refused); a committer refuses a key
package of an endless lifetime (decision M8) and one of another suite. The driver reads every key package, Welcome
(each entry addressed by the KeyPackageRef it computes) and GroupInfo off the wire, GREASE included, and every key
package's extensions listed by its capabilities (section 10).

OpenMLS (`crd-crypto-mls-interop-openmls`, `CRD_BUILD_MLS_VS_OPENMLS` on the same lane): `crd-openmls-peer`, a Rust
program over OpenMLS 0.9.2 and its RustCrypto provider (each member with its own provider and storage, OpenMLS keying a
group's state by its id), linted by Clippy and built by `cargo build --locked` with the pinned Rust toolchain
(`tools/rust-linux-x64`, `scripts/install-rust.py`) against the committed Cargo.lock (`tools/openmls-crates`: every
crate from crates.io at the SHA-256 it names), with CARGO_HOME inside the build tree and the peer's own warnings
errors. The same group script and
hostile deliveries in each of the three suites, each library creating, handshakes public and private (forged content
included: OpenMLS 0.9.2 spends no generation on it), the refusals of the endless and foreign key packages, and
TP-10's reproduction: 18 cases. OpenMLS's group configuration fixes a group's outgoing handshake format, so the peer
sets it before each proposal and commit and reads both (its mixed policies); its external commit removes the leaf of
the joiner's signature key, so a resync joiner takes over its former member's signer and credential, and Cerid accepts
the one commit that removes that leaf and adds the same key in a new one.

Evidence: `test_mls_schedule.cpp` (every epoch of the key-schedule vectors in the four suites, five each: the
GroupContext, the eleven secrets advanced in place and joined from the joiner secret, the external key and the
exporter; the 44 psk_secret vectors of 0 to 10 keys; the 12 secret-tree vectors' sender data keys and every leaf's
generations 0 and 15 of both ratchets received in order, received newest first in reverse leaf order and sent; the
window against a restatement of section 9: late, spent, dropped and too-distant generations, the bounds at their
edges, every other ratchet untouched after one leaf opened its path, a tree of one leaf, a window of none, moves and
every refusal; a resumption key's PSKLabel restated; the epoch's refusals and that each input reaches its outputs),
`test_mls.cpp` (the suites; the 14 deserialization headers decoded, sized and written back; the malformed
headers and presence octets; the 10 tree-math trees of 1 to 512 leaves node by node; direct paths, copaths and common
ancestors against their definitions for every pair of nodes of trees up to 64 leaves and at 2^31 leaves; every
crypto-basics vector of the four suites with fresh signatures and encryptions, and the refusal of the three outside;
DeriveKeyPair of the 20 external keys of the key-schedule vectors; every refusal), `test_provider.cpp` (`kdf_hash`
against FIPS 180-4's examples and `kdf_mac` against Wycheproof's 348 HMAC-SHA-256 and HMAC-SHA-384 vectors),
`test_mls_message.cpp` (every transcript-hashes vector of the four suites: the commit's AuthenticatedContent written
back, its confirmation tag, both hashes and the input restated; every message-protection vector: each public message
verified and protected again, byte for byte under Ed25519, application data refused as a public message, each private
message opened, replayed and protected again into a fresh tree; the 300 messages vectors' key packages, the seven
proposal bodies, commits, public and private messages, Welcomes and GroupInfos decoded and written back;
PrivateMessage against a restatement of section 6.3 in both directions, with in-place opening, the padding rule,
truncated and non-minimal contents, every single-byte change of a message, replay, another epoch's keys and a leaf
past the tree; the framing rules of section 6 for every sender, content type and wire format; public messages from
every sender with their tags and signatures bound to the context, the wire format and each field; the decoders'
refusals; Padmé against its definition restated for every length below 70,000), `test_mls_tree.cpp` (the 56
tree-validation vectors of the profile: each tree decoded and written back, every node's resolution and tree hash,
the join-time checks; the 5 tree-operations vectors; the 44 treekem vectors: each member's private state checked
against the tree, every update path parent-hash valid, merged to its tree hash and decrypted by every other member to
its path secret and commit secret, then written again by its sender and merged and decrypted by the others; model
groups in each suite that add, update, remove and commit at random, every member's tree, commit secret and held keys
compared with TreeKEM's invariant at every epoch and each joiner validating the tree and implanting its Welcome path
secret; doubling, truncation and trailing blanks; the decoder's, the join-time checks', the merge's, the decryption's,
the tree changes' and the path keys' refusals, each leaving the tree unchanged), `test_mls_group.cpp` (every welcome
vector of the profile: the Welcome decoded and written back, its key package checked, the Welcome opened with the
init key, the GroupInfo verified under the signer's key and its epoch's confirmation tag; every
passive-client-welcome vector of the profile joined to its epoch authenticator, the tree given or carried, external
PSKs held; the messages vectors' Welcomes and GroupInfos written back; groups a creator starts in every suite and
joiners enter from real key packages, with and without a path, PSKs and the tree in the GroupInfo, every member
secret, the tree, the keys and the interim hash compared with the committer's; every refusal of a join, each leaving
the group empty, among them a hostile tree whose root key is a small-order point under valid parent hashes and
signatures; a group's creation; section 7.3's leaf checks in order, 13.3's credential types, 10.1's key package
checks and KeyPackageRef; extension lists, capabilities, required capabilities and external senders),
`test_mls_commit.cpp` (every passive-client-handling-commit vector of the profile, 52 vectors and 104 epochs with
proposals by value and by reference, external and resumption PSKs, Adds, Updates, Removes and GroupContextExtensions,
and the passive-client-random vector's 200 epochs, each epoch's authenticator reached, each proposal refused as
Replayed when sent again and each commit as OutOfWindow in the next epoch; groups of Cerid members in every suite as
public and private messages: four joiners from one Welcome, an Update, a Remove of a member that processes its own
removal and a PSK by reference, an empty commit, a partial commit with an Add and a resumption PSK and the tree
fetched, GroupContextExtensions with required_capabilities and a Remove by value, application data each way and
replayed, every member at the same epoch, authenticator, tree and transcript; two listed external senders and a new
member proposing, their proposals committed by reference; every refusal of sections 6, 12.1,
12.2 and 12.4.2 by a member's own framing of a hostile list, the group unchanged after each and still taking a valid
commit; the sending, committing and merging refusals; the proposal bound and the resumption PSK ring),
`test_mls_external.cpp` (groups of Cerid members in every suite that new members join externally from a published
GroupInfo with and without its tree (fetched beside it), with a PSK, one after another as the tree doubles, a member
resyncing into its own former leaf and another whose former state still runs and processes its own removal, two
joiners racing from one GroupInfo (the loser refused as OutOfWindow and joining again), the joiners then committing
and welcoming, application data each way, every member at the same epoch, authenticator, tree and transcript; a
member's GroupInfo with the external key only when asked, the key DeriveKeyPair(external_secret)'s, its context,
tag and signature, and its refusals; every refusal of the joiner (24 faults of the GroupInfo, the tree, the external
key and its own commit, among them a resync of another client's leaf and a joiner holding a member's signature key),
the joiner left empty; every refusal of a member (no ExternalInit or two, an Add, Update, GroupContextExtensions or
ReInit beside it, two Removes, a short kem_output, a proposal by reference, a blank Remove, no path, repeated and
unknown PSKs, another signer, a kem_output no agreement can use, another init secret at the confirmation tag, a
refused credential, a resync the Authentication Service refuses as a successor, the commit in the next epoch), the
group unchanged; the reserved leaf, the joining path made and merged to the same tree and the joiner's keys started),
`test_mls_resume.cpp` (groups in every suite that a ReInit ends, proposed by a member, and that another member than the
committer reinitializes into the next suite with new extensions, the group id changed or kept with the store naming it;
subgroups branched from a group that goes on, one of the creator alone; the new groups' members joining with their prior
groups, agreeing with the creator, exchanging data and committing; a ReInit committed alone: a cached ReInit left out
for a Remove or a by-value proposal, a by-value ReInit beside a cached proposal refused, the latest valid cached ReInit
chosen (an external sender's over a member's and an older version's), a cached branch PSK never committed, and a
ReInit's commit refusing the external key; every send of an ended group NotReady and a message to it OutOfWindow; every
refusal of a creator (a prior group no ReInit ended, an empty one, itself, a stranger, a missing member, a duplicated
one, a key package of another suite, a ReInit of a suite or version outside this build); every refusal of a joiner
against a hand-made creator (the ReInit's group id, cipher suite and extensions, epoch 2, a missing member, a stranger,
a duplicate, no prior group, another one (one at the same epoch among them), a prior ReInit of a later version, a past
epoch, a live prior group, two resuming PSKs, a branch in another suite or past epoch 1 or with a stranger, a known
group id, the joining group as its own prior), each left empty),
`crd-fuzz-crypto-mls-commit` (any message, and the honest proposal, commit and external commit changed in any byte,
refused with the member unchanged or accepted only as the honest one; the published GroupInfo changed in any byte
refused by a joiner left empty, the intact one joined and its commit taken; the honest ReInit's commit changed in any
byte, refused or ending the group only intact; the resumed Welcome changed in any byte, refused with the joiner empty
or joining only the honest new epoch), `crd-fuzz-crypto-mls-group` (every group decoder's acceptance
written back, extension lists against a restatement, and an honest Welcome changed in any byte refused with the group
empty or joining only the honest epoch),
`crd-fuzz-crypto-mls-tree` (accepted
trees written back exactly, resolutions and filtered direct paths against section 4.1 restated, tree changes against a
model with the held hashes equal to a fresh decode's, and a changed update path refused unchanged or decrypting only
to the honest commit secret), `crd-fuzz-crypto-mls-message`
(every decoder's acceptance written back, private messages changed in any byte or hostile refused with nothing
spent, public messages verified exactly when unchanged) and `crd-fuzz-crypto-mls` (headers against a restatement of section 2.1.2, tree math
against its invariants, HPKE round trips with any bit changed, hostile openings and signatures, derivations, and
sequences of reads, spends and sends on a secret tree against a model of the window and section 9 restated).
Since layer 10d the behavioural suites run in all fifteen suites and the fuzz targets' honest groups are made in each
(both wire formats for `crd-fuzz-crypto-mls-commit`); `test_mls.cpp` restates the table and holds the four buffer
maxima to its largest key, encapsulation, signature key and signature; every test member's capabilities, leaf and key
package carry GREASE, and `test_mls_external.cpp` checks the fifteen values, random draws of each, the GroupInfo's
GREASE extension (none when asked not to or beside the application's own), joins from a Welcome and an external
commit with GREASE throughout, and the refusals of a GREASE GroupContext extension, GroupContextExtensions proposal and
credential type.

<a id="negotiation"></a>
## Version and extension negotiation

Every Cerid wire protocol (session control, game, project, media control, crash upload, agent, service and relay
allocation) carries in its handshake:

- a protocol identifier and a version (major: incompatible; minor: compatible additions);
- an extension list of (identifier, length, value) entries; an unknown extension is ignored, never fatal;
- GREASE identifiers from a reserved pattern, sent by every build including shipping (RFC 8701 practice; every TLS
  ClientHello too), with the QUIC bit greased per RFC 9287 and compatible version negotiation per RFC 9368 in
  [4.2a](../ROADMAP.md#slice-4.2a)'s QUIC transport;
- transcript binding: the negotiated version, extensions and algorithms are covered by the handshake transcript, so
  a downgrade is detected (T05).

Schemas evolve by adding fields with new identifiers; identifiers are never reused, and readers accept version N-1.
Long-lived artefacts (replays, crash packs, qlog and pcapng captures, world journals) carry schema versions with N-1
readers (OPS.2 owns the N-1 bundle reader). NET-STD implements the mechanism and its register.

<a id="negotiation-wire"></a>
### The negotiation messages

`crd-net` implements this in [negotiation.hpp](../../engine/foundation/net/include/crd/net/negotiation.hpp)
(NET-STD, 2026-10-31). Every integer is big-endian; the protocol identifiers and the GREASE values come from the
[standards register](registers.md#cerid-identifiers) through the generated
[register_ids.hpp](../../engine/foundation/net/include/crd/net/register_ids.hpp).

| Message | Layout |
|---|---|
| Offer (client) | kind `1` (u8), format (u8), protocol (u16), version count (u8), each version major and its highest minor (u16, u16), extension count (u8), each extension identifier, length and value (u16, u16, bytes) |
| Answer (server) | kind `2`, format, protocol, the selected major and minor (u16, u16), the server's available versions (count and entries as above), the accepted extensions with the server's values |

- **Selection.** The server picks the highest major both lists hold; the minor is the lower of the two highest minors
  (minors are compatible additions). It keeps the offered extensions it knows, in offer order, and answers only those.
- **Ignore-unknown.** A major or an extension a receiver does not know is skipped in both directions. An answer may
  carry an extension the client does not know (a newer server's addition); only an extension the client knows and
  did not offer is refused (`UnsolicitedExtension`), because the client deliberately left it out.
- **GREASE.** Every offer and answer, in every build, holds one GREASE version major and two distinct GREASE
  extensions (0 to 7 value bytes) from the reserved `0x?A?A` values, their values and positions drawn from 24 bytes of
  caller entropy (the CSPRNG in the transport, the seeded stream in NET-SIM, so a simulated run is replayable). A
  policy may not list a GREASE value; a selected GREASE major is refused.
- **Downgrade.** The answer lists the server's available versions (the RFC 9368 pattern). The client compares them
  with the offer it really sent: a higher common major than the selection means the offer was stripped in flight
  (`Downgrade`); a selection the available list contradicts is `InconsistentAnswer`. The in-band check is only as good
  as the answer's integrity, so the handshake binds both messages: `write_transcript` gives the 8-byte label
  `crdneg01`, the offer's length (u32), the offer, the answer's length and the answer, which NET.2 folds into its
  transcript hash. A change to either message in flight makes the two sides' transcripts differ.
- **Bounds.** At most 8 versions and 32 extensions per message (GREASE included, so a policy has at most 7 majors and
  30 extensions), 1024 bytes per extension value and 4096 bytes per message. Decoding is exact: a short field, a count
  or a value above its bound, a repeated major or identifier and a byte after the last field are each refused with
  their own error, and nothing allocates (decoded values view the received bytes).
- **Format.** The message layout has its own format byte. A build writes `kNegotiationFormat` and reads every format
  from `kNegotiationFormatOldest` on; when layout 2 lands, the oldest readable stays 1 (N-1) and an answer is written
  in the offer's layout.

<a id="agility"></a>
## Crypto agility

- **Policy generations.** The accepted algorithm set is a signed policy generation: accepted key exchange groups,
  signature algorithms, AEADs and minimum protocol versions, each with effective and expiry dates. Generations are
  signed by offline, hardware-held policy keys with a hybrid signature, numbered monotonically and never applied out of
  order; a client refuses a generation older than the newest it has accepted.
- **Swapped live** between connections: established sessions keep their keys until their next key update; new
  sessions use the new generation. A live swap never weakens authentication: a generation that adds an algorithm is a
  reviewed release, while one that removes an algorithm may be pushed at once.
- **Migration windows** state when an algorithm becomes preferred, accepted only, and refused; an **offline grace
  period** lets a disconnected client use its last generation for a bounded time before networked features require
  an update.
- **Remote disable**: a signed generation that removes a broken algorithm takes effect at the next connection, with
  priority distribution through the update channel (T19).
- **Dated refusal of classical-only key exchange**: first for Cerid services, and everywhere by 2030, aligned with
  NIST IR 8547 (final on 2026-10-27: every quantum-vulnerable public-key algorithm, whatever its strength, is
  deprecated after 2030 and disallowed after 2035); NET.2 sets the dates.
- RFC 7696 is the checklist; NET-STD records each item's evidence.

<a id="policy-wire"></a>
### The policy generation

`crd-crypto` implements the mechanism in [policy.hpp](../../engine/foundation/crypto/include/crd/crypto/policy.hpp)
(NET-STD, 2026-10-31); NET.2 issues the first generation, holds the offline keys and sets the dates. Algorithms are
named only by their Cerid algorithm identifiers ([registers](registers.md#cerid-identifiers), generated into
[register_ids.hpp](../../engine/foundation/crypto/include/crd/crypto/register_ids.hpp)), never by an IANA value or a
provider constant, so a provider swap or a corrected IANA value never changes a signed generation. Every integer is
big-endian.

| Part | Layout |
|---|---|
| Body (signed) | magic `CRDPOLCY` (8 bytes), format (u8, 2), generation (u64), issued, expires (u64 Unix seconds), offline grace (u32 seconds), minimum count (u8) and each protocol, major and minor (u16, u16, u16), rule count (u8) and each algorithm (u16), scope (u8) with accepted-from, preferred-from, preferred-until and refused-from (u64 each); format 1, read only, has no scope byte |
| Signatures | count (u8), each key identifier (32 bytes, the SHA-256 of the public key), algorithm (u16), length (u16) and bytes |

Every signature covers the body exactly as received. The magic separates the domain: no other Cerid signed artefact
begins with it (capability tokens begin with `CRDCAPTK`, their proofs' signed bytes with `CRDCAPPR` and revocation
generations with `CRDREVOK`, [S15](#capability-tokens), message schemas with `CRDSCHEM`, [S18](#message-schemas)), so
a signature over one never verifies as another, whatever the
provider.

Decisions (numbered for the tests and the fuzz oracle):

1. **Hybrid trust.** An installation trusts 2 to 4 keys, at least one post-quantum and one traditional signature
   algorithm (D7), and every one of them must sign every generation: a missing signature is refused before a wrong
   one is judged, in the trust set's order. Signatures by other keys are ignored, so a later build can add a key
   without breaking an older one. A signature labelled with another algorithm than its key's is refused.
2. **Monotonic numbers.** A generation below the newest one the installation ever accepted (the floor, persisted by
   the caller and passed back at start, so a restart cannot be rolled back) is refused before any signature is
   verified, which keeps a replay of old generations cheap. The current number again is `AlreadyCurrent` when its
   content is equal (signature bytes may differ, signing can be randomised) and a `Conflict` otherwise, reported only
   after its signatures verify, so a forgery never raises the conflict alarm. A newer number issued before the current
   generation is refused.
3. **Dates.** A generation is valid from issue to expiry (at most 400 days) and usable for its offline grace period
   after that (at most 90 days); one issued more than 300 seconds after the caller's clock, or already past its
   grace period, is refused. Past the grace period every algorithm is refused until a newer generation arrives, so
   networked features require an update.
4. **Windows.** An algorithm is accepted in `[accepted_from, refused_from)` and preferred in `[preferred_from,
   preferred_until)`, with `accepted_from <= preferred_from <= preferred_until <= refused_from` and a non-empty
   accepted window; outside it, or without a rule, it is refused. Dated refusals (classical-only key exchange first for
   Cerid services and everywhere by 2030) are rules whose `refused_from` NET.2 sets.
5. **Remote disable.** A generation whose rule refuses an algorithm from its own issue time, or that drops the rule,
   disables it at the next session; distribution is the update channel's (T19).
6. **The build's ceiling.** A rule takes effect only for an algorithm the build's providers implement. A generation
   therefore cannot enable anything a reviewed build does not hold (additions are reviewed releases, D7), while a
   removal reaches every build at once. Unknown identifiers decode and are ignored.
7. **Live swap.** A session takes a `PolicySnapshot` (a value) when it starts and keeps it until its next key update;
   applying a generation changes only what later snapshots hold. `PolicyStore` serialises `apply` and `snapshot`
   across threads and verifies signatures outside its lock.
8. **Bounds.** At most 16 protocol minimums, 32 rules, 8 signatures of 1 to 8192 bytes (room for SLH-DSA-128s) and
   32 KiB per generation; each algorithm and protocol at most once and each key at most once among the signatures.
   Decoding is exact (a short field, a count or a length above its bound and a byte after the last field are each
   refused with their own error) and allocates nothing. The layout has its own format byte with an N-1 reader, as the
   negotiation's.
9. **Scopes** (format 2, 2026-11-03). A rule governs every session (`Everywhere`, 0) or only Cerid service sessions
   (`CeridServices`, 1); a service session follows its algorithm's services rule where the generation has one and the
   Everywhere rule otherwise, which is how the dated refusal of classical-only key exchange reaches Cerid services
   before every other session (T04). Each algorithm has at most one rule per scope. A scope the build does not know
   decodes, stays signed and governs nothing, so a later build can add one; a format 1 rule is an Everywhere rule.
   Sessions enforce the rules as [S20](#tls-policy) states.

<a id="policy-issue"></a>
### Issuing a generation

**S22. The first generation and its issue** (NET.2, threats T04 and T19, decision D7; 2026-11-03).

- **The reviewed source.** A generation is authored as TOML
  ([generation-1.policy.toml](../../assets/crypto-policy/generation-1.policy.toml)) that names each algorithm by its
  standards register name (`algorithm_name`, generated beside the identifiers) and each bound as a day at 00:00:00
  UTC. Every key is known and every value checked; the content then passes `validate_content`, so a source the
  decoder would refuse is refused before any byte is signed. Signers sign the body the source renders, nothing else.
- **Generation 1's rules.** Every algorithm the build's providers implement has an Everywhere rule (an algorithm
  without one is refused, decision 4): X25519MLKEM768, ML-KEM-768, ML-DSA, AES-256-GCM and ChaCha20-Poly1305 are
  preferred. The dated refusals: classical-only key exchange (X25519, P-256, P-384) for Cerid services from
  2026-11-01T00:00:00Z, before any generation was issued, so no Cerid service ever accepts it, and everywhere from
  2030-01-01T00:00:00Z (NIST IR 8547's 2030 deprecation); traditional signatures (Ed25519, ECDSA) everywhere from
  2036-01-01T00:00:00Z (disallowed after 2035). A later generation can only move these dates earlier without a
  reviewed release (a removal); adding time is an addition (D7).
- **The tool.** `ceridc policy body` renders the source; each signer signs the body and writes a one-signature
  generation; `ceridc policy assemble` joins those of one body (a different body or a second signature by one key is
  refused); `ceridc policy verify` judges the result with a trust set (TOML: each key's register name and public
  key in lower-case hex), a floor and a time as `PolicyStore` would, reports each rule's status in its scope, and
  with `--source` refuses a generation whose signed bytes are not exactly the source's body. The layout, the checks
  and the verification stay crd-crypto's: the tool adds no second reader.
- **The key holders' keys** live in crd-crypto's key store, never in a loose file: `ceridc policy key` makes a
  signature key in a store (`--protector platform|tpm`, `--device tpm|pkcs11` with the PIN read from a file, never
  from the command line) or reports the one it holds under that name, algorithm and placement, with its `[[key]]`
  trust set entry; `ceridc policy sign` checks the body (`check_policy_body`) before anything is signed, signs it
  through `StoredSigner` (a device key's signature is checked by the device signer, every signature again under the
  stored public key) and writes a one-signature generation for `assemble`.
- **The issue ceremony** is the key holders' act, never an agent's: the post-quantum key (ML-DSA-65; no token holds
  one, so it is a key store file key on an offline machine under a hardware protector) and the traditional key
  (ECDSA P-256 in a TPM or a PKCS #11 token, decision K12/K14) sign the rendered body, and the trust set and the
  signed generation are committed beside the source with the bootstrap header regenerated from them
  (`python scripts/gen-policy-bootstrap.py`, then `python scripts/check-generated.py --refresh` on it; S24).

Evidence: `test_ceridc_policy.cpp` (generation 1's rules and dates decoded from signed bytes; the hybrid pair's
signatures judged current, in grace, expired, not yet issued and rolled back; a missing and a forged signature; a
one-key trust set; a source mismatch; every source, trust set and assembly refusal with its key and line; the real
binary's bytes; stored keys made, reported again and refused under another algorithm, placement or protector, signing
from the source and from the body file, joined and verified; the real binary's ceremony under the operating system's
protector), `test_register_ids.cpp` (every name present and distinct).

<a id="policy-start"></a>
**S23. A store's start: the persisted generation, then the bootstrap** (NET.2, threats T04 and T19; 2026-11-03).

- **Two inputs.** An installation saves the newest generation it accepted beside its floor; every build embeds a
  bootstrap generation (the newest one issued when it was built). `PolicyStore::start` applies the persisted one
  first, then the bootstrap, and reports each answer (`PolicyStart`; `Absent` for one it does not hold).
- **Why that order.** A bootstrap older than the persisted generation is refused as a rollback and the same one is
  already current, both harmless; a newer one supersedes it. A floor above the bootstrap therefore keeps the
  persisted generation instead of leaving an empty store, and a lost or damaged persisted file falls back to the
  bootstrap when the floor allows it.
- **Fail closed.** When neither is usable (the persisted one expired past its grace, the bootstrap below the floor)
  the store stays empty and refuses every algorithm until a newer generation is applied: freshness is never traded
  for availability.

Evidence: `test_policy.cpp` "a store starts from the persisted generation, then the bootstrap" (a fresh install, a
floor above the bootstrap, the same generation twice, a newer bootstrap, a damaged persisted file, neither usable and
nothing held).

<a id="policy-state"></a>
**S24. An installation's saved state and the build's bootstrap** (NET.2, threats T04 and T19; 2026-11-03).

- **The bootstrap** is generated, never hand-written: `scripts/gen-policy-bootstrap.py` embeds the trust set
  (`trust-set.toml`) and the newest `generation-<N>.policy` in `assets/crypto-policy/` as constexpr data
  (`policy_bootstrap()`, [policy_state.hpp](../../engine/foundation/crypto/include/crd/crypto/policy_state.hpp)); the
  `crd-crypto-policy-bootstrap-drift` CTest and `check-generated.py` hold the header to its inputs. Both stay empty
  until the issue ceremony (S22) commits them, and a build without a trust set refuses every algorithm (fail closed).
  The generator copies bytes and computes key identifiers only; crd-crypto's decoder stays the one reader (S22), and
  `crd-crypto-tests` verifies every embedded generation under its trust set, the populated shape every lane through a
  test trust set and generation 1 that `ceridc policy key`, `sign` and `assemble` made.
- **The saved state** is one durable file in the installation's private directory (`policy-state`,
  [durable_file.hpp](../../engine/foundation/platform/include/crd/platform/durable_file.hpp): checked, atomic, one
  older save kept): format 1, the floor, the newest accepted generation. `PolicyInstallation::open` raises the store's
  floor to the saved one (`PolicyStore::raise_floor`), then starts it from the saved generation and the bootstrap
  (S23) and saves when the generation or the floor changed or the newest save was damaged. So a saved floor outlives
  an expired generation: an older bootstrap cannot roll the installation back.
- **Several processes** of one installation share it: every read and save runs under the directory's lock, and
  `apply` first catches up with the floor and generation another process saved.
- **Damage and failure.** A damaged newest save falls back to the older one (a bounded rollback within the
  installation's own history); every save damaged, or a payload this build does not read, is read as none and the
  bootstrap is saved over it. Write access to the installation's own directory is outside T19's boundary (it can
  delete the file, which is a fresh install): what it can reach is the bootstrap, a signed generation within its own
  dates. A save that fails keeps the adopted generation for the run and is reported (`Unsaved`); a restart starts from
  the older save until the update channel delivers the generation again.
- **Placement:** crd-crypto, beside `PolicyStore` and the key store's durable-file pattern; `PolicyStore` itself stays
  free of I/O, so `ceridc policy verify` judges with the same code. Sessions take the installation's store when 4.2a
  brings crd-net its transport.

Evidence: `test_policy.cpp` (a raised floor; an installation saved, restarted and superseded by a newer bootstrap; two
processes sharing a floor; a saved floor outliving an expired generation; the older save recovered, every save
damaged, four unreadable payloads and a floor-only one; no directory, a file in its place and a state file that cannot
be replaced; the test bootstrap verified under the provider and a forged signature refused; the build's empty
bootstrap refusing everything), `test-repository-tools.py` `PolicyBootstrapHeaders` (the empty, trust-only and newest
generation shapes, drift and every refused input).

<a id="policy-layers"></a>
**S25. A product's policy layer over Cerid's** (NET.2, threats T04 and T19; user decision 2026-11-03, option C: "We
must grant flexibility without making our system more complicated").

- **Two layers, one mechanism.** Cerid's signed generation (its trust set, S22) is the floor of every product built on
  Cerid. A product (a studio's game, app or server) may add its own generations under its own trust set, made with the
  same `ceridc policy key`, `sign` and `assemble`; a product without one runs on Cerid's store alone. The product's
  store is an ordinary `PolicyStore` whose `PolicyConfig::base` names Cerid's store, and its `PolicyInstallation`
  saves its own state in its own directory: no second format, reader or tool.
- **Only tightening.** An algorithm is usable only while both layers accept it at that time in that scope (each layer
  resolving its own scope rule over its Everywhere rule), so the earlier refusal date wins; among what both accept the
  product's status decides (its own preference order); a version runs only when both layers' minimums allow it. A
  product rule that would accept what Cerid's layer refuses changes nothing and is reported
  (`PolicySnapshot::loosenings`, `ceridc policy verify --base-generation --base-trust`).
- **Each layer keeps its own** trust set, floor, rollback protection, expiry and grace. A layered snapshot's freshness
  is the worse layer's; either layer without a generation, or expired past its grace, refuses everything. Two layers
  at most: a base that has a base is a bad config (and a cycle of stores is never followed).
- **Sessions read the composed answer only.** `PolicyStore::snapshot()` of a product store composes both layers, so
  TLS, QUIC, ECH, MLS and capabilities change no line; a TLS session records both generations
  (`policy_generation`, `base_policy_generation`). Cerid's own key ceremony (S22) is a one-time owner action before
  the first release and does not hold NET.2's Done; tests use test keys.

Evidence: `test_policy_layers.cpp` (every tightening, every attempted loosening and its report, scopes and minimums,
either layer missing or expired, separate trust sets, floors and rollbacks, a remote disable through the base, three
layers refused, a product installation's own saved state), `fuzz_policy.cpp` mode 2 (both layers' generation
sequences against a model of the composition), `test_tls_policy.cpp` (a session under a product layer) and
`test_ceridc_policy.cpp` (the layered verify and its refusals).

<a id="congestion"></a>
## Congestion control and pacing

**S66. Congestion control and pacing** (NET-PATH, threats T05 and T16; [congestion.hpp](../../engine/foundation/net/include/crd/net/congestion.hpp), `quic.recovery`, `cc.cubic`, `cc.hystart`; RFC 9002 section 7 and appendix B, RFC 9438, RFC 9406; 2026-11-10). Every QUIC connection's 0-RTT and 1-RTT data now goes inside a congestion window and at a paced rate. Before this, only the sent-packet storage limited sending.

- **One interface, versioned policy.** `CongestionController` sees each packet counted in flight leave, be acknowledged or be declared lost, each ACK frame's end with the RTT estimate, persistent congestion, spurious losses (a recovery event, `QuicRecoveryEvents::on_spurious`, with the time the loss was declared), ECN marks and a Retry's reset. It answers with a window, a pacing rate and a burst. `CongestionPolicy` (interface version 1) is authored data chosen per connection (`QuicConnectionConfig::congestion`). `QuicConnection::set_congestion()` swaps it live: the new controller is built in the same slot, seeded with the old window, slow-start threshold and recovery period. BBRv3 ([S69](#bbr), interface version 2), Prague ([S70](#prague), version 3) and SCReAM v2 ([S71](#scream), version 4), the delay-based controller NET-LIVE shares, implement the same interface.
- **The window skeleton** shared by NewReno and CUBIC follows RFC 9002 appendix B:
  - slow start, with one reduction per recovery period;
  - persistent congestion drops the window to its minimum (two datagrams);
  - no growth unless the window or the pacer held sending back that round or the round before, and the sender's own storage (its sent-packet storage or frame ledger, `CongestionHold::Storage`) held it in neither (section 7.8: the window is then not what limits the flight; at 128 packets over 1 Gbit/s and 2 ms the pacer's holds between the storage's grew the window to 31 MB at 1 ms host turns, [2026-12-02](../sessions/2026-12-02-net-path-storage-held-window.md));
  - no growth either in RFC 7661's non-validated phase: the data (the application's, or the peer's credit) ran out under half the window (`on_app_limited`), until a flight reaches half of it or a round passes with data waiting (section 7.8: fixed 128 KiB windows over 1 Gbit/s and 2 ms grew to 35 MB, [2026-12-04](../sessions/2026-12-04-net-path-credit-window.md)); a live swap between window controllers carries the phase (`CongestionState::dry`) and the window's, the pacer's and the storage's holds (`limited`, `stored`) as the round before the new controller's first, so each reaches one round past its own, as without a swap ([2026-12-04](../sessions/2026-12-04-net-path-dry-swap.md));
  - from interface version 12, a reduction starts from the flight in use where the data (the application's, or the peer's credit) ran out over half the window and the window held no send that round or the one before: the largest flight of those two rounds, never under the initial window (RFC 9438 section 4.6 and RFC 5681 reduce the flight; section 7.8 counts no window the data left unused). A window the pacer alone held keeps its cut from the window, as it would have been filled unpaced, and so does a dry one. On the executor case's 1 MiB credit rows the 500 us, jittered 500 us, 750 us and 10 Gbit/s 50 us hosts drop 164, 165, 339 and 151 packets where version 11 dropped 309, 239, 544 and 298, with 2 reductions for 3 and whole transfers within 0.2% of version 11's; the other executor rows keep their rates and drops, and the 36 simulator rows of the 20 ms note (1 ms and 250 us hosts beside exact ones) are unchanged ([2026-12-05](../sessions/2026-12-05-net-path-credit-cut.md)).
  - from interface version 13, a window controller on a host turning every half a send quantum or more learns its train cap from what a turn drains while a queue stands (`TurnDrain`: over eight turns whose train heads stood half a turn or more over the least head RTT, the bytes their ACK frames acknowledged over their gaps times their mean gap), before the trains' queue overflows, and a packet sent before that lesson is judged by the length proven when it left. The host's turn is read from the ACK frames that acknowledge Application data only: a handshake on exact timers ends two Initial ACK frames 9.6 us apart, which read as a coarse host's turn for its first milliseconds of data. On the executor case's 1 MiB rows the 750 us host's first slow start drops 130 where version 12 dropped 338 (the 50 us host 194), the 1 ms host 5% early or late none where it dropped 53 (117.3 against 118.8 MB/s), and the 500 us hosts 175 and 177 against 163 and 164, which version 12 kept by reading the handshake's gap as their turn for 3 ms; finer hosts and 2 ms ones run as version 12 ([2026-12-06](../sessions/2026-12-06-net-path-v13-data-ack-turn.md)).
  - from interface version 14, HyStart++'s conservative phase resumes slow start (RFC 9406 section 4.3) only from a round whose data did not run out in it or the round before: a sender the application or the peer's credit held drained the queue by stopping, so its lower RTT says nothing about the path. Over the deep-buffer receive-window case, first windows of 128 and 144 KiB resumed it once and twice at version 13 and dropped 63 to 295 datagrams; at version 14 they drop 0 to 5, where the same run's never-held sender drops 2 to 4 ([2026-12-06](../sessions/2026-12-06-net-path-css-resume-after-credit-wait.md)).
  - from interface version 15, a window controller on a host turning every send quantum or longer bursts its turn's whole datagrams though they are under a train, within the train cap: version 14 burst a millisecond of the rate there, floored at the initial window, so a host served once a 60 Hz frame sent 10 datagrams a turn where its window paced more. The grid's 60 Hz 20 ms rows rise 0.3 to 1.2 points with the same drops and no other row moves ([2026-12-06](../sessions/2026-12-06-net-path-coarse-turn-whole-burst.md)).
  - from interface version 16, a turn that drains a train or less teaches the train cap one train while a train head stands half a turn past both ends' turn waits (two turns over the least head RTT, the peer's turn taken as no coarser than this host's): a served 500 us host on 1 Gbit/s drained 62,500 bytes a turn, under a train, so version 15 learnt nothing, its cap grew to 259,072 bytes and its first slow start dropped 207 datagrams against the 50 us host's 194; version 16 drops 132 (unserved 47 against 175), and every 1, 2 and 3 ms executor row and every 750 us row is byte-identical. A stand under the waits is the turns' own (the jittered 1 ms host's heads, 0.89 to 1.92 ms over the base on a link idle half of each turn) and teaches nothing ([2026-12-06](../sessions/2026-12-06-net-path-sub-train-past-waits.md)).
  - from interface version 17, `TurnDrain`'s first reading comes after the standing turns that span eight send quanta, two at least, and the count goes on to eight for the next: the queue a path holds is time, and a host turning once a 60 Hz frame counted eight turns (133 ms) while its first slow start's trains filled a 512 KiB queue on 100 Mbit/s, dropping 114 datagrams (107 served) against the 50 us host's 70. From two turns it drops 8 and 8; with frames 5% early or late 99 against 138, but at 11.78 against 11.92 MB/s: its first reading (2.74 s) teaches inside the loss episode, and a cut after that lesson leaves its cap at 198,720 bytes against version 16's 204,608, regrown a datagram a round (version 18 fixes it). A host turning every send quantum or finer counts eight as before: every 1 ms, 750 us and 500 us executor row is byte-identical, and of the grid's 400 rows only the six 100 Mbit/s 60 Hz 512 KiB ones move, each with fewer drops and one reduction fewer ([2026-12-06](../sessions/2026-12-06-net-path-sixty-hz-span-reading.md)).
  - from interface version 18, a loss is judged by the length proven when its packet left for a packet a drain lesson's own turn sent too: by the drain that lesson read, in whole datagrams and at most the cap it taught, whatever a cut since took. The jittered 60 Hz host's lesson (2.957 s, 204,608 bytes) came inside its loss episode; a loss sent before it cut the cap to 198,720, and its own turn's packet lost 198,720 bytes in read as a probe's under version 17, clearing the ceiling and doubling the hold (the cap back only at 4.159 s, 11.78 MB/s). Judged by the drain it is the queue's, the ceiling returns the cap at 3.092 s, and the row reads 11.98 MB/s with 99 drops (version 16 11.92 with 138); every other executor transfer and the grid's 400 rows are byte-identical. A one-train lesson (version 16's) above the drain is not what its turn is judged by: a host whose link quartered under it kept the ceiling and dropped 20% more. Floors on the cut itself were held: one read at the lesson goes stale when the link slows after it ([2026-12-06](../sessions/2026-12-06-net-path-pre-lesson-loss.md)).
  - HyStart++ (RFC 9406) in the first slow start only: rounds by Application packet numbers, eight samples, the conservative phase growing by a quarter, and avoidance after five CSS rounds;
  - an undo when every loss of the period proves spurious (RFC 9438 section 4.9). An ECN mark and persistent congestion are never undone.
- **CUBIC in integers.** W_max, K and the curve are computed in bytes with time in 2^-10 s steps (an exact integer cube root and 128-bit products). Every platform computes the same window, which NET-SIM's replays need. Within one byte, the curve agrees with RFC 9438's floating-point formula. Also implemented: the Reno-friendly estimate (alpha 9/17, then 1 once past the window before the reduction), fast convergence (W_max to 0.85 of the window) and idle periods taken off the epoch.
- **Pacing.** `Pacer` holds exact credit in byte-nanoseconds per second. It refills at the controller's rate (1.25 windows per smoothed RTT, RFC 9002 section 7.7) up to a burst. A window controller's burst (interface version 8) is the initial window (section 7.7's limit) except while the window or the pacer holds an ACK-clocked flight back (this round or the last, and not since the flight restarted from nothing in flight): then it is a send quantum, a millisecond of that rate, one train at most (the whole datagrams an IPv4 UDP payload carries: 44 of 1472 bytes, where 64 KiB sent a 45th alone, 2026-11-25) and the initial window at least, as Linux's TCP sizes its segmentation bursts under every controller. On a fast short path the packets of one turn then leave as one train the host segments whole: on the loopback board (2026-11-24) the trains grew from 10 to 22 datagrams and the ACKs fell from 54 to 16 per MiB at 1 MiB windows. A slow or long path, an application-limited sender and a restart after idle keep the initial window: a whole quantum out of a full pacer after idle put 114 to 157 drops and 17 to 20 reductions into a 32 KiB queue at 1 Gbit/s and 2 ms where the initial window's burst put 1 to 5 and 1 (`test_congestion.cpp`). The quantum is bounded by a train cap (`CongestionState::train_cap`), what the path's losses teach (section 7.7: more than the initial window on a path known to absorb it). `Pacer::train` counts the bytes each packet's turn sent before it, carried by `QuicSentPacket` and `CongestionPacket`. The cap starts at the initial window and grows only from a proven length, and only after a round whose trains (that round's or the last's) reached it, doubling to that train until a loss teaches it, then a datagram after 8 clean rounds. The trains of a cold flight's first round count for nothing: one that starts from nothing in flight with no acknowledgement in the quantum before it (the first flight, or one after idle) bursts the initial window on any host, while one a host turn's acknowledgements emptied, sent a little after the turn read them, is a coarse host's train. On exact timers no train after the first flight is longer than two datagrams, and the cap that flight had doubled stayed unproven pacer credit that let ACK-clocked runs at twice the link's rate overflow a 12 KB queue in slow start; with the rule every exact-timer row equals version 7's and the coarse-turn rows are unchanged ([2026-11-24](../bench/2026-11-24-net-path-cold-train.md)). A growth is a probe in two steps: one train past the proven length (later trains keep to it until the round after), then a round sending every train at it. A probe's loss (a packet at or past the proven bytes, or any past the initial window while the drain is judged, and every such loss the probe's period sent before it) teaches the cap and, as a PMTU probe's loss (RFC 9000 section 14.4), starts no congestion event; the next growth waits twice as long, to 1,024 rounds. Any other loss past the initial window's bytes lowers the cap with the usual reduction, and the cap doubles back to the length proven before once a round proves it; a full queue's tail drop loses the rest of that train too, and the next of those losses is a probe's answer that forgets the length proven before (pinned 2026-12-05: keeping it cost 8,836 drops over the simulator grid, [session](../sessions/2026-12-05-net-path-tail-drop-ceiling.md)). A recovery period bursts the proven length, as a probe out does (not a growth still unproven, and not only the initial window, whose 12000 bytes a 250 us turn held each period to 38% of the link: NewReno at 1 Gbit/s, 256 KiB and 20 ms got 75.3% of it and now 93.1%, CUBIC 93.0% and now 96.8%, while CUBIC's 100 Mbit/s, 12 KB, 20 ms row keeps the 88.6% an unproven burst cut to 83.4%, [2026-11-24](../bench/2026-11-24-net-path-recovery-burst.md)); an undone period gives the cap back; version 7 keeps none, and Prague only on a coarse host (from version 10, below). Under coarse host turns (`bottleneck_fixture.hpp`'s `set_turn`) a 12 KB queue at 1 Gbit/s gets the initial window's 38% with no reduction where the uncapped quantum got 6.6%, and 32 KiB to 256 KiB queues 75-99.7% ([2026-11-24](../bench/2026-11-24-net-path-train-cap.md)). A host's turn lifts the one-train bound (`HostTurn`, `CongestionState::host_turn_ns`): the shortest of the last 8 gaps between send instants while the pacer held the flight, and at most the shortest gap between its ACK frames' instants (a host that turns finer shows it while the window holds the flight and the pacer never does). On a coarse host (`congestion_turn_coarse`: from interface version 11 a turn whose whole datagrams at the pacing rate pass one train, before it a turn of a send quantum's millisecond or longer), where that turn at the pacing rate carries more than one train, the burst is the turn's whole datagrams and the cap grows to them by the same probes, sent as several trains a turn (`SendQueue::send_through`); a finer host keeps one train (the loopback board's, its turn the acknowledgements that wake it, or an exact-timer host's, its turn its pacer's release gap), and one stall teaches nothing. The path's half-RTT bound reads the same predicate. Version 10's millisecond threshold held a 1 ms timer 5% early or late (its shortest turn 952 to 997 us) to one train a turn, 62.4 MB/s of 1 Gbit/s where version 11 moves 100.6 to 118.8, and a 750 us host to 83.5 where 11 moves 120.0 ([2026-12-04](../sessions/2026-12-04-net-path-coarse-turn.md)). Two trains a turn there left as 26 to 29 datagrams a message because the host's 64-slot send queue filled mid-turn (8,647 of 17,299 instants ended there, 3 at the window); with 128 slots both leave whole, the server wakes 9 times a MiB instead of 16 and both ends' MiB per CPU-second rise 8% to 10%, but a host polled every 500 us over a 100 us path with 1 MiB windows then sends twice what 1 Gbit/s drains a turn and falls from 96% to 43% of the link, and the 50 us host's second write to 285 MB/s, so a fine host's second train waits on its turn burst held to what the path drains ([2026-12-04](../sessions/2026-12-04-net-path-two-trains.md)). From version 11 the board's sender, turning every 50 to 110 us, passes a train at its rate and bursts about 80 datagrams a turn; the hosts' send queues now default to `kSendQueueBatch` (128 slots, what one call of a flush carries), so each turn leaves in one call: the receiver waits 8 times a MiB instead of 13 and both ends rise 9% to 12% in MiB per CPU-second at 1 MiB windows, 4% at 64 KiB ([2026-12-04](../sessions/2026-12-04-net-path-send-queue-batch.md)). A flight the pacer held until a turn longer than its round trip, whose acknowledgements emptied it, did not idle and is no restart, on any host: restarting it on a host measured finer than a millisecond held one turning every 500 us over a 100 us path to 19% of 1 Gbit/s where it fills the link ([2026-11-25](../sessions/2026-11-25-net-path-turn-regressions.md)). A datagram resize raises the cap and its proven length to the new initial window, which is proven on any path: left under it, every train was a probe that never settled. At 1 ms turns and 1 Gbit/s the 256 KiB queues rose from 51.7% to 92.7% (NewReno) and 99.4% (CUBIC) at 2 ms, and a game polling once a 60 Hz frame from 5.8% to 96.5% of 100 Mbit/s with a 512 KiB queue at 2 ms; every exact and 250 us row is unchanged, and BBR, which keeps no train cap, keeps its one-train quantum ([2026-11-25](../sessions/2026-11-25-net-path-host-turn.md)). Under a policy of version 8 or later, `QuicPathControl::burst` keeps any controller's burst past the initial window to half the flight that last ran out of data with room in the window (the application, the peer's flow control or the send buffer held it), or any larger flight since (`congestion_flight_burst`), the rule Linux's TCP applies to its congestion window (`tcp_cwnd_test` sends at most half of it at once, to keep two segmentation bursts in flight) applied to a flight something else bounds: a 64 KiB stream window that left in two trains was read in one receiver turn and acknowledged once, each end waited for the other, and the loopback board's wall rate fell from 658 to 473 MiB a second at equal CPU; with the bound it is back at the version 7 engine's rate with the quantum's CPU kept ([2026-11-24](../bench/2026-11-24-net-path-flight-burst.md)). A coarse host (a measured turn of a send quantum or more) whose turn, read at each ACK frame's end, is half the path's minimum RTT or more keeps the controller's burst: it reads each burst's acknowledgements two turns later, so a round holds two bursts and half its flight is one, and the bound, raised only by larger flights, never rose; the bursts it keeps apart are a turn apart already. A connection polled once a 60 Hz frame over 100 Mbit/s and 2 ms sent the initial window a frame from a flight that ran dry before any data was written, 0.86 MB/s, and now moves 11.9 MB/s (95% of the link) after a handshake on exact timers, 11.5 MB/s with the handshake served at the frames too and 11.4 MB/s with frames 5% early or late, with 3 to 4 reductions and 211 to 259 drops in 32 MiB as slow start finds the 512 KiB queue; the loopback board's fixed 64 KiB windows keep their rate and CPU (turns of 9 to 20 us). Rejected: ending the bound with the delivery sampler's application-limited phase, or after two dry flights delivered, cost those windows 3% to 7% of their wall rate; the smoothed RTT in place of the minimum held the 60 Hz connection to 77% of the link after a reduction; a third of the minimum RTT took a 1 ms host's bound off a path its window fits, which then lost packets ([2026-12-02](../sessions/2026-12-02-net-path-frame-host.md)). A host turning finer than a send quantum whose turn is half the minimum RTT or more keeps the controller's burst while the flight that ran dry is one from before the window or the pacer first held the path (a handshake's, which says nothing of the data's flight), and the bound once a held flight ran dry: with 1 MiB windows a first write at a turn every 500 us over a 100 us path moved 23% of 1 Gbit/s and one every 50 us over 40 us 25% of 10 Gbit/s, and both now move 96% (a flight after a send quantum's idle, nothing in flight and nothing acknowledged for a quantum as the controllers' cold flight, is a new one the same way: a second 16 MiB write after it moved 28.5 MB/s at 500 us and 285 at 50 us and now 119.8 and 1,198, [2026-12-02](../sessions/2026-12-02-net-path-idle-flight.md)); the loopback board's ends, which wake on each other's datagrams, need the bound on their fixed 64 KiB windows (a window sent whole was read in one wake and acknowledged once: 505 against 693 MiB a wall second without it), and keep it, as their tuned windows keep their rate ([2026-12-02](../sessions/2026-12-02-net-path-polled-host.md)). From version 8 a window controller paces a flight that restarted from nothing in flight at one window per smoothed RTT until its first acknowledgement, the rate its ACK clock last ran at, as BBR paces a restart from idle at its bandwidth: at the pacing gain a window the path had filled (its bandwidth-delay product and the queue) arrived a fifth faster than the link drained it, and from version 8's own slow start a NewReno restarting twenty times into a 32 KiB queue at 1 Gbit/s and 2 ms dropped 32 packets with 2 reductions (a version 7 restart from that window the same) where it now drops 1 with 1, each MiB delivered 14% sooner ([2026-11-24](../bench/2026-11-24-net-path-restart-pacing.md)). A packet goes while any credit is left and may run it into debt, which is capped at one burst. From version 9 the next release after a send that ran the credit out waits for the controller's release quantum, at most half the burst (`release_quantum()`): for NewReno and CUBIC (and from version 10 Prague on a coarse host) the train length past the initial window that the path's losses have proven (the train cap's proven length), at most a millisecond of the pacing rate so a cap proven fast holds no slow sender's packet long, 0 for every other controller and before version 9, where each datagram goes as its debt is paid. A sender takes the rate, burst and quantum together from `pace()`, whose window controllers divide by the RTT once for all three (2026-12-03). A host that wakes finer than its rate fills a datagram then sends the trains its path has proven instead of a datagram a wake, and the other half of the burst absorbs a late wake (Linux's fq forgives a dequeue up to half a packet's time late); an exact-timer host proves no train past the initial window, so its sends are version 8's exactly, and all 144 rows of the simulator grid are unchanged, while the netem board's CUBIC sender moves 137 MiB per CPU-second at 100 Mbit/s and 20 ms, 361 at 1 Gbit/s and 2 ms and 114 to 118 with a 100-packet queue at 100 Mbit/s, where the single-datagram release took 76, 278 and 57 ([2026-12-02](../sessions/2026-12-02-net-path-release-quantum.md)). The release time is a timer of `next_timer_ns()`.
- **What the connection holds back.** Data goes only when the window has room for a whole datagram. A smaller room let only ACK frames through, packet after packet; the first connection test that showed this sent 128 ACK-only datagrams in one instant.
- **What is never held back.** ACK-only packets and probes (sections 6.2.4 and 7.5), and the Initial and Handshake CRYPTO data, still count in bytes in flight but are not held by the window. A peer still handshaking reads no 1-RTT packet, so 1-RTT data filling the window is never acknowledged or declared lost. No probe timer serves the Application space before confirmation (appendix A.8). A lost Handshake flight held behind that data wedged both ends until idle: the twelve-connection client test over hostile paths found it. The handshake's size is bounded by the crypto buffers and, on a server, by the amplification limit. DATAGRAM frames are congestion controlled (RFC 9221 section 5.4).
- **Proof.**
  - `test_congestion.cpp`: the initial window, both controllers' arithmetic by hand, HyStart++'s phases, CUBIC against its curve, the undo, swaps and the pacer.
  - `test_quic_congestion.cpp`: bytes in flight within a growing window, a live swap, the pacer's timer, a full window still acknowledging, and transfers over lossy, reordering paths.
  - `fuzz_congestion.cpp`: the window's bounds, no growth without being held back, swaps, and the pacer's credit.
- **NET-PATH closed (2026-12-07).** BBRv3 (S69), Prague (S70), migration (S75) and the offloads (Transport) landed
  after this section was first written. Open tuning of the controllers and hosts (version 13's whole-turn-path
  slowdown on the jittered 1 ms host, the receive window's step trap, version 18's turn match on real hosts, coarse
  hosts' window runaway, fair share and loss episodes, BBR's Startup overshoot, Prague's creep, ACK_FREQUENCY by
  default, CPU per byte against msquic) is the [NET-PATH tuning group](../ROADMAP.md#slice-net-tune)
  ([decision](../sessions/2026-12-07-net-path-close-tuning-group.md#user-order)).

<a id="ecn"></a>
## Explicit Congestion Notification

**S67. ECN marking, validation and the congestion signal** (NET-PATH, threats T05 and T16; [ecn.hpp](../../engine/foundation/net/include/crd/net/ecn.hpp), [quic_ecn.hpp](../../engine/foundation/net/include/crd/net/quic_ecn.hpp), `quic.transport`, `quic.recovery`; RFC 3168 section 5, RFC 9000 sections 13.4 and A.4, RFC 9002 section 7.1 and B.7; 2026-11-10).

- **One codepoint type.** `Ecn` and `EcnCounts` (ecn.hpp) are the IP header's two bits and the per-space counts. The sockets, the ACK frame codec, recovery and the validator share them; QuicEcn and QuicEcnCounts are gone.
- **Sockets.** Each `ReceivedDatagram` reports its codepoint and each `OutgoingDatagram` carries one, per datagram, because one server socket carries connections in every validation state. Linux reads `IP_TOS` and `IPV6_TCLASS` control messages (`IP_RECVTOS`, `IPV6_RECVTCLASS`, both on a dual-stack socket) through `recvmmsg` and marks through per-message controls in `sendmmsg`. Windows reads `IP_ECN` and `IPV6_ECN` through `WSARecvMsg` (`IP_RECVECN`, `IPV6_RECVECN`) and marks through `WSASendMsg`. The control message follows the peer's own family, so a dual-stack socket marks an IPv4 peer with IPv4's message. `DatagramSocket::features()` reports reading and marking. A host that refuses the read option leaves the socket without it; one that refuses a marked send (`EINVAL`) turns marking off and sends the batch unmarked, and validation then fails on its paths. Windows takes ECT(0) and ECT(1) but refuses CE, a router's mark: that one datagram goes unmarked and marking stays on. Linux sends all four. macOS reports neither until crd-net's port there (MAC.1). `QuicHost` clears a connection's codepoint when its socket cannot mark, and stamps `QuicConnection::marking()` on every datagram it queues; stateless answers stay Not-ECT. The server's buffered early datagrams keep their codepoint.
- **Validation** (`QuicEcnValidator`, one per path; RFC 9000 A.4's states Testing, Unknown, Capable, Failed, and Off for a policy without a codepoint):
  - `QuicConnectionConfig::ecn` switches marking on (the default) or off; the codepoint is the controller's since interface version 3 ([S70](#prague)): ECT(1) for Prague, ECT(0) for the rest.
  - Testing marks the first ten packets or three probe timeouts without backoff (`persistent_congestion_ns()`), whichever ends first. With backoff the period would never end on a path that drops marked packets. Unknown sends unmarked until an acknowledgement validates.
  - Each ACK frame that raises its space's largest acknowledged is checked, in order: counts present once marked packets are acknowledged (`Missing`), none fallen (`Decreased`), none above the packets sent with its codepoint and their sum within the marked packets sent (`Exceeded`, which catches re-marking and inflated CE), and a rise of at least the marked packets newly acknowledged, CE standing in for either ECT (`Short`). A frame that does not raise the largest is an older acknowledgement arriving late and is not checked.
  - Losing or discarding every packet marked before validation is `Lost`: a path that drops marked packets. Every failure is for the path's life.
  - `QuicRecovery::on_ack` reports what validation needs: whether the frame raised the largest, the newly acknowledged ECT(0) and ECT(1) packets (spurious losses included: the peer counted them) and the newest one's send time. `QuicSentPacket::ecn` records each packet's mark.
- **The congestion signal.** A CE rise on a validated path reaches the controller's `on_ecn` (named `on_congestion` before interface version 3, [S70](#prague)) with the newest acknowledged packet's send time, before the frame's growth (B.7). It is never undone (S66), and one reduction per recovery period bounds a peer that inflates CE: at most one a round trip. `QuicConnectionCounters::ecn_signals` counts them.
- **Proof.**
  - `test_udp.cpp`: every codepoint both ways on IPv4, IPv6 and dual-stack loopback, read back exactly.
  - `test_quic_ecn.cpp`: the validator's testing period by packets and by time, validation, each failure, late acknowledgements, CE only on a validated path, ECT(1), spaces apart and a new path.
  - `test_quic_congestion.cpp` over the hostile path: validated in the handshake and every datagram marked after it; CE at 3% and at 100% reducing the window with no loss, never undone and at most once a round trip, under CUBIC and NewReno; paths that bleach, re-mark or drop marked packets failing as `Missing`, `Exceeded` and `Lost` while the transfer completes unmarked; validation holding over loss, duplication, reordering and CE; ECT(1) and a policy without a codepoint.
  - Real peers (`webtransport_interop.py`, which now reads each Cerid end's `ecn` and `ecn_failure` report): every Cerid end validates against Quinn (82 cases, Cerid against itself included) and quic-go (30 cases) on the loopback, and the driver's lossy relay, which forwards every datagram unmarked, fails it as `Missing`: a bleaching middlebox found by real stacks.
  - ngtcp2 (`quic_interop.py`, 2026-11-10): its peer now reads each datagram's codepoint into `ngtcp2_pkt_info` and marks what ngtcp2 asks, one `ngtcp2_pkt_info` kept across `NGTCP2_ERR_WRITE_MORE` as ngtcp2 requires. ngtcp2's validator fails a path on any ECT(1) count, a count above what it sent or short of what was acknowledged, so its verdict, read off what it marks (more than its ten testing datagrams, the last one marked), holds Cerid's ACK frame counts to what Cerid read. Every case of the matrix checks both verdicts: both validate on the loopback; behind the relay both fail (`Missing` for Cerid); a relay re-marking ECT(1) fails both (`Exceeded`); one marking every datagram CE, with and without loss, leaves both capable, Cerid reducing its window and ngtcp2 setting its slow-start threshold. Against quiche, which reports no counts, Cerid fails as `Missing` (`http3_interop.py`).
  - `fuzz_quic_ecn.cpp` (the validator against the restated rule), `fuzz_quic_recovery.cpp` (the outcome's ECN fields against the model) and `fuzz_quic_connection.cpp` (paths rewriting codepoints: a failed validation stays failed).

<a id="pmtu"></a>
## Path MTU discovery

**S68. Datagram packetization layer PMTU discovery** (NET-PATH, threats T05 and T17; [quic_pmtu.hpp](../../engine/foundation/net/include/crd/net/quic_pmtu.hpp), `path.dplpmtud`, `quic.transport`; RFC 8899 sections 4 and 5, RFC 9000 sections 14.2 to 14.4, RFC 9002 section 7.2; 2026-11-10).

- **Sizes.** Every path starts at QUIC's 1200 bytes, which the handshake proves. `QuicConnectionConfig::base_datagram_bytes` is what the path is known to carry: `QuicHost` sets IPv6's 1232 bytes (its 1280-byte MTU floor) toward an IPv6 peer. `max_datagram_bytes` is the search's ceiling, 1472 by default (Ethernet less the IPv4 and UDP headers), lowered by the peer's `max_udp_payload_size`. `QuicPathMtu::size()` is the PLPMTU every datagram but a probe takes. Each end advertises as its own `max_udp_payload_size` the receive slot its loop reads whole (`QuicServerConfig`/`QuicClientConfig::receive_bytes`, the loop's `slot_bytes`, 1500 by default; `QuicHost::build` lowers the configured value to it), so no peer's datagram or probe is truncated by the receiver rather than by the path; the server's held 0-RTT slots share that size.
- **Search** (`QuicPathMtu`, RFC 8899 section 5.2's states Base, Searching, Search Complete and Error, plus Disabled). After confirmation, Base probes the base above the floor. Searching probes the ceiling first, since most paths carry it, then halves the gap between the largest size acknowledged and the smallest that failed, to the byte. A size fails after three consecutive probe losses (MAX_PROBES), so random loss almost never fails one. An acknowledgement proves its size, a spurious loss's included. A failed base is Error: 1200 bytes. Search Complete below the ceiling, and Error, search again after PMTU_RAISE_TIMER (600 s), and only while the connection has data to send, so probes never keep an idle connection alive. Everything is integer state on the caller's clock: a seeded run probes the same sizes.
- **Probes.** A probe is one 1-RTT packet of PING and PADDING, exactly the size probed, alone in its datagram (`QuicConnection::send_path_probe`). A lost probe costs no retransmission. Probes go one at a time and inside the congestion window and the pacer (RFC 8899 section 3), and never while a probe timeout or an ACK is pending: an ACK goes first in its own datagram. None joins a flight while the controller is in a recovery period, as Linux's TCP probes only in its Open state: the overflowing queue that started it would take the probe, read as a size the path cannot carry; with nothing in flight the queue has drained and a probe may go, ending a period no data is left to end (a LEO path's 50 ms queue settled a 1472-byte path at 1471 when 1 MiB windows were told each eighth, [2026-12-02](../sessions/2026-12-02-net-path-window-eighth.md)). `QuicSentPacket::path_probe` marks them. Their loss reaches neither the controller nor persistent congestion (RFC 9000 section 14.4); the ECN validator still counts them.
- **Black holes** (RFC 8899 section 4.3). A path can stop carrying large datagrams without any report, as a route change onto a tunnel does. The search reads when each packet left. A loss detection whose lost packets all exceed 1200 bytes is suspect unless the newest packet acknowledged over 1200 bytes left after them and is at least as large as the smallest. Three suspect detections that no such acknowledgement cleared, whose lost packets left at least a round trip apart (RFC 9002's max(smoothed_rtt, latest_rtt)) and number six or more (`kQuicPmtuBlackHoleLosses`), fall back to 1200 bytes, then search below the size that failed. Random loss takes large packets one at a time where they are sparse, as datagrams of mixed sizes are: three in a row are its evidence once in a thousand at 10% loss, six once in a million, while a fall under bulk data loses whole flights in a detection. With three held, a fourth joins the newest: it keeps the older send time and the smaller size, so a late acknowledgement of the older losses (a spurious loss) clears both and leaves none of their count. Before the count, the hostile datagram case (10% loss, 5% duplication, 20 ms jitter) fell to 1200 bytes in 15 of 400 seeds and dropped the datagrams that no longer fit; with it, none ([session](../sessions/2026-12-03-net-path-black-hole-losses.md)). Congestion loses large packets too, but the same acknowledgements carry later packets as large and clear the suspicion. A smaller one proves nothing about them: a path fallen to 1300 bytes still carries a 1233-byte packet, whose acknowledgement cleared the two-way fall's suspicion before sizes were compared. A reordering lets a small packet overtake large ones, as a LEO handover's delay spike does when it ends: RFC 9002's time threshold can then declare the overtaken train lost a packet a detection, three suspect detections within 2 ms, which the search took for a black hole in 13 of 48 LEO runs with a handover every 2 s before the span was required. Those packets left within the delay the path shed, which the round trip they had includes, so they do not span one in the sweeps: on a 40 ms path, 288 runs with spikes of 30 ms and of 80 ms for 100 ms kept the size, as did 432 with 80 ms for 50 and 150 ms and 150 ms for 400 ms on the rule's first build (packet numbers for the clearing). Its cost was a black hole found at the next probe timeout when the flight after the fall left within a round trip, 123 to 170 ms later on the suite's 40 ms falls ([session](../sessions/2026-11-25-net-path-reordered-train-black-hole.md)). So while a suspicion is held, a datagram of 1200 bytes follows each three larger ack-eliciting ones (`QuicPathMtu::canary`, RFC 9002's packet threshold), and its acknowledgement declares them lost a round trip later; the size in use stays. Falls mid-transfer are found 104 ms after them (CUBIC and NewReno; 192 and 195 ms before), the two-way fall 106 ms after (240), and a fall before a flight 240 ms after (464), a probe timeout first (2026-11-25, [session](../sessions/2026-11-25-net-path-black-hole-canaries.md)). On 2026-12-03 they read 101, 97 and 240 ms, the same with and without the six-loss count. A canary owed while only DATAGRAM frames too large for 1200 bytes wait (they never split) goes as a PING (`put_owed_ping`): before, it held every datagram back until a probe timeout. Datagrams alone every 30 ms after a suspicion now find the fall 219 ms after they resume, none held (348 ms, six held, without it; 2026-12-03, [session](../sessions/2026-12-03-net-path-canary-ping.md)). Large datagrams every 30 ms and nothing else over a path fallen to 1300 bytes were never declared lost in 2 s, since each re-arms the probe timeout (RFC 9002 section 6.2.1, from the newest ack-eliciting packet, 125 ms here) before it fires. Running the Application spaces' timeout from the earlier of the newest packet and RFC 6298's restart point (a send into an empty flight, an acknowledgement of an ack-eliciting packet) found it in 315 ms, but fired 135 more timeouts over the QUIC cases (1,641 against 1,506, 26 cases), on loss-free arms too, and a pending timeout holds datagrams to 1200 bytes. So the restart point asks for a canary instead of a timeout: a large packet leaving more than a probe timeout after the first large one that no acknowledgement followed (`QuicRecovery::probe_period_ns`, handed to `QuicPathMtu::on_sent`) is a silence, which asks for a canary as a suspicion does; any acknowledgement, a fall or a lower ceiling ends it, and each canary sent restarts it, so it asks for one a probe timeout. Only a raised size has one. It fires no timeout and holds no datagram. The 30 ms datagrams are found 369 ms after the fall; the timeouts over the 1,273 crd-net cases are 1,535 with and without it, and canaries 509 against 497 (six in the SCReAM and GCC handover case's delay spike, one in a 250 ms acknowledgement delay that keeps the size; 2026-12-03, [session](../sessions/2026-12-03-net-path-silence-canary.md)). While a probe timeout is pending, datagrams keep to 1200 bytes, so a path that carries nothing large still returns acknowledgements to detect with. Those probes must leave even when the sent-packet storage is full of packets the fallen path dropped, which nothing will ever acknowledge: a probe or anti-deadlock timeout then declares the oldest lost and gives their entries to its probes (`QuicRecovery::on_timeout`, RFC 9002 section 6.2.4; a storage full of ACK-only packets is the same case). Without it, a server whose acknowledgements rode in its dropped full packets wedged until the idle timeout, which the Cerid-to-Cerid WebTransport interop over a falling path found in about half its runs.
- **Packet Too Big hints** (RFC 8899 section 4.6, RFC 9000 section 14.2.1). A socket reports an ICMP Packet Too Big message in a receive slot (`ReceivedDatagram::too_big`, the hop's limit in UDP payload bytes, the slot holding the quoted start of the datagram). `IoLoop` hands it to `IngressHandler::on_too_big` past every admission stage, and `QuicHost` offers it to the connections bound to its address: `m_peer_paths`, a SipHash-keyed table from address and port to the first slot, with a list through `Slot::same_peer` for several connections to one peer. A connection takes a report only for one of its unacknowledged 1-RTT packets: the quote starts with a short header and the peer's connection ID in use, then repeats the four protected bytes after it (protected packet number and payload), which each sent packet records as `QuicSentPacket::tag` in the struct's spare padding (never 0 for a single-packet 1-RTT datagram, 0 for every other packet). Nobody off the path can know them, so a forged report changes nothing (section 4.6.1). `QuicPathMtu::on_too_big` then only lowers: a probe above the limit fails at once and the next probe tries the limit itself; a datagram of the size in use above it falls to the floor and searches up to the limit, without waiting for three suspect detections. A limit under the base, or at or above the datagram quoted, is ignored (`hints_ignored`). Only an acknowledged probe raises; the raise timer searches from the ceiling again. Linux's socket fills those slots (below); Windows keeps its ICMP reports to itself, so there the search alone finds a hop's size.
- **What follows the size.** `CongestionController::set_max_datagram` recomputes the minimum and initial windows. A window still at its initial size takes the new initial window (RFC 9002 section 7.2), and CUBIC starts a new epoch in the new unit. `QuicDatagrams::set_path` makes the DATAGRAM limit follow the path. After a fall, a queued payload that no longer fits is dropped unsent once it is the oldest (`Lost`, counted as `oversized`).
- **Sockets.** `UdpSocket` forbids fragmentation in both families, with `IP_MTU_DISCOVER`/`IPV6_MTU_DISCOVER` at `IP_PMTUDISC_PROBE` on Linux and Windows (Windows falls back to `IP_DONTFRAGMENT`/`IPV6_DONTFRAG`). The host's own PMTU estimate is ignored, so a forged ICMP report cannot shrink a path, and a probe over the interface MTU fails locally. `SocketFeatures::dont_fragment` reports it. `QuicHost` turns discovery off on a socket without it: probes there would prove only fragmentation. macOS waits for MAC.1.
- **The Linux socket's reports** (2026-11-10). `IP_RECVERR` and `IPV6_RECVERR` (both on a dual-stack socket, whose IPv4 reports then arrive through `IPV6_RECVERR`) make the host queue every ICMP error about a sent datagram, which it otherwise drops for an unconnected socket; `SocketFeatures::too_big_reports` says so. The host also hands a queued report's error to the socket's next call, so: a wait that sees `POLLERR`, a receive that fails with an ICMP error's code, or a send that does, marks the queue; the next `receive()` reads it first with `MSG_ERRQUEUE`. Fragmentation Needed and Packet Too Big become `too_big` slots (the hop MTU less 28 or 48 header bytes, the quote, the peer it was sent to); port unreachable, the host's own oversized-send report and every other error are read and dropped, unless the socket asked for every error (`UdpOptions::icmp_reports`, a TURN server's relayed sockets; 2026-12-14): then each ICMP or ICMPv6 error from a hop is a report slot too, with its type and code (`ReceivedDatagram::icmp_type` and `icmp_code`, set on every report, `too_big` on Packet Too Big alone), and only the host's own reports (`SO_EE_ORIGIN_LOCAL`) and errors of type 0 are dropped (Linux passes an ICMPv6 error of unknown type up, and a type-0 slot would read as a datagram from the quoted peer, which anyone naming the socket's port could forge). A receive reads at most 64 reports and skips at most 64 such errors, then reads the datagrams behind them, so a flood never starves them. A send that fails with an ICMP error's code goes again once (the error was an earlier datagram's; a second is its own, as a local `EMSGSIZE` is). `ENOBUFS`, the host dropping a datagram past the socket (a full queue, a link that refuses its size), counts it sent and lost: the host reports it only to a socket that queues reports, and a retry would wedge on a datagram that can never leave.
- **Proof.**
  - `test_quic_pmtu.cpp`, the search alone: one probe on a path that carries the ceiling; each link size from 1201 to 8972 found to the byte within its probe budget; three losses to fail a size; IPv6's base and its Error and raise; the raise timer waiting for data; lowered ceilings and stale probes; a spurious loss proving its size; black holes found while congestion's look-alikes are not, nor sparse large packets lost one a detection until six are, nor a reordered train declared lost a packet a detection (the span starting again at the oldest suspect kept); acknowledgements smaller than a suspicion's losses clearing none, at a fall to 1250 and between 1300-byte losses; canaries asked for after each three larger datagrams only while a suspicion is held, and ended by a clearing acknowledgement, a black hole or a lower ceiling; a silence past a probe timeout asking for one canary a probe timeout, ended by any acknowledgement, a probe's, a black hole or a lower ceiling, and none at the floor, on an unraised size or without discovery; hints that fail a probe at once, that are ignored (no discovery, under the base or the floor, at or above the datagram, stale) and that shrink a path at the size in use, with an IPv6 base; a failed base lowered to a proved size, which the fuzzer found probing the size it had.
  - `test_quic_pmtu.cpp`, connections over fixed-MTU paths: both ends find 1232, 1280, 1452, 1472 and 1500 exactly during a transfer, the handshake keeping to 1200 and no window reduced by probe losses; the peer's `max_udp_payload_size` as the ceiling; a path falling from 1500 to 1380 mid-transfer, under CUBIC and NewReno, found as one black hole within 110 ms and searched again, with the transfer whole; a LEO link's delay spikes every 2 s reordering trains behind small packets (`test_quic_congestion.cpp`, CUBIC blind and scheduled, BBR blind) found as no black hole; the search over 2% loss, duplication and jitter; DATAGRAM limits growing and falling; datagrams alone every 30 ms over a path fallen to 1300 bytes found from their silence with no probe timeout, a stream write every 30 ms found with none either, and a return path's 250 ms delay spike under them taken for no black hole; IPv6's base; no probes without discovery; a hop that reports (`Path::too_big_quote`) found in two probes by both ends and its fall to 1250 found with no black hole; reports of an acknowledged packet, a guessed tag, another connection ID, a long header and a quote too short refused, one of a packet in flight used.
  - `test_quic_client.cpp`: a report reaches the middle of three connections to one address, a forged one and one from another address are refused, and a closed connection leaves the address's list. `test_io_loop.cpp`: a report goes to the handler and past admission.
  - `test_quic_client.cpp`: the host probes only through a socket that forbids fragmentation, and gives an IPv6 server its base. `test_udp.cpp`: every family's socket forbids fragmentation and the loopback still carries the largest datagram. `test_quic_datagram.cpp`: `set_path` and the oversized drop.
  - Real peers over an MTU-limited relay (`interop_common.Relay`'s `mtu`, and `fall`, which lowers one direction mid-transfer without any report). `quic_interop.py` against ngtcp2 1.26 both ways and in both versions: Cerid finds 1350 and 1280 to the byte, and 1472 on the loopback, while ngtcp2 reaches the largest of its fixed probe sizes the path carries (1342, 1232, 1444, computed from its algorithm and checked exactly); a Cerid receive slot of 1250 holds ngtcp2's probes to 1232 and no datagram toward Cerid passes it; paths falling to 1300 and 1252 toward ngtcp2 are found as black holes and searched to the byte; over 2% loss and duplication with jitter both find a size the path carries. `http3_interop.py` (nghttp3, quiche) and `webtransport_interop.py` (Quinn, quic-go, Cerid itself) hold Cerid's search to the same relays. `test_quic_pmtu.cpp` has the wedge's two-way transfer over a path falling toward one end, and `test_quic_recovery.cpp` the probe timeout over a full storage.
  - `fuzz_quic_pmtu.cpp`: the size stays within the floor and the ceiling; only an acknowledgement raises it, to what it proves; only a black hole or a ceiling lowers it; probes stay above the size, one at a time; a hint is used exactly when discovery runs and its limit lies between the base and the datagram, and lowers only to the floor. 3.2 million libFuzzer executions clean after the fix (2026-11-10); 5,000 random inputs replayed clean. `fuzz_quic_connection.cpp`: a server's datagrams keep to its path's size, and only probes pass it, up to the ceiling.
  - The real kernel (`router_namespace_fixture.hpp`, the `[.netns]` cases, CTest's `crd-net-router-namespace` under `unshare -Urn` on linux-gcc-public-checks): the test's namespace, a router namespace whose locked routes toward a third carry 1280 bytes, and that far host, joined by veth pairs. `test_udp.cpp`: the router's report reaches IPv4, IPv6 and dual-stack sockets with the exact limit (1252, 1232), the peer and the quote (520 and 1184 bytes), the limit crosses and a byte more draws another, cut to a short slot; the far host's 1472 and 1452 bytes cross back; port unreachable, an oversized send and its own report are dropped with no wakeup left and no send failed; a flood of 80 reports is read 64 a call with the datagram behind them in the first; a datagram the host drops past the socket counts as sent. `test_quic_client.cpp`: QUIC hosts over the router find 1252 (IPv4) and 1232 (IPv6) toward the far host through the reports and 1472 and 1452 back, with no black hole and no report refused. On the loopback (every lane), port unreachable reports fail no send, are no slot and leave no wakeup. Each fix's removal fails its case (the resend, the first read, the `ENOBUFS` count); 15 consecutive runs of the five cases passed.

<a id="bbr"></a>
## BBRv3 and delivery rate samples

**S69. BBRv3 and the delivery rate sampler** (NET-PATH, threats T05 and T16; [congestion.hpp](../../engine/foundation/net/include/crd/net/congestion.hpp), [delivery_rate.hpp](../../engine/foundation/net/include/crd/net/delivery_rate.hpp), `cc.bbr`; draft-ietf-ccwg-bbr-07 sections 3.7, 4.1 and 5; 2026-11-10). BBR models the path as a bottleneck rate and a round trip, and paces at the rate. It does not wait for loss to find the limit, so a lossy link no longer halves the window and the queue stays short.

- **Interface version 2.** `CongestionAlgorithm::Bbr` needs a version 2 policy that paces; version 1 policies (NewReno, CUBIC) still run. `on_limited` says whether the window or the pacer held sending back. `on_ack_end` also carries the bytes in flight. `make_congestion` takes the connection's sampler and an entropy word. `CongestionState` adds the model's `bandwidth` and `min_rtt_ns`, and `CongestionPhase` adds BBR's states (Startup reports as `SlowStart`). The slot grew to 768 bytes.
- **Delivery rate samples** (`DeliveryRateSampler`, section 4.1). The connection owns one, beside its recovery. Every packet counted in flight carries a `DeliveryStamp` in `QuicSentPacket`: bytes delivered, delivered time, first-sent time, bytes lost, bytes in flight, whether sending was application limited, and the peer's receive time of the newest packet the last ACK frame acknowledged (in 1,024 ns ticks modulo 2^32, inside the stamp's 48 bytes). Each ACK frame yields one `DeliverySample` from its most recently sent acknowledged packet (ties go to the later space and number). The rate is `crd-hesap-net`'s `delivery_rate()`, now exact integers, over the longest of the send interval, the ACK interval and, when the peer reports receive timestamps for both ends and they are in order (never for a handover's packet), the receive interval: a return queue that drains releases its ACKs at once, and the receive times still space them as the bottleneck did. Without receive times, a return queue that drains by as much as the forward one fills gives the same send times, ACK times and round trips as a faster link behind a steady return queue, so no sampler that reads only the sender's clock tells them apart (NET-PATH keeps that case). A sample under the min RTT keeps its round but gets no rate. All controllers, and a live swap between them, read the same stamps.
- **Application limited.** `gate_data` marks the sampler when the window and pacer allow sending and nothing waits; frames held only by the full sent-frame store do not count. The mark lasts until the bytes then in flight are delivered.
- **The controller** (sections 5.1 to 5.6). Startup paces at 2.77 times the rate and leaves after three rounds without 25% growth, or on high loss (six losses and over 2% in a round, while in recovery). Drain paces at 0.5 until the inflight is down to one BDP. ProbeBW cycles DOWN 0.9, CRUISE, REFILL, and UP 1.25 with a cwnd gain of 2.25. The next probe comes after 2 to 3 s or the Reno bound (min(BDP in packets, 63) rounds), whichever is first, with the randomness from the entropy word through hesap-stats' Philox stream. ProbeRTT runs when the 10-second min-RTT filter expires: half the BDP for at least 200 ms and a round. Restarting from idle paces at the model's rate.
- **Model.** `max_bw` is `crd-hesap-net`'s windowed maximum over ProbeBW cycles. Its window keeps the current and previous cycle, the draft's two-cycle filter; Linux keeps the same two slots. `extra_acked` is a windowed maximum over rounds: 1 in Startup, 10 after. Long-term bounds raise `inflight_longterm` when the loss rate stays under 2%; a probe that loses more sets it to the inflight at which loss crossed 2%, and goes DOWN. Short-term bounds, once a lossy round outside probing, take `bw_shortterm` and `inflight_shortterm` to max(latest, 0.7 times the bound). Integer arithmetic throughout (`crd::multiply_divide`, the exact 128-bit quotient added to crd-core), so NET-SIM replays match on every platform.
- **QUIC's signals.** A loss outside the recovery period starts Fast Recovery: the window is saved, along with the state to undo. A packet sent after the period began, once acknowledged, ends it, and the window comes back. Persistent congestion takes the window to RFC 9002's minimum; the next ACK lifts it to BBR's floor of four datagrams. When every loss of an episode proves spurious, the bounds and state come back (section 5.5.11). CE marks count as congestion (section 3.7): outside probing, as a loss of the round; while probing, as an inflight too high, and Startup ends, as Linux BBRv3 does with ECN. A mark is never undone. A Retry resets the sampler and the controller.
- **Measured** (`test_bbr.cpp`'s simulated bottleneck: 10 MB/s, 40 ms, a one-BDP drop-tail buffer, one ACK per packet). The model reads the rate within 5% and the round trip within 1 ms, leaving Drain within a second. Steady state delivers 99.2% of the link with 35 KB queued on average (9% of a BDP). ProbeRTT starts at 10 s and lasts at least 200 ms at half the BDP. A halved rate is followed within two cycles, and a doubled one found again. Under 1% random loss BBR keeps 82% of the link and CUBIC 3.9%. A 0.1-BDP buffer loses 0.08% at 94% of the link. A CE-marking queue ends Startup within a second and keeps the average queue at 3 KB under a buffer four BDPs deep. Over the QUIC connection (`test_quic_congestion.cpp`): 6 MiB through a 2 MB/s, 50 ms bottleneck at 85% or more of the link, Startup included; bandwidth within 10% and the min RTT within 2 ms. Bytes in flight never pass the window, under 2% overflow the queue, nothing allocates, and swaps to CUBIC and back keep the window. The lossy, duplicating, reordering transfers pass under BBR too.
- **Proof.** `test_delivery_rate.cpp` checks every field of a sample by hand. `test_bbr.cpp` covers the phases, the model, loss, ECN, application-limited sending, undo, persistent congestion, swaps, datagram changes and determinism (one entropy word gives one run). `fuzz_congestion.cpp` drives the sampler as the connection does, through all three algorithms and live swaps: delivered bytes equal acknowledged ones, a sample's rate respects the min RTT, BBR's pacing rate is never 0, its bandwidth is never above a sampled rate, and after an ACK frame its window is at least four datagrams. `test_wide_multiply.cpp` checks the native and restoring 128-bit divisions against the floor's definition.
- **Against a real peer** (`quic_interop.py`, 2026-11-10). Cerid's BBR runs against ngtcp2 1.26 both ways, on the loopback, over the lossy, CE-marking and MTU-limited relays, and through a relay bottleneck: 2.5 MB/s, 30 ms and a two-BDP drop-tail buffer, against ngtcp2's CUBIC, Reno and BBR. The minimum round trip is within 1 ms of the path's, and no datagram is dropped at the buffer. A client finds the rate (0.70 to 1.17 of it) and keeps 0.84 of the link or more under 1% loss; CUBIC keeps 0.24. As a server, the echo sends only what it reads, so the model can find no more than the client's rate (0.31 of the link was seen). A Python relay thread that falls behind compresses ACK frames, so one sample read 1.26 of the link. The oracles allow for both.
- **Next.** NET-LIVE's delay-based controllers use the same sampler; Prague landed as [S70](#prague). Measurement against Linux BBRv3, quiche and msquic comes with the row's boards.

<a id="prague"></a>
## Prague and L4S

**S70. Prague, ECT(1) and classic ECN AQM detection** (NET-PATH, threats T05 and T16; [congestion.hpp](../../engine/foundation/net/include/crd/net/congestion.hpp), [classic_ecn.hpp](../../engine/numerics/hesap-net/include/crd/hesap/net/classic_ecn.hpp), `path.l4s-ecn`, `cc.prague`, `cc.classic-ecn-detection`; RFC 9331 section 4, draft-briscoe-iccrg-prague-congestion-control-04, TR-BB-2019-002 version 03; 2026-11-10). An L4S bottleneck marks CE from a 1 ms queue. A scalable controller answers each mark by a little, so the queue stays near 1 ms at a full link, where a classic controller's halving leaves the link short or needs a deep queue.

- **Interface version 3.** `on_congestion` became `on_ecn(marked, ce, newest_sent_ns, now)`: each ACK frame on a validated path gives the marked packets it acknowledged and the rise of the peer's CE count. Classic controllers and BBR answer only `ce` (RFC 9002 B.7, BBR section 3.7). `on_ecn_unavailable()` says the path carries no ECN. `QuicEcnValidator::on_ack` returns the CE rise. `CongestionState` adds Prague's `alpha` (2^-20) and `classic` (2^-16).
- **The codepoint follows the controller.** `congestion_codepoint()` is ECT(1) for Prague (RFC 9331 section 4.1) and ECT(0) for the others; `QuicConnectionConfig::ecn` is now a switch. A live swap moves the validator's codepoint; its counts keep each codepoint apart, so validation holds across it. A path that bleaches, re-marks ECT(1) as ECT(0) or drops marked packets fails as before, and the controller is told once.
- **Prague** (the draft, sections 2.3 to 2.5). The window skeleton (slow start, HyStart++, recovery periods, undo) with its own answer to ECN. Alpha, the moving fraction of marked packets acknowledged with CE, starts at 1 with gain 1/16, kept as alpha / g in 2^-20 as Linux does. The first CE outside CWR takes the window down by alpha / 2 and starts CWR, which lasts until a packet sent after it is acknowledged. So the first CE halves the window and ends slow start. Growth goes on in CWR, but only unmarked bytes grow the window. A loss halves the window; within a round trip of a mark's reduction it halves the window before the mark, so the two reduce as Reno's one does (section 2.4.1). After 500 rounds, growth is (srtt / 25 ms)^2 of Reno's below 25 ms, and alpha and CWR run on the 25 ms virtual round trip (section 2.4.4). Pacing is a window per smoothed round trip, doubled under half the threshold, with a 250 us burst. Without ECN, Prague is Reno. A version 3 policy must pace. From interface version 10 Prague measures the host's turn (`HostTurn`, exported as `host_turn_ns`, so `QuicPathControl`'s coarse-host and half-RTT rules apply to it), and on a host whose turn is a send quantum or more it bursts a held flight's turn as the window controllers do (the turn's whole datagrams within the train cap the path's losses teach), its floor its own 250 us burst within the proven train, not their initial window (which put 10 datagrams a turn into a 1 ms step at 2.5 MB/s and held picoquic_interop.py's links to 6% to 12%; an own burst past the proven train made every train a probe whose losses started no congestion event); a finer host keeps the 250 us burst and its rounds forget the cap. Section 2.5.2 has no BCP 14 keyword: it sizes a burst to induce at most MAX_BURST_DELAY of queue, and a host that sends once a turn queues a turn's bytes at any rate that fills the link, so held to 250 us it only sent less. On 1 ms turns a 1 ms L4S step at 1 Gbit/s rose from 45% to 98% of the link with a shallower peak queue (165 against 242 KB), 100 Mbit/s from 89% to 99.5%, a 60 Hz frame from 34% to 92% and a drop-tail queue matches NewReno's share and drops; every host finer than a millisecond keeps version 9's sends exactly in the controller (`test_congestion.cpp`, [2026-12-04](../sessions/2026-12-04-net-path-prague-host-turn.md)).
- **Classic ECN AQM detection** (RFC 9331 section 4.3 item 3). `ClassicEcnDetector`, header-only in crd-hesap-net under `numerics.network-estimators`, is the paper's passive detector. Its score sleeps until CE. Then each round adds 0.5 lg(v / 750 us) + 0.5 lg(max(d / 2 ms, 1)) - 0.25 s: v is the mean deviation of the RTT, d the queue depth, and s the self-limited share. The averages are smoothed over 2 S^1.5 samples. The score is clamped to plus or minus 8, and each idle timeout halves it. Prague reduces by max(alpha, c 0.6) / 2 with c the score clamped to 0 and 1: at c = 1 a mark costs ABE's 30% (TR section 6.1, alternative 2). The fixed-point log is exact to 2^-16.
- **Proof.** `test_prague.cpp` and `test_classic_ecn.cpp` against restated arithmetic: alpha against the real-valued average, each reduction to the byte, marked bytes growing nothing, the loss rule, growth at 5, 25 and 50 ms after the transition, alpha and CWR periods, the changeover, a Retry. `fuzz_congestion.cpp` runs Prague and its swaps and `fuzz_quic_ecn.cpp` codepoint changes.
- **Measured.** A simulated bottleneck (`test_prague.cpp`: 10 MB/s, 20 ms, a two-BDP buffer, CE at a 1 ms step for every controller): settled (after 20 s), Prague keeps 99.9% of the link with at most 11.2 KB queued (1.1 ms) and drops nothing; through the same step CUBIC keeps 88.8% and NewReno 77.6%. From 2 s Prague keeps 95.6%: the first CE in slow start leaves it a quarter of the BDP to grow back a datagram a round trip. Settled at 50 ms, steps of 1 and 2 ms keep 99.3% and 99.95%; steps of 5 and 10 ms are classic depths, detected, at 92.3% to 99.7%. Through the QUIC connection (`test_quic_congestion.cpp`: 2 MB/s, 50 ms, the step marking ECT(1) only, as a DualQ's L4S queue does): Prague moves 94.9% of the link with at most 3.6 KB queued (1.8 ms) and alpha near 0.09, and CUBIC's ECT(0) fills the classic drop-tail queue to 160 KB (80 ms) for 96.3%. After 500 rounds a 5 ms flow grows 1/23.7 of a 25 ms flow's datagram a round trip (the formula: 1/25), and a 50 ms flow and a 5 ms flow without ECN grow as the 25 ms one. Paced, a settled flow needs no step of a seventh of the BDP (DCTCP's bound for synchronised, unpaced windows).
- **Shared bottlenecks** (`bottleneck_fixture.hpp`'s `Flow`s over a shared `Link`, `run_flows`, CE on a step or a ramp). Two 20 ms Prague flows through a 1 ms step split 5.04 / 4.90 MB/s. With 5 and 20 ms round trips after the transition, a step splits 8.03 / 1.97 (the shorter flow's marks lag less: alpha 2.5% against 9.4%) where NewReno splits 7.41 / 0.48, and a ramp over 0.5 to 2.5 ms splits 6.08 / 3.92. Beside CUBIC in one classic ECN queue marking past 5 or 15 ms, the detector reaches 1 and Prague takes 1.46 and 1.84 times CUBIC's rate, within TR-BB-2019-002 section 8's 0.5 to 2 (a scalable answer alone reaches about 16); NewReno beside the same CUBIC splits evenly.
- **Against picoquic** (`picoquic_interop.py`, 2026-11-10). picoquic's own Prague (ECT(1)), CUBIC, NewReno and BBR, both ways, v1 and v2, through a relay that keeps each codepoint at a 2.5 MB/s, 30 ms, two-BDP bottleneck whose queue marks ECT(1) CE at a 1 ms step or a 0.5 to 2.5 ms ramp, or marks both ECT codepoints at a 5 ms classic threshold. Each end's CE count equals the relay's marks, so Cerid's ACK_ECN counts are exact, and Cerid validates on ECT(1). A Cerid client keeps 0.90 to 0.995 of the link with a mean queue of 0.29 to 1.63 ms and nothing dropped. The detector reads the round trip, so a peer's CUBIC, NewReno or BBR queued in front of Cerid's acknowledgements reads as classic, and the oracles hold it at 0 only beside picoquic's Prague. Alone in a classic AQM's direction, Prague keeps the queue too steady for a sure verdict (1 in 5 of 7 runs of 13 s); the detector matters beside a classic flow, which the shared-bottleneck tests prove.
- **Next.** SCReAM v2 landed as [S71](#scream).

<a id="scream"></a>
## SCReAM v2 and queue delay

**S71. SCReAM v2, the delay-based real-time controller** (NET-PATH, shared with NET-LIVE; [congestion.hpp](../../engine/foundation/net/include/crd/net/congestion.hpp), [queue_delay.hpp](../../engine/numerics/hesap-net/include/crd/hesap/net/queue_delay.hpp), `cc.scream`; draft-ietf-ccwg-rfc8298bis-screamv2-03 with RFC 6817 section 3.4.2 and appendix A; 2026-11-10). A call's media must not wait in queues: SCReAM holds the queue near a delay target and tells the source what rate to produce.

- **Interface version 4.** `CongestionAlgorithm::Scream`. `CongestionPolicy` gains the target rate's bounds (TARGET_BITRATE_MIN and _MAX over 8), the delay target (QDELAY_TARGET_LO, 1 to 400 ms), and four switches: `scalable_ecn` (IS_L4S), `reduce_jitter`, `compete` (section 4.5.4, on by default) and `tolerate_link_loss` (section 4.5.2). `CongestionState` gains `target_rate`, the source's rate in bytes per second (0 for bulk controllers), and the averaged queue delay and its target. Its `window` is the reference window; `window()` is what may be in flight. `congestion_codepoint()` now takes the policy: ECT(1) for Prague and a scalable SCReAM. `congestion_initial_window()` is the one RFC 9002 initial window every controller uses. The slot is 1024 bytes (SCReAM is 944 since 2026-12-04).
- **Queue delay over QUIC.** No receive timestamps: a sample is the ACK frame's RTT less the peer's ACK delay (`QuicRtt::adjusted_ns`, RFC 9002 section 5.3), less `BaseDelayHistory`'s base, the least of ten one-minute minima. One clock, so no drift. The return path's queue counts too. Section 4.5.1's remedy covers a base that rose: when the long average of each round's least queue delay passes a quarter of the target, the base starts over and the target rate is halved for max(5 s_rtt, 0.2 s). GCC needs per-packet arrival times. It comes with the QUIC receive timestamp extension.
- **The draft, all of it.** Every rule runs in integer arithmetic (2^-16 fractions, alpha in 2^-20). Section 4.2.1.4: the qdelay average, slow attack and fast decay. 4.2.1.3: l4s_alpha. 4.2.2.1: the reduction once a smoothed RTT for loss (0.7), classic CE (0.8), L4S CE (alpha / 2, scaled near ref_wnd_i) and a queue past half the target, in proportion. Also the ref_wnd_i hold and the restore after 100 quiet RTTs. 4.2.2.2: growth with its multiplicative part and the flight's headroom. 4.3: the send window (1.5 to 3 times ref_wnd, at least 2 MSS) and pacing at 1.5 times the target, relaxed up to 4 times near the maximum. 4.4: the target rate. 4.5.1 to 4.5.4: drift, link loss, undershoot and competing flows. The 4.5.4 history is `QueueDelayHistory` (200 samples, exact sums), sampled once each min(VIRTUAL_RTT, s_rtt).
- **Readings where the draft is loose.** The pseudocode's once-per-s_rtt gate wins over section 4.2.1's min(VIRTUAL_RTT, s_rtt). ref_wnd_lowest is set at each reduction, not at every feedback, so the 5% rule can hold. A loss or CE counts only for packets sent after the last reaction (RFC 9002's recovery period). loss_event_rate moves by 1/16 each smoothed RTT. The rate_adjust_factor and frame_size_dev terms of section 4.4 belong to the source's own queue; NET-LIVE's sender adds them.
- **Proof.** `test_scream.cpp`: the policy and codepoint rules; the start, room and target to the byte; growth bounded by the flight and stopped at the maximum, with relaxed pacing; reductions by 0.7, 0.8 and alpha / 2, once each smoothed RTT; a loss or CE that a reduction for the queue delay does not hide; a 25 ms queue that never reduces and 40 and 55 ms queues that do, the deeper more; tolerated link losses; a risen base; live swaps; a Retry and MTU changes. `test_queue_delay.cpp` checks the histories against direct sums. `fuzz_congestion.cpp` runs SCReAM with every switch and its swaps. `test_quic_congestion.cpp` runs it through a connection.
- **Recovery** (2026-12-04). A loss or CE answers only for packets sent after the last reduction for a loss or CE (RFC 9002 section 7.3.2's recovery period). A reduction for the queue delay alone opens none: the draft gates all three causes only by one reduction a smoothed RTT (section 4.2.2.1), and such a reduction comes about once a smoothed RTT while the queue stays past half the target, before the losses of the packets sent ahead of it are detected. Gated on it, a LEO run's raised delay target (section 4.5.4, 73 ms over a 40 ms buffer) kept the reductions near 0.8% (at most 3.9%) while 610 losses went unanswered and the queue overflowed for 6 s, 509 datagrams; answered, 21. The draft's own gate keeps 6.1% beside CUBIC where this keeps 10.0% ([session](../sessions/2026-12-04-net-path-scream-recovery.md)).
- **Measured** (`bottleneck_fixture.hpp`, 2026-11-10). 10 Mbit/s, 40 ms, a 500 ms drop-tail buffer: SCReAM keeps 99.7% with at most 59.8 ms queued and nothing dropped, where CUBIC fills 499 ms and drops. A media source of 20 ms frames settles at the link's rate with at most 60.8 ms queued. When the link halves, it follows within 5 s with at most 65.6 ms queued. In L4S mode through a 1 ms step it keeps 99.9% with at most 2.2 ms queued. Beside CUBIC in a 250 ms drop-tail queue it keeps 10.0% of the link, against 4.4% with a fixed delay target (16.4% and 4.2% until 2026-12-04, when 54 of 59 losses went unanswered: see the recovery item). Through a QUIC connection (16 Mbit/s, 50 ms, a 150 ms buffer) it keeps 96.3% with at most 31 ms queued, where CUBIC queues 124 ms.
- **Next.** GCC over QUIC receive timestamps. Then interop with Ericsson's SCReAM and libwebrtc's SCReAM v2 over RTP, when NET-LIVE carries RTP.

<a id="gcc"></a>
## GCC and one-way delay

**S72. GCC, the second delay-based real-time controller** (NET-PATH, shared with NET-LIVE; [congestion.hpp](../../engine/foundation/net/include/crd/net/congestion.hpp), [delay_trend.hpp](../../engine/numerics/hesap-net/include/crd/hesap/net/delay_trend.hpp), [rate.hpp](../../engine/numerics/hesap-net/include/crd/hesap/net/rate.hpp), `cc.gcc`; draft-ietf-rmcat-gcc-02 sections 5 and 6, as libwebrtc's send side runs them at the pinned branch-heads/8147: `aimd_rate_control.cc`, `link_capacity_estimator.cc`, `delay_based_bwe.cc`, `send_side_bandwidth_estimation.cc`, `goog_cc_network_control.cc`; 2026-11-10). The controller every WebRTC endpoint runs: what a Cerid call meets on the other side of a browser, and the yardstick SCReAM is measured against.

- **Interface version 5.** `CongestionAlgorithm::Gcc`. `CongestionPacket::received_ns` carries the peer's receive time of a packet on the peer's clock (a QUIC receive timestamp), `kNeverNs` when it gave none; only differences mean anything, so a clock offset changes nothing. `CongestionState::bandwidth` is GCC's delay-based estimate (A_hat), `target_rate` the source's rate. GCC requires pacing and reads the initial and minimum windows and the target rate's bounds (a maximum under the 5 kbit/s floor wins). The slot grows to 1536 bytes for the trend's window (GCC is 1520 on x64; SCReAM 944), 512 bytes more per connection.
- **Delay-based control (section 5).** `PacketGroupTracker` and `TrendlineFilter` (HESAP-NET, bit-exact with libwebrtc) turn each packet's send and receive times into Normal, Overusing or Underusing; feedback silent for 2 s restarts them. The rate control is `AimdRateControl`: Hold, Increase, Decrease; far from the link's capacity 1.08^min(dt, 1 s) with a 1 kbit/s floor per update, near it half a packet (of a 30 frames a second source's, 1200 bytes at most) per twice the RTT and 100 ms, at least 4 kbit/s a second; never past 1.5 times the acknowledged rate and 10 kbit/s; on overuse 0.85 of the acknowledged rate less 5 kbit/s (0.85 of the capacity when that is not below the rate), never up, again only after clamp(RTT, 10, 200 ms) or when the throughput halved, and halved outright while no acknowledged rate exists. The capacity is `LinkCapacityEstimator`: the throughput at overuse averaged with gain 1/20 and its normalised variance clamped to 0.4 to 2.5 kbit/s, three deviations either side. The acknowledged rate is HESAP-NET's `AckedRateEstimator`, counted at the local ACK time (one clock).
- **Loss-based control (section 6).** libwebrtc's classic controller, the deployed form of the draft's rule: fractions over at least 20 packets (CE-marked ones count as lost, RFC 3168 section 5, so GCC marks ECT(0)); in its first 2 s with no loss it follows the delay-based rate up; at most 2% lost, 1.08 times the least target of the last second and 1 kbit/s; past 10%, 1 - p / 2 at most once 300 ms and an RTT; between, it holds. The target is that, under the delay-based rate and the policy's maximum. The last second's least is a monotonic queue with one entry per 64 ms slot (17 entries): a rate merging into its slot keeps the lower rate and the later time, so the least reads at most 64 ms late and never high. libwebrtc's newer LossBasedBweV2 is not this controller; SCReAM's link-loss tolerance covers random loss for Cerid's calls.
- **Window and pacing.** libwebrtc's congestion window: the target over the least of the last 32 ACK frames' largest RTTs plus 350 ms, averaged with the window before, at least 3000 bytes. Pacing at 1.1 times the target once feedback arrived, 2.5 times before. Persistent congestion halves the rates and the window and forgets the capacity; a Retry starts over; a live swap starts from the model's bandwidth, the source's target or the window per the initial RTT, keeping the window and the last reduction.
- **Without receive timestamps.** Each ACK frame gives one sample: its largest packet's send time and that plus the RTT less the peer's ACK delay. The return path's queue counts too. When the forward queue is the only one that varies and each packet has its own frame, the deltas are exactly the receive times': the simulated runs match to the byte.
- **Determinism.** Rates are integers in bytes per second; 1.08^t is e^(t ln 1.08) - 1 by four terms in 2^-32 (within 2^-31); the acknowledged rate's float estimate is converted once, rounded down. Every platform computes the same rates (NET-SIM's replays).
- **Proof.** `test_gcc.cpp`: the policy and codepoint rules and the start (288 kbit/s, 2.5 times paced); multiplicative growth matching section 5.5's formula restated in double within 0.5% over 8 s; the decrease to 0.85 of the acknowledged rate, recovery, no rise under continuing overuse, the hold on underuse and additive growth matching its restated step within 20%; the halving before any acknowledged rate; the loss controller's 1 - p / 2 to the byte, its spacing, its hold, its 20-packet fractions, CE as loss and 1.08 times the least; equal rates to the byte on a peer clock 10^15 ns ahead; the window to the byte, persistent congestion, a Retry, MTU changes and swaps both ways. `fuzz_congestion.cpp` runs GCC with bounds, receive times on two clocks, losses, CE and swaps through all six algorithms (seed `gcc-delay`). `test_quic_congestion.cpp` runs it through a connection without receive timestamps.
- **Measured** (`bottleneck_fixture.hpp`, 2026-11-10). 10 Mbit/s, 40 ms, a 500 ms drop-tail buffer, a media source of 20 ms frames: the climb from 288 kbit/s takes about 50 s; over the next two minutes GCC delivers 94% of the link with 27 ms queued on average and nothing dropped, where CUBIC averages 424 ms. Its peak is 353 ms: near the capacity it grows by half a packet per response time, and an excess under 2.5% of the link stays below the detector's least threshold (6 over 60 deltas at gain 4) while the queue builds, a slow sawtooth. When the link halves it settles under the new rate within 5 s with 4 ms queued on average. Random 1% loss leaves it at 94%; 15% takes it to its floor. Beside CUBIC in a 250 ms drop-tail queue it keeps 3.5% of the link (SCReAM's competing mode keeps 10.0%): the delay CUBIC builds reads as overuse. Through QUIC from ACK frames alone (2 Mbit/s, 50 ms, a 300 ms buffer) it keeps 93% with at most 35 ms queued and nothing lost, where CUBIC queues 291 ms and overflows.
- **Next.** Receive timestamps feeding `received_ns` landed as S73, and libwebrtc's probing, which shortens the climb, as [S74](#gcc-probing).

<a id="receive-timestamps"></a>
## QUIC receive timestamps

**S73. Receive timestamps in ACK frames** (NET-PATH; [quic_frame.hpp](../../engine/foundation/net/include/crd/net/quic_frame.hpp), [quic_recovery.hpp](../../engine/foundation/net/include/crd/net/quic_recovery.hpp), [quic_transport_parameters.hpp](../../engine/foundation/net/include/crd/net/quic_transport_parameters.hpp), `quic.receive-timestamps`; draft-ietf-quic-receive-ts-03, read in full 2026-11-11; -04, read in full 2026-12-15). Each packet's arrival time at the peer, for the one-way delay GCC's trend reads (S72).

- **Negotiation, the NET-STD flag.** `max_receive_timestamps_per_ack` (0x1fed5311) and `receive_timestamps_exponent` (0x1fed5312) are both the frame's receiver's: how many timestamps it wants in each frame and their unit, 2^exponent microseconds (at most 20, above it TRANSPORT_PARAMETER_ERROR; ignored, and read as 0, without a maximum, section 6). So a side reporting uses the peer's maximum and exponent and a side reading uses its own: the opposite of ack_delay_exponent. A connection's `parameters.max_receive_timestamps_per_ack` (0, the default, to `kQuicMaxReceiveTimestamps`, 32) is the flag: 0 neither asks nor reports, above 0 asks for that many and reports when the peer asks too. Draft -03's identifiers (0x4ac07, 0x4ac26) had the reserved form 31 * N + 27; -04's do not, and a peer still sending -03's negotiates nothing. The writer's GREASE parameter no longer steps past them: a build-time check (`reads_no_reserved_identifier`) holds that no identifier this module reads has that form, so a draft taking one again fails the build rather than a handshake.
- **The frame.** ACK_RECEIVE_TIMESTAMPS (0x03178307, 0x03178308 with ECN counts) is an ACK frame with Timestamp Ranges after it: each a Delta Largest Acknowledged, an Additional Timestamp Delta Count and that many deltas and one more (-04: every range holds at least one; -03's count of 0 has no -04 form); the first delta is the time since the reporter's basis, each next one the time before it less this one, so times never rise. It reads as `QuicFrameKind::Ack` with `QuicAck::timestamps`, walked by `QuicAckTimestamps`. PATH_ACK_RECEIVE_TIMESTAMPS (section 5: 0x03178309, 0x0317830a with ECN counts) is the same frame after a Path Identifier, read as `QuicFrameKind::PathAck` with `QuicAck::timestamps` and written by `write_quic_path_ack` given timestamps (2026-12-15). Malformed, FRAME_ENCODING_ERROR: a range above the largest acknowledged or reaching below packet 0, and a time below the basis (a delta larger than the time before; the basis is below every reported time, section 6.1).
- **Connection errors.** A frame of either type on a connection that never asked, whether multipath was negotiated or not (section 6's rule binds both types), outside a 1-RTT packet (section 4) or with more timestamps than asked for (section 6): PROTOCOL_VIOLATION (-03 left the first open and Cerid read it as FRAME_ENCODING_ERROR; -04 names PROTOCOL_VIOLATION). A time decoding past 2^62 - 1 microseconds: FRAME_ENCODING_ERROR (section 6.1), checked on the frame's first time, which no later one exceeds; a time within it that passes 2^62 ns is ignored (the section's MAY). A sender never reaches the bound: its times are its own nanosecond clock's microseconds since the basis, below 2^64 / 1000. A timestamp of a packet already acknowledged, never sent or no longer held times nothing (section 7.1: best effort). PATH_ACK_RECEIVE_TIMESTAMPS asked for without multipath is a frame of no known type (RFC 10069 section 2), FRAME_ENCODING_ERROR; with multipath it meets the PATH_ACK checks: a path ID above this side's limit is refused first (PROTOCOL_VIOLATION), then the timestamp checks, then a path ID never opened (PROTOCOL_VIOLATION) or abandoned (ignored).
- **Reporting.** Each path slot's recovery state keeps its last 32 processed Application arrivals (`QuicReceiveRecords`), and `QuicReceiveTimestampLog` holds what the peer asked and the basis: the first arrival on any slot less a nanosecond, one for the connection (section 6.1). A later time at or below it (a packet held for its keys) is never reported. A slot's ACK or PATH_ACK frame reports that slot's arrivals alone, and a slot opened for a later path ID starts with none, so it never reports the old path ID's packets (2026-12-15; until then only path ID 0's ACK frames reported, and closing slot 0 ended the reports). An ACK frame reports only packets its own ranges acknowledge (the draft's rule that a reported packet is acknowledged, met without per-packet history), the latest times first whatever the processing order (section 4.1), at most the peer's maximum, each once: the ranges take the room first and the timestamps what is left, the oldest given up first; with none left the frame is a plain ACK.
- **Reading.** `QuicPeerReceiveTimes` decodes a frame's times in nanoseconds for the packets of its path ID's slot it newly acknowledges, kept by number and slot, and `CongestionPacket::received_ns` carries each to the controller. The plausibility check is -04's section 7.3 (2026-12-15): a packet arrives after its sending and before the frame that first acknowledges it, so a frame whose latest receive time less its least one-way delay (receive less send time on two clocks) passes `now`, beyond one reported unit (the times are truncated) and 1/1024 of the span since the oldest was sent (the two clocks' rates), or whose time passes 2^62 ns, gives none (`refused()`, counted in `timestamps_refused`). The bound needs a `now` no older than the frame's datagram and peer times no older than each packet's: `IoLoop` reads its clock after each receive returns, once a batch and only for a batch that holds datagrams, and hands the batch on at that time (until then a turn sampled its time once before its receives, so a datagram arriving during the turn was handed on at an earlier time). -03's check (one-way delays spreading no wider than the time since the oldest was sent) had no allowance: truncation alone made it refuse honest reports, which the connection fuzzer's clean pair shows (its no-refusal oracle fails under -03's check on the committed corpus).
- **Cost.** 1 KiB a connection: slot 0's records and the read table, 32 entries of 16 bytes each; a multipath connection's further slots, allocated with its path slots, add 512 bytes each. The first cut (064c30ecc) held four rings in every connection, 1.7 KiB more per held connection on the board's memory row (56.2 against 52.8 KiB, both ends); the next commit moved the records into each slot's state (2026-12-15). A report costs 4 bytes of type and 1 of count, then about 2 bytes a timestamp in microseconds; nothing is allocated.
- **Proof.** `test_quic_frame.cpp`: both types byte for byte, -04's section 8 examples byte for byte, 2000 reordered reports round tripped with every truncation refused, the reader's and writer's bounds. `test_quic_transport_parameters.cpp`: both parameters round tripped, the exponent's bound and its being ignored, -03's identifiers negotiating nothing and written as reserved ones. `test_quic_recovery.cpp`: the log's ordering, units, basis and ring, an end-to-end report giving the arrival differences to the nanosecond, implausible and repeated reports, section 7.3's bound at both edges in two units and `refused()`, truncation by room. `test_io_loop.cpp`: datagrams arriving during a turn are handed on at the time read after their receive. `test_quic_connection.cpp`: each error, section 6.1's bound and the 2^62 ns one beside it; PATH_ACK_RECEIVE_TIMESTAMPS's errors in all four combinations of the two extensions, and path ID 1's packets timed through its PATH_ACKs on either path under loss, duplication and jitter (2026-12-15). `test_quic_congestion.cpp`: GCC through QUIC with timestamps, reports only when both ends ask, and reports over lossy, duplicating and reordering paths. Fuzzing: `fuzz_quic_codec`, `fuzz_quic_recovery` (the log and the reader against a model, the model's own verdict on each report since 2026-12-15) and `fuzz_quic_connection` (bit 6; a clean pair refuses none of its reports) with new seeds. The loopback board's `--receive-timestamps` arm (`quic_board.py`, in `crd-net-quic-board-check`): both ends ask for 32 timestamps and neither may refuse one of the other's reports.
- **Measured** (2 Mbit/s, 50 ms, a 300 ms drop-tail buffer, 16 MiB). GCC on receive timestamps: 93.0% of the link with at most 32 ms queued (8108 bytes), 12218 packets timed; from ACK frames alone 93.3% and 35 ms; CUBIC 291 ms. On this path the forward queue is the only one, so both inputs see the same delay; timestamps take the return path's queue out where it varies.
- **Interop.** None of the pinned peers (ngtcp2 1.26.0, quiche, Quinn, quic-go, picoquic 2026.11.08, msquic 2.6.4) implements draft-ietf-quic-receive-ts (their trees searched 2026-11-11, and again for -04's identifiers 2026-12-15): picoquic carries draft-huitema-quic-ts (`enable_time_stamp`, 0x7158), another extension. The proof is Cerid to Cerid over the simulated hostile paths; a peer's implementation is read when one ships. PATH_ACK_RECEIVE_TIMESTAMPS (section 5) is in with multipath (`quic.multipath`) since 2026-12-15, proven Cerid to Cerid the same way.

<a id="gcc-probing"></a>
## GCC's probing

**S74. Bandwidth probes for GCC** (NET-PATH, shared with NET-LIVE; [congestion.hpp](../../engine/foundation/net/include/crd/net/congestion.hpp), [quic_connection.hpp](../../engine/foundation/net/include/crd/net/quic_connection.hpp), `cc.gcc`; libwebrtc's `probe_controller.cc`, `bitrate_prober.cc`, `probe_bitrate_estimator.cc` and `alr_detector.cc` at the pinned branch-heads/8147; 2026-11-20). GCC alone climbs from 288 kbit/s at 8% a second (S72's 50 s to a 10 Mbit/s link); libwebrtc probes, and so does Cerid's GCC.

- **Interface version 6.** `CongestionPolicy::probe` (on by default), `probe_alr` (a probe at twice the estimate every 5 s while the source is application limited, libwebrtc's screen-share setting) and `probe_initial` (a probe at 3 times the estimate each second of the first 5 s, 100 ms long). A version 5 policy does not probe. `CongestionController::probe_bytes()` is the bytes a probe still wants; only GCC returns any. The slot grows to 2240 bytes (GCC's five clusters and the ALR budget).
- **The controller.** The first Application packet starts probes at 3 and 6 times the start rate; a target past 70% of the last probe probes again at twice it, up to the policy's maximum or 5 Mbit/s; a result not come within a second ends the search. A fall under 66% of the last target is a large drop, probed back to 85% of the rate before it when the delay detector returns to Normal from Underusing while the source is (or within 3 s was) application limited, at most once 5 s. No probe starts while the detector is out of Normal.
- **The prober.** A cluster is at least 15 ms of its rate (100 ms in repeated initial probing) and 5 packets, paced one datagram at a time at its rate, its bytes allowed in flight beyond the window; one 10 ms behind its rate is given up, a request not started in 5 s dropped. Clusters are known by packet number ranges (numbers rise), so packets carry no mark.
- **The estimator.** With 80% of a cluster's packets and bytes acknowledged and both intervals within (0, 1 s]: the lower of the send and receive rates, each over the bytes its interval spans; none when receiving ran more than twice as fast; 95% of the receive rate when it fell under 90% of the send rate (the link was found). Receive times are the peer's (S73) or, without them, each ACK frame's arrival less its ACK delay. A result becomes the delay-based rate and the target at once (at least 85% of the acknowledged rate where that is lower), and the loss controller's last second's least starts over.
- **The ALR detector.** A budget of 500 ms at 65% of the target, spent by each packet: the source is application limited past 80% of it left, until under 50%. The acknowledged rate is marked limited while it is, and moves fast again once a packet sent after the region's end is acknowledged.
- **Over QUIC.** While `probe_bytes()` is not 0, each 1-RTT packet is ack-eliciting and padded to its datagram (`probe_fills`). A fill is data: it goes only when the window and the pacer let data go, and a probe wanting bytes arms the pacer's timer as waiting data does.
- **Proof.** `test_gcc_probe.cpp`: the start's clusters, their pacing, padding and room; results that set the rate, the further probes and the ceiling; each estimator rule, with and without receive times; probing off and a version 5 policy; the given-up cluster and the dropped request; the ALR detector and periodic probes; the probe back after a drop; repeated initial probing. `test_quic_congestion.cpp`: a 500 kbit/s source finds a 4 Mbit/s path through a connection, from ACK frames alone and from receive timestamps, also while the prober receives 1 Mbit/s back. `fuzz_congestion.cpp`: the three switches (byte 1), the probe's rate, room and bytes (seeds `gcc-probe-alr` and `gcc-probe-initial`).
- **Measured** (2026-11-20). 10 Mbit/s, 40 ms, a 500 ms drop-tail buffer, a media source of 20 ms frames: the target reaches half the link in 0.19 s and 85% in 6.6 s, with 18000 bytes of padding and nothing dropped; without probes 39.5 s and 46.7 s. Through QUIC (4 Mbit/s, 50 ms, a 300 ms buffer, a 500 kbit/s source): 20 padded packets take the estimate to 3.8 Mbit/s and the source's frames arrive within one frame time; without probes the estimate stays at 668 kbit/s and the source falls 80 KB behind.
- **The initial backoff** (2026-11-21). Before any acknowledged rate an overuse halves the rate at most once 200 ms (libwebrtc's initial backoff interval, which its 50 to 250 ms feedback keeps by itself), not once an ACK frame: over a 10 Mbit/s, 40 ms path with a one-BDP queue a probe that found the link was followed by 12 halvings within 200 ms, to GCC's 5 kbit/s floor, and 16 MiB took 344 s; now the rate holds near 1.1 MB/s. `test_gcc.cpp` checks the spacing over two-packet frames.
- **Next.** Migration, NAT rebinding and LEO handover (NET-PATH): the server's half landed as [S75](#migration).

<a id="migration"></a>
## Paths and connection migration

**S75. Path validation, NAT rebinding and the peer's migration** (NET-PATH, threats T15 and T16; [quic_path.hpp](../../engine/foundation/net/include/crd/net/quic_path.hpp), [quic_connection.hpp](../../engine/foundation/net/include/crd/net/quic_connection.hpp), `quic.transport`; RFC 9000 sections 8.2 and 9, read 2026-11-20 through a summarising fetch, with sections 9.3.2 and 9.4 checked against rfc9000.txt; 2026-11-21). A client behind a NAT that rebinds, or one that moves, keeps its connection.

- **Paths in the sans-I/O interface.** `receive(path, ...)` names the path a datagram arrived on (the host's socket and the peer's address); `sent_path()` names the path of the datagram `send()` wrote, as `marking()` names its codepoint. The form without a path is the active one, so a single-path caller is unchanged. A path is the same interface for client migration, preferred_address and multipath later.
- **The table.** `QuicPaths` keeps four paths. One joins only after a packet from it opened (bytes alone never take a slot), and only 1-RTT packets open there. A full table gives up its least recently used path that is neither active, the fallback (the last validated path before the active one) nor the path a move waits on (a peer ID for it, or a preferred-socket validation: 2026-11-23), which a newcomer never ends; a validated path left behind stays, so a client returning to it needs no validation (section 9.3). A failed validation of the active path reverts to the fallback, or with none (a client forgets the path it left once its server followed) to the validated path that was active before and was heard from last (`QuicPaths::revert_target`; a client only to the server address it uses, section 9.6.1), before it would end the connection with no validated path left (2026-11-24, fuzz host-check 45321264762's seed 8702). Each path has its own three-times credit until validated (sections 8.1 and 9.3.1).
- **Validation.** A PATH_CHALLENGE of eight bytes from the connection's PRF goes once, then again after the probe period and twice as long each time (no more often than an Initial), until a PATH_RESPONSE echoes one of the path's last four, on whichever path it arrives, or three times the larger of the current and a new path's probe period passes (section 8.2.4). A challenge the credit kept under 1200 bytes validates the address only; an expanded one follows (section 8.2.3). Each path answers the latest challenge received on it, once and there; on a path ID's active path in a packet that is not probing (section 9.3.3), on that path whatever path ID carries the data and ACKs, since each path ID moves its own 4-tuples (RFC 10069 section 3.1.2): one with an ACK or data, or a PING added to an eliciting one even while the window holds data back (2026-11-23; every path ID since host-check 45173760052's find). A PATH_RESPONSE that answers no live challenge is ignored. Probing datagrams of other paths are 1200 bytes, unmarked, carry only probing frames, and are kept out of the controller, the pacer and the RTT estimate (`QuicSentPacket::off_path`). Active-path path frames go as ACKs do, never held by the window, and neither a PATH_RESPONSE nor a challenge due is held by a full sent-packet storage: the oldest outstanding packet is declared lost for its entry, once per packet (`QuicRecovery::evict`, counted in `path_evictions`; 2026-11-24, host-check 45296064704's find).
- **Following the peer.** A server, once confirmed, moves its datagrams to the path of the highest-numbered non-probing packet (section 9.3), so a reordered packet never moves it back; before confirmation, and on a client always, datagrams from an unknown path are counted and dropped (section 9). A probe alone gets an answer and this side's challenge (section 9.6.3) and moves nothing. A peer that kept its connection ID (a rebinding) is answered on the same ID; one that changed it gets an unused ID of its own never sent on another path (section 9.5), or the move waits until it gives one: the path validates meanwhile, its challenge waiting for the ID too, and the move happens in the packet that brings the ID, whichever path ID's packet carries it, unless a later non-probing packet chose another path or the path was forgotten (2026-11-23).
- **What starts again.** Until the new path is validated its datagrams keep to 1200 bytes and its credit, and the state stays the old path's. On confirming the address (section 9.4: "on confirming a peer's ownership"), unless only the port changed since the path the state was built on (`m_congestion_path`), the RTT estimate, a fresh controller of the same policy, the pacer, the delivery sampler, ECN validation (counts kept: the peer's span the connection) and the path MTU search from the family's base (1232 bytes for IPv6) start again. `QuicRecovery::restart_path()` sets a packet-number floor: older packets stay held for their frames but leave bytes in flight and give no sample, acknowledged or lost bytes, or ECN marks.
- **The attacks.** On a move the path before it is challenged too (section 9.3.3): a real peer still there answers with a non-probing packet and moves the connection back. An off-path attacker's forwarded copy, never confirmed, so costs the congestion state nothing; the spurious path, left unvalidated, is abandoned (section 9.3.2), and a return to a path proven to carry 1200 bytes ends its section 9.3.3 check. A failed validation reverts to the fallback (section 9.3.2) or, with none left, discards the connection silently (`QuicCloseInfo::path_lost`). A server keeps the address it reverted from, with the ID it sent there, so the client's next packet from there moves it back on that packet without linking anything new (section 9.5); no longer validating, that path gives the ID up when another needs one (2026-11-23). A forgotten path's peer ID is retired unless another path sends to it, so nothing links the old address to the new.
- **The host.** `QuicHost` passes routed datagrams from any address and follows the connection's path (its slot, its stateless-reset and Packet Too Big index); each datagram goes to `sent_path()`. The server no longer sends disable_active_migration, and gives a NEW_TOKEN token for each validated address its client moves to (section 9.3), a replaced token's outcome settling nothing.
- **Proof.** `test_quic_path.cpp`: the table, credit, timers, matching and expansion. `test_quic_connection.cpp` with a raw client on paths: a probe answered and validated, an unsolicited response ignored, a rebinding inside the credit keeping congestion state, an address change held to 1200 bytes and restarting the state once validated (IPv6 base too), the highest-numbered rule and a return without validation, a forwarded copy leaving the window and estimate as they were, a revert and a silent close, a changed connection ID answered on an unused one and the old one retired, nothing before confirmation; a revert kept with its ID and left on the client's next packet, and a move without an unused ID completed by the ID (in path ID 0's packet for path ID 1 too), cancelled by a later packet or by the address's failed validation (2026-11-23). `test_quic_recovery.cpp` and `test_quic_ecn.cpp`: the restarts. `test_quic_congestion.cpp`: transfers both ways through a rebinding and then an address change over lossy, duplicating, reordering paths. `test_quic_server.cpp`: a hosted client rebinding and moving, a token for each address. `fuzz_quic_connection` bit 7 (paths): three times per unvalidated path and the server reaching the client's address, 55368 libFuzzer runs clean after its first oracles were corrected. Over paths the server holds two of its client's IDs (2026-11-23, RFC 9000's minimum; four in a script opening with 0xF3), so a move may find none unused: the follow oracle then fails 9 of 83 libFuzzer finds and a committed input with the waiting move mutated away (with or without the kept revert, which the waiting move covers), and 50741 runs of the fixed code stay clean.
- **The client's own moves** (2026-11-21). `probe_path()` validates a socket of the client's own to its server's address and moves nothing (section 9.1); `migrate()` moves datagrams there now (section 9.2); the server follows on the first datagram from there (tested within one way's delay). Refused, changing nothing (`QuicMigration`): a server, before confirmation, the server's disable_active_migration, another server address or an unbound one, the active path, no peer ID unused on any other path (section 9.5). An own path has no amplification limit (`QuicPaths::trust`: the server's address is proven) but owes its validation; on moving, congestion control, the RTT estimate, the pacer, ECN validation and the path MTU search restart (section 9.4: the local socket changed). A failed validation reverts to the path before (section 9.3.2). Once the active path is proven and the server's non-probing packets arrive on it, the client forgets the path it left and retires that ID, so the server issues the next move's. It keeps that path one validation timeout first (2026-12-14, `Tuples::left_until_ns`): the server's section 9.3.3 check of it, which runs as long, is answered there as section 8.2.2 requires; forgotten at once, the client dropped every challenge of that check (seen on both moves of the relayed move case: the server's check failed each time), another move forgets it at once, and a move that needs its peer ID gives it up then (the next ID a round trip later).
- **IDs for waiting paths.** A path admitted without a peer ID takes one when a NEW_CONNECTION_ID arrives or a validation ends (`address_paths()`); before, it never got one. With none unused, every path left behind on the least recently used ID that is not the active path's is forgotten (the fallback only once the active path is proven, never one under validation), so the ID retires and the peer's replacement reaches the waiting path; the peer's next non-probing packet there moves the connection. A rebinding whose old mapping still answers leaves two paths on one ID: both go. With active_connection_id_limit 2 at both ends, serial moves each take the IDs the move before left. The path a packet came by is not forgotten while that packet is read (2026-11-23): a drop its own frames ask for (its ID given up at its admission, a NEW_CONNECTION_ID or a PATH_RESPONSE in it; a client's fallback) waits until the packet chose its path (`decided()`) and does not happen when the packet moved the connection there or started that path's validation; a path forgotten afterwards leaves the rest of the datagram from a path not known, which its next 1-RTT packet admits again. Before, the frames read on, and the move decided, on the emptied slot, so a later path admitted in it took a move it never asked for, a server's to its preferred socket without validation.
- **Proof (own moves).** `test_quic_congestion.cpp` `[client-migration]`: the refusals, a probe then a move the server follows, a move without probing as the old network goes over 2% loss, 1% duplication and 10 ms jitter (3 seeds, both directions), a dead socket reverting, four serial moves back to the first socket, a quiet client's move and a one-way path's revert reaching the server within one way's delay, and two moves after a rebinding whose two paths share an ID. `fuzz_quic_connection` ops 0xFA and 0xF9 (sockets 1 and 2); its first run found the oracle checked before a revert at the transfer's end was sent (two inputs kept), then 541 s, 67563 runs clean.
- **The client host's sockets** (2026-11-21). `QuicClient::probe_path()` and `migrate()` take a connection to
  another socket of the host's set ([S33](#sockets)), refusing a stale handle (`NoConnection`) and a socket the set
  lacks (`NoSocket`); the host routes each datagram by its path's socket. The server answers on a new path only with
  an unused ID of the client's (section 9.5), and the NEW_CONNECTION_ID that gave it may be in flight on the path
  left behind: a move announces every ID the server has not acknowledged again from the new path. Without that, a
  client whose first network vanished at the move was never followed (the server waited for an ID) and its
  validation failed back onto the dead path. A Packet Too Big report moves the search only when it arrived on the
  active path and quotes a packet sent there since its state last started (`path_too_big(path, ...)`), so a report
  about a path left behind never shrinks the new one.
- **Proof (host).** `test_quic_client.cpp` `[client-migration]`: a probe then a move the server follows over three
  hostile seeds (loss, duplication, jitter), the left socket quiet once followed; the refusals; a dead second network
  reverting; a move while the first socket's host is busy and after its network is gone; four serial moves; a host
  of two sockets that searches the path MTU only where both forbid fragmentation; and a move between two real UDP
  sockets on the loopback. `test_io_loop.cpp`: datagrams naming their socket, answers leaving by it, the per-socket
  receive bound, an empty or oversized set refused, the simulated wait, two real UDP sockets answered and `run()`
  woken by the second, and the send queue's per-socket order, busy and refusing sockets and a socket the set lacks,
  checked against a model over 32000 random operations with a stalled stretch (each socket's count recounted, a
  socket under its share never refused); a stalled socket's answers leaving the other's share. Admission:
  `test_quic_client.cpp` fills a stalled first socket to its limit of an 8-slot queue and moves; `test_quic_server.cpp`
  refuses on the second socket; `test_quic_congestion.cpp` holds the active, probing and closing paths' sockets. `test_quic_pmtu.cpp`: reports from another socket or
  address refused.
- **The server's preferred address** (section 9.6, 2026-11-21). A server configured with one
  (`QuicConnectionConfig::preferred_socket`, either family) issues its ID as sequence 1 with its token (section
  5.1.1) and sends none when it opened on that socket. It answers there at once and challenges the client's path,
  even before it holds a client ID for it (a path waiting for one is validating, never a path left behind to give
  up); it moves its datagrams there only once it validated that path and the client's highest-numbered non-probing
  packet arrived on it, and then forgets every other socket's path and drops their datagrams (section 9.6.2). A
  server's datagrams on any other socket are dropped: its address changes in no other way (section 9). A client
  holds the ID as a NEW_CONNECTION_ID frame's, validates the address of its active path's family (IPv4-mapped where
  its path is) from its active socket once confirmed and moves once validated (`follow_preferred_address`, section
  9.6.1; never from a path that names no server address); `migrate()` to it waits for the validation; a client
  that moves socket first validates it again from there and never returns to the socket it left (section 9.6.3);
  once there, paths to the server's first address are forgotten and refused (`OtherServer`), and
  disable_active_migration closes the handshake address alone (section 18.2). A PATH_CHALLENGE's packet carries the
  local IDs owed (2026-11-24; NEW_CONNECTION_ID is probing, section 9.1): a peer answers a new path only with an ID
  unused elsewhere (section 9.5) and ngtcp2 drops a challenge it has none for, while a client issues its IDs in the
  send that carries its first challenge there, so those on the active path could be read after it.
- **A client rebound on its way there** (2026-11-23). Until the server moved there, the client's paths to its
  preferred socket are its one move there: a new address that carries the ID a path there was sent to is that path
  rebound and shares its peer ID (section 9.5), as one with the active path's ID does anywhere. Before, it waited
  for an ID the client could not send once its old mapping was gone (the server holding both of its IDs in use).
  While the move waits for its validation, the server sends from its first socket to the client's new address when
  its path there is validated and addressed (sections 9.3 and 9.6.2), not to the old mapping until a validation
  fails and closes the connection.
- **Proof (preferred address).** `test_quic_congestion.cpp` `[preferred-address]`: the move (the client's
  PATH_RESPONSE lost, so the server sees the client there before its validation ends), a dropped first-socket
  datagram, an unreachable preferred socket, the manual moves and refusals, a pending move following the client to
  a new socket, a move before reaching it as the first network goes, the IDs riding the challenge (a server that
  reads nothing else after confirmation answers there), a rebinding on the way there (the shared ID)
  and a rebinding while the server cannot yet validate there (its first socket following), three hostile seeds both
  ways, and the
  configurations, families and forms. `test_quic_client.cpp`: a client host follows its server to the server
  host's second real UDP socket on the loopback. `fuzz_quic_connection` op 0xF7: its first runs found the pending
  move drawing a client back to a socket it left (fixed) and three oracles too strict; then 481 s, 60117 runs
  clean.
- **Proof (interop).** `quic_interop.py` against ngtcp2 1.26.0, each way: the relay is a NAT (a server-facing
  socket per client address) that rebinds in the middle of a transfer on another port, on another address, and over
  a lossy path; a client moves to its second socket a quarter of the way in, on the loopback, through a lossy relay
  and after a rebinding; disable_active_migration refuses the move; a server offers its second socket as its
  preferred address and a client follows it, declines it, or follows it and then moves. Both ends report the path
  they ended on, held to each other and to the relay's mappings. The ngtcp2 peer sends each packet by the socket and
  toward the address of the path ngtcp2 wrote it for. Teeth: a server that never follows its client fails every
  ngtcp2-client move and rebinding; a client that never follows the preferred address fails every Cerid-client
  preferred case but the declined one.
- **Next.** LEO handover awareness landed as [S76](#handover).

<a id="handover"></a>
## Scheduled handovers

**S76. Handover-aware congestion response for LEO links** (NET-PATH, threat T16; [handover.hpp](../../engine/foundation/net/include/crd/net/handover.hpp), [quic_connection.hpp](../../engine/foundation/net/include/crd/net/quic_connection.hpp); Kamel, Zhao, Li and Pan, "StarQUIC", LEONET 2024, doi 10.1145/3636534.3696227, read in full 2026-11-21; 2026-11-21). A Starlink terminal hands over to another satellite every 15 s, at seconds 12, 27, 42 and 57 of each UTC minute, and loses packets and gains delay for about 100 ms each time; read as congestion, each handover costs a reduction.

- **The schedule.** `HandoverSchedule` names the events on the connection's own clock (nothing in crd-net reads a clock): a period, a phase, and guards before and after each event inside which a packet sent may cross it (covered). `starlink_handover_schedule(now, utc, lead)` builds Starlink's from a reading of the connection's clock and UTC made together (the terminal's own NTP server gives one); `lead` moves the events earlier for a sender that far from the terminal (StarQUIC's sender sat by the point of presence). The 12-27-42-57 timetable is a dated preset, not logic. Valid: none, or a period of 1 s to an hour, a phase below it, and guards covering at most an eighth of it together, so a schedule hides at most that share of a path's losses.
- **The response** (StarQUIC section 3.2, the window freeze, by send time). A covered packet's loss is detected, retransmitted and leaves bytes in flight as any, but reaches neither the controller nor the delivery sampler's loss count (no reduction, no loss rate, no undo: its spurious acknowledgement is kept from the controller too, so it never undoes a genuine reduction), starts or ends no persistent congestion run, and is no black hole for the path MTU search (`handover_losses` counts them). Cerid's own addition, measured below: a covered packet's RTT sample and peer receive time are no delay signal (HyStart++, BBR's model, SCReAM's queue delay, GCC's trend), while the RTT estimate behind the timers takes them. No PMTU probe leaves while covered. ACKs still grow the window, and CE marks are never forgiven.
- **Whose schedule.** Local, authored configuration (`QuicConnectionConfig::handover`, `set_handover()` live); a peer never sets one. It describes the link the congestion state was built on: a move that restarts that state (section 9.4) clears it, a port-only rebinding keeps it.
- **Proof.** `test_handover.cpp`: validity, coverage at both guards' ends, every period, near the clock's wrap, Starlink's seconds on any clock, a lead and asymmetric guards. `test_quic_recovery.cpp`: covered packets neither start nor end persistent congestion and name their RTT samples. `test_quic_congestion.cpp` `[handover]` over a LEO link (`Path::down_at`: the hop loses what crosses it during each outage, the client's datagrams as they leave the bottleneck and the server's as they reach the terminal) with teeth for each rule: no schedule or one 7 s off reduces at each handover, counted over handovers every 2 s (per run, what held in 160 runs of each of CUBIC and BBR over four seeds and twenty first-handover phases: a cut after all but one without the schedule, CUBIC at most one in two with it, BBR sooner with it over the case's runs; CUBIC's speed on a one-BDP queue is chance and unclaimed); an outage inside the guards reaches no persistent congestion and one outlasting them does; reordered covered packets undo no genuine reduction; GCC on receive timestamps through a 25 ms step makes no reduction after the handovers (2 without the receive-time rule); no probe while covered; refusals and the clear on a move. `fuzz_quic_connection` op 0xF6 with its seed in the corpus.
- **Measured** (10 Mbit/s, 40 ms, a one-BDP drop-tail queue, a handover every 15 s losing 60 ms then adding 30 ms for 150 ms). In the 2 s after each handover BBRv3 makes 4 reductions instead of 6 and delivers 7% more; CUBIC 1 instead of 2, 1% more (its drop-tail sawtooth dominates; StarQUIC found CUBIC unchanged in emulation too). With 40 ms lost and 80 ms added for 100 ms, SCReAM's least target rate rises 16 to 21% and it ends 51 to 67 ms sooner and GCC's 53%, GCC delivering 36% more after each handover. A 1.2 s outage collapses CUBIC's window to its minimum by persistent congestion unless the guards cover it, and then the 2 s after deliver 57% more.
- **Learning the phase** (Cerid's own design, 2026-11-21; the published LEO controllers read UTC, StarQUIC, or detect each reconfiguration as it happens, LeoCC by 10 ms ICMP probing as OrbCC describes it, arXiv 2508.19067). `HandoverLearning` names the period and guards alone (`starlink_handover_learning()`); `HandoverPhaseLearner` ([handover_phase.hpp](../../engine/numerics/hesap-net/include/crd/hesap/net/handover_phase.hpp), HESAP-NET) folds the connection's own packets at that period (epoch folding, Leahy et al., ApJ 266:160, 1983): 64 bins a period, a bin observed when a packet sent in it was acknowledged or lost and disturbed when one was lost or its RTT rose by at least max(2 ms, 8 J) over the previous sample (J the RFC 3550 jitter of successive RTTs). Periods are counted, not packets. A two-bin window locks when at least 4 periods disturbed it, half of those observing it, and an exact binomial tail against the other bins' rate (Laplace's rule of succession) is at most 10^-3 over the 64 windows (integer Q62, rounded towards refusing); it keeps while 3 periods and a third of the observed ones disturb a window overlapping it and the same tail is at most 10^-3 over the 3 windows tried, so it is released once the handovers stop (without that tail a queue's two-datagram RTT steps and losses held a lock up to 26 periods after the last handover, 2026-11-25). The phase is each disturbing period's first disturbance from the window's onset bin, as a Theil-Sen line (Sen, JASA 63:1379, 1968) read at the period being sent, so a skewed clock is followed without lag. 15 periods are held (about 1.4 KB, in a slot of the connection since crd-net's public headers never include HESAP-NET's).
- **Learned versus authored.** A configuration naming both is refused; `set_handover()` ends learning and `set_handover_learning()` replaces the schedule; `handover_learned()` reports which is in force and `handover_locks` counts locks. The learner is fed ahead of the coverage gates (a covered loss or RTT still reaches it, or a lock would blind itself), keyed by send time (so the phase includes the sender's distance, with no lead to configure), and a move that restarts the path's state starts it over. A learned schedule is network-influenced: an on-path party or the peer can shape losses and RTTs to make one, but it can only hide what an authored schedule may (guards of at most an eighth of the period), recurrence is required, and it decays when the pattern stops (T16).
- **Learning proof.** `test_handover_phase.cpp`: bounds; Starlink's timetable on any clock (three origins, three offsets) locking within two periods of the fourth handover, to 12 ms; a delay step alone, a sample every 50 ms and a random loss a second; random losses at 1, 3 and 8 a second and a one-off burst never locking (the recurrence share alone would: removing the test locked on 1 a second); a clock 1000 ppm slow followed to 20 ms over 48 periods (the plain median lagged 121 ms); the release on the eleventh quiet period, and on a busy path (a random loss a second) a lock held every period while the handovers go on and released within the history once they stop (without the keep's tail it was never released); any time sequence; the tail against a direct sum. `test_quic_congestion.cpp`: BBRv3 under its own losses with a handover every 2 s locks by 21 s (measured: 19 s, the phase 2 ms off), then 13 reductions after 9 handovers against the authored schedule's 10 and none's 28 (16 on a clock 1000 ppm slow); CUBIC and BBR on a congested path with no handovers never lock at 1 s or 2 s (removing the test locked); a lock released after the handovers stop (in 40 runs it came by 14 s and went 8 to 13 quiet periods after the last; 12 to 26 before the keep's tail refused the queue's own disturbances in its window), and one held on losses alone (feeding the learner behind the gate lost it). `fuzz_estimators` op 6 (learner and tail oracles; 2.1 million libFuzzer runs clean) and `fuzz_quic_connection` op 0xF5 (the learned schedule held to the learning; 30,953 runs clean), with seeds.
- **Next.** The offloads ([S33](#sockets)): Linux GSO and GRO, Windows USO and URO, the io_uring receive and its
  zero-copy send and Windows' Registered I/O landed 2026-11-21; zero-copy receive needs a NIC that splits headers.

<a id="address-discovery"></a>
## Address discovery

**S77. QUIC address discovery** (NET-PATH, for NET-REACH; threats T15 and T16; [quic_transport_parameters.hpp](../../engine/foundation/net/include/crd/net/quic_transport_parameters.hpp), [quic_frame.hpp](../../engine/foundation/net/include/crd/net/quic_frame.hpp), [quic_path.hpp](../../engine/foundation/net/include/crd/net/quic_path.hpp), [quic_connection.hpp](../../engine/foundation/net/include/crd/net/quic_connection.hpp); draft-ietf-quic-address-discovery-01, read in full 2026-11-21). An end learns the address its datagrams leave a NAT from, as its peer sees it, inside the connection: the reflexive address NET-REACH's candidates and a NAT rebinding's detection need, with no STUN server.

- **Negotiation** (section 3). `QuicTransportParameters::address_discovery` is the NET-STD flag, `Off` by default and then never sent; `Provide`, `Receive` and `Both` send 0, 1 and 2, and any other value read is TRANSPORT_PARAMETER_ERROR. It is in a server's early data context, so a ticket's 0-RTT is refused once it changed, and a client whose 0-RTT was accepted closes with PROTOCOL_VIOLATION if it did change. An end that cannot see its peers' reflexive addresses (a server behind a proxy or a load balancer that rewrites them) does not offer reports: one would reveal its internal network (section 6.2).
- **The frame** (section 4.1). OBSERVED_ADDRESS (0x9f81a6 for IPv4, 0x9f81a7 for IPv6): a sequence, the address and the port. It is an ack-eliciting probing frame of the application space; in an Initial or Handshake packet, or to an end that did not ask for reports, it is PROTOCOL_VIOLATION.
- **Sending** (section 5). An end that offers reports to a peer that asks sends each path one, from the moment the path joins (the handshake's, a rebinding's, a migration's, a client's own new path), in the first 1-RTT packet there: the peer's address on that path, an IPv4-mapped one as IPv4, never a scope. Sequences rise over the whole connection. A lost report is owed again on its own path only; a reused path slot never takes an older report's loss. On the active path a report goes as an ACK does; on another path it only rides with a PATH_CHALLENGE or PATH_RESPONSE, so a packet replayed from a spoofed address draws no datagram the path validation does not already send (section 6.2), and a replayed duplicate opens no path at all.
- **Receiving.** Reports are kept per path, the newest sequence winning (an older or equal one is ignored); `observed_address()` reads the active path's, `paths().observed()` any path's, and `address_observations` counts those taken. Nothing in the transport acts on a report: a peer may lie (section 6.1), and NET-REACH decides how far to trust one.
- **Proof.** `test_quic_frame.cpp` (both families byte for byte, every truncation, the type's encodings and bounds, placement, probing), `test_quic_transport_parameters.cpp` (each value both ways, every refusal, the early context and the client's check), `test_quic_connection.cpp` `[address-discovery]` (refusals, per-path sequences and probing on a raw client; the report on the handshake path, a rebinding's riding with its challenge, a lost one resent there alone, a spoofed replay drawing nothing, mapped and scoped addresses; every pair of modes over paths that lose, duplicate and reorder; a client following its rebinding and an address change; a changed value refusing 0-RTT), and the codec and connection fuzzers (bit 6 runs the NET-STD drafts; every report a path holds names an address of the harness).

<a id="multipath"></a>
## Multipath

**S78. Multipath QUIC** (NET-PATH; threats T15 and T16; [quic_frame.hpp](../../engine/foundation/net/include/crd/net/quic_frame.hpp), [quic_transport_parameters.hpp](../../engine/foundation/net/include/crd/net/quic_transport_parameters.hpp), crd-crypto's [quic.hpp](../../engine/foundation/crypto/include/crd/crypto/quic.hpp), `quic.multipath`; RFC 10069, read in full 2026-11-21, its codepoints checked against the IANA QUIC registry that day; 2026-11-21). draft-ietf-quic-multipath-21 became RFC 10069 on 2026-11-07 with the draft's suggested codepoints, which picoquic v2026.11.08 already sends. A connection uses several paths at once, each with its own path ID, connection IDs and packet number space: a phone keeps Wi-Fi and cellular, a game's input rides two paths at once, a call fails over without a pause.

- **Wire layer (landed).** The nine frames of section 4 (`PathAck`, `PathAbandon`, `PathStatus` for BACKUP and AVAILABLE, `PathNewConnectionId`, `PathRetireConnectionId`, `MaxPathId`, `PathsBlocked`, `PathCidsBlocked`): 1-RTT packets alone, anywhere else PROTOCOL_VIOLATION; a path ID or Maximum Path Identifier above 2^32 - 1 is above any limit, PROTOCOL_VIOLATION. PATH_ACK is an ACK of one path's space, neither ack-eliciting nor congestion controlled, written by `write_quic_path_ack` through the ACK writer itself; PATH_NEW_CONNECTION_ID is probing as NEW_CONNECTION_ID is (picoquic reads it so too). The four PATH_ABANDON reasons are `QuicTransportError` values, asserted equal to the register's. `initial_max_path_id` (0x3e) reads up to 2^32 - 1, else TRANSPORT_PARAMETER_ERROR; it is in no server's early data context (section 2.1: never remembered). `quic_check_multipath` refuses a zero-length connection ID on either side once both ends offered it; every QUIC AEAD's nonce is 12 bytes, so the shorter-nonce refusal never applies.
- **Nonce.** crd-crypto's `quic_packet_nonce` (section 2.4): the IV exclusive-or the path ID's 32 bits and the packet number's 64; `QuicPacketKey::seal` and `open` take the path, 0 by default, which is RFC 9001's nonce, so path 0 and a connection without multipath share one code path. A key's confidentiality limit counts the packets of every path (section 7.3).
- **Protection per path (landed 2026-11-21).** `QuicPacketProtection` holds one 1-RTT number space per path slot (kQuicMaxPaths, named as the recovery's): its path ID, which every 1-RTT seal and open puts in the nonce, its replay window, and the packet numbers the key phases are checked against, since numbers compare only within one space. The phases themselves are the connection's (section 2.5): a packet whose bit differs from the current phase goes to the previous key while it is held when its path has opened nothing under the current key or the number is below that path's first, else to the next key; section 6.4's KEY_UPDATE_ERROR compares a path's numbers with that path's older and newer keys only; an acknowledgement allows the next update only when it covers the first packet the current phase sealed on that path. `open_path` refuses an open slot or an ID open elsewhere and `close_path` the last open slot; a closed slot neither seals nor opens (NoKeys). Slot 0 is path ID 0, open from start; 0-RTT is path 0's and long headers ignore the slot. A path ID is used once: the connection never reopens one, so a reused slot never repeats a nonce.
- **Negotiation (landed 2026-11-22).** A connection offers multipath when its `parameters.has_initial_max_path_id` is set, with initial_max_path_id at most kQuicMaxPaths - 1 (0: multipath used, no further path ID, section 2.1); a client offering it refuses a zero-length connection ID at `connect()`, and `quic_check_multipath` runs where the peer's parameters are read, so a zero-length ID either way is PROTOCOL_VIOLATION. `multipath()` is true once both offered. Then path ID 0's IDs go in PATH_NEW_CONNECTION_ID and PATH_RETIRE_CONNECTION_ID frames (section 3.2's SHOULD), while NEW_CONNECTION_ID and RETIRE_CONNECTION_ID still count for path ID 0. Each received frame is read under this side's limit (section 4): a path ID above it, a PATHS_BLOCKED naming more, a MAX_PATH_ID below the peer's initial_max_path_id or a PATH_CIDS_BLOCKED past this side's next sequence (`QuicCids::local_next`) is PROTOCOL_VIOLATION; PATH_ACK of path ID 0 runs the ACK frame's own handler (`ack_frame`); MAX_PATH_ID raises `peer_max_path_id()` and is ignored otherwise; PATH_STATUS keeps the newest per sequence (`peer_path_status()`); the BLOCKED frames inform; PATH_ABANDON of path ID 0, the only path, closes with NO_ERROR (section 3.4). ACK frames stay path ID 0's acknowledgements, as section 2.3 allows while one path is open, and they alone carry receive timestamps. Unnegotiated, every one is FRAME_ENCODING_ERROR (RFC 9000 section 12.4).
- **Routing by path ID (landed 2026-11-22).** A 1-RTT packet decodes, opens and is recorded in the slot whose protection holds its Destination Connection ID's path ID (`slot_of`), and is dropped when none does; only path ID 0's packets reach S75's migration, so a packet on another path ID never moves path 0 (section 3.1.2). An ACK frame acknowledges path ID 0's slot and a PATH_ACK its own path ID's, through the receiving slot (`via`): the recovery, the control, the RTT and bytes in flight and the key phases (section 2.5) are that slot's, and a path ID whose state is gone is silently ignored (section 4). PATH_STATUS keeps its newest sequence per path ID, for any path ID under the limit (section 4.3). `QuicCids::open` takes path IDs once and in rising order, one passed over consumed with them (`consumed()`): a closed path ID never opens again (sections 2.4 and 3.4). The routing changes no behaviour while this side's limit is 0 (the `[net]` cases unchanged); its drop, ignore and per-path-ID status branches are proven with the lifecycle. Proof of the order: `[cids]` (opening order, reuse and passed-over refusals, the largest path ID last) and `crd-fuzz-net-quic-cids` (its model refuses every consumed path ID); teeth: opening by `is_open` alone fails both.
- **Paths and identity (4-tuples landed 2026-11-22).** A path is its path ID, not its 4-tuple: one path ID may migrate, which section 3.1.2 makes RFC 9000's migration within that path ID and its own connection IDs (the preferred address stays path 0's, section 2.2), and two path IDs may share a 4-tuple (section 5.2: a second DSCP class). So each path slot keeps its own `QuicPaths` (S75), the handshake slot's inline and the others' allocated with their slot: its 4-tuples' validation, amplification credit (section 7.2: the limit applies per path) and observed addresses, the packet that last chose among them and whether the peer followed a move; the S75 helpers take the slot and use its path ID's connection IDs (`QuicCids` per path ID), so two path IDs on one 4-tuple never share an ID sequence or evict each other's 4-tuples. A datagram is read among the 4-tuples of its first packet's slot, named by that packet's Destination Connection ID (`datagram_slot`; a long header is the handshake slot's, an ID not this side's leaves the datagram to the leading slot for the stateless reset check, slot 0 until path ID 0 is abandoned), and a later packet of another slot is dropped; a 1-RTT packet goes to an ID of its slot's path ID (section 3.1). The client's own moves and the preferred address stay the handshake slot's. At most kQuicMaxPaths path IDs open at once, so per-path state is a fixed pool (the server-side open above). Section 7.1 asks for packet number state only after validation, but the client's PATH_CHALLENGE is packet 0 of the new path ID's space and the server must open, acknowledge and answer it there with an ID of the same path ID (section 3.1), so the number space (protection, recovery and its sending control) opens at a path ID's first authenticated packet on a server and at the opening on a client: only the authenticated peer can cause it, within this side's limit, and a path ID's ID space, open from the IDs issued for it, counts against the same kQuicMaxPaths through its retention; the local `initial_max_path_id` is kQuicMaxPaths - 1 and MAX_PATH_ID rises as abandoned IDs free slots, path IDs never reused (they are in the nonce).
- **Recovery (landed 2026-11-21).** `QuicRecovery` holds the Initial and Handshake spaces and one Application space per path slot, each slot with its own RTT estimate, probe timeout and backoff, loss detection, reordering thresholds (S37) and bytes in flight; slot 0 is the handshake's path and its estimate serves the Initial and Handshake spaces, so a connection without multipath is slot 0, every call's default, and every earlier case runs unchanged. `open_path` takes a slot's `QuicPathRecovery` and sent-packet storage from the connection, which allocates both when the path validates (section 7.1; numbers from 0, the initial estimate); slot 0's first state is inside the recovery, so a connection without multipath carries one slot (`QuicRecovery` 2792 bytes on x86-64, 2744 before); `close_path` forgets a path ID: the slot closes first, so `on_path` is false for its packets, then each one outstanding is reported lost for its frames to go back to the connection's queues, which no controller hears as congestion. Slot 0 closes only after confirmation and both handshake spaces' discard, and its receive timestamps end with it (only ACK frames, path ID 0's, report them); the last open slot never closes. `stop_path` (landed 2026-11-22) leaves an abandoned path's slot receiving alone until `close_path`: its outstanding packets reported lost at once, off every estimate; then no send or ACK frame taken there (NoPath), no timer armed for it, its probe period without backoff and outside the largest. One loss detection timer is the earliest of every path's, and a probe backs off its own path. A PATH_ACK may arrive through any slot (`on_ack`'s `via`): RTT samples are taken regardless, and the minimum RTT restarts when the arrival slot changes or closes (section 5.4). Key updates, closing, draining and the idle timeout wait three times `largest_probe_period_ns`, the largest among the open paths (sections 2.5 and 2.6). `on_ack_acknowledged` retires a path's received ranges when its PATH_ACK rode another path. `QuicSentPacket::path` names each packet's slot in the padding it already had.
- **Congestion, ECN and PMTU per path (landed 2026-11-21).** [quic_path_control.hpp](../../engine/foundation/net/include/crd/net/quic_path_control.hpp)'s `QuicPathControl` is one slot's sending state: the controller with its delivery rate sampler and pacer (S66), ECN validation (S67), the PMTU search (S68) and the link's handover schedule with its learner (S76), never copied or moved (the controller reads its sampler); `bind` keeps its state for a new 4-tuple and `restart` starts every part over. The connection keeps slot 0's inline and an array of slots, the others to be allocated with their slot; each recovery event reaches the control of its packet's slot after `on_path()`, so a closed slot's packets touch nothing, an ACK frame's end and a timeout's detection reach the acknowledged or timed-out slot's, a Packet Too Big the quoted packet's, and a sent packet is stamped and counted on the slot it leaves on (`send_slot()`, the handshake's until scheduling lands). `set_congestion` reaches every open slot and sets the policy later paths start on; the peer's `max_udp_payload_size` is every slot's ceiling, kept across a move; the datagram frames take the smallest open path's size, since any path may carry one; the pacer timer is the earliest of the slots'. A move of slot 0's 4-tuple keeps its state for a new port and otherwise starts every part over and ends the schedule (RFC 9000 section 9.4). `set_handover` and `set_handover_learning` address the leading path (the handshake's until path ID 0 is abandoned) until path IDs give the others a name. Owed: a PTO on one path resending on another and any path carrying a forgotten path's frames (sections 5.6 and 5.7, with scheduling).
- **Coupled congestion control (landed 2026-11-22).** Section 5.3 keeps congestion state per path and names RFC 6356's LIA for paths that may share a bottleneck: `CongestionPolicy::coupled` (congestion interface version 7) couples NewReno's congestion avoidance across the connection's `CongestionCoupling`, which every path slot's control joins (slot 0's now, each further slot's where the lifecycle opens it); the coupling is declared before the controls so it outlives them, and a controller joins in `make_congestion` and leaves in its destructor, so a live swap, a restart and a closed slot keep the membership exact. Equations 1 and 2 become one divisor of acked * MSS, cwnd_total / alpha = (SUM s_j)^2 / MAX (s_j^2 / cwnd_j) with s_j = cwnd_j * rtt_max / rtt_j (section 4.2's scaling), at least the member's own window, computed exactly in integers at every ACK frame (an RTT under 2^-14 of the largest counts at that bound, which keeps every product in 128 bits); one member alone is NewReno to the byte. A member counts min(cwnd, flight) once it has an RTT sample (section 3: an idle or application-limited path counts what it has in flight, and after a reduction the window is ssthresh already); the asking member counts its own window and smoothed RTT. The carried remainder of NewReno replaces the RFC's one-byte floor where the quotient is 0: it keeps every increase exactly. Slow start, the reduction, recovery and the undo stay NewReno's (section 3). Coupling is NewReno's alone: RFC 6356 extends Reno's congestion avoidance and defines no coupled CUBIC, BBR, Prague or delay-based controller, and OLIA and BALIA have no RFC, so `congestion_policy_valid` refuses a coupled policy of any other algorithm. Proof: `test_quic_path_control.cpp` and `test_quic_congestion.cpp` `[coupled]` (a control's and a connection's membership through starts, swaps, a move, a reset and destruction), `test_coupled_congestion.cpp` (policy rules and membership; one member identical to NewReno over 30 s with loss; the divisor against equations 1 and 2 in floating point over 2000 random sets, with flights, unsampled members, RTT ratios past the bound and windows at kCongestionMaxWindow; over simulated bottlenecks two coupled paths beside a NewReno flow take 1.19 of its share where uncoupled take 1.96, two disjoint links stay 99.9% full, a ten times lossier path carries 9.7% of the total where uncoupled it carries 25.4%, the total 1.04 of the better path alone, and so with 20 and 160 ms RTTs) and the congestion fuzzer's twin oracle (a coupled NewReno and an uncoupled twin fed every event keep one state to the byte), with teeth for both.
- **Connection IDs (landed 2026-11-21).** [quic_connection_ids.hpp](../../engine/foundation/net/include/crd/net/quic_connection_ids.hpp)'s `QuicCids` owns both ends' IDs, one `QuicCidSpace` per path ID (section 3.2): path ID 0's inline and open from the start, each further one opened on storage its holder allocates at construction (the connection's, with the lifecycle; at most kQuicMaxPaths at once), closed with its own IDs unrouted and its peer tokens unwatched (section 3.4). Each space numbers its IDs both ways from 0 and keeps its own Retire Prior To both ways and its own active_connection_id_limit (section 2); an ID or a stateless reset token is unique in the connection, so one under two path IDs is PROTOCOL_VIOLATION. NEW_CONNECTION_ID and RETIRE_CONNECTION_ID are path 0's, the PATH_ forms any other's, and a sent frame's record names its path ID. A frame for a closed space is ignored (section 4). Retirements are counted once per ID (RFC 9000 section 19.15: "unless it has already done so"), a refused frame changes nothing (the close still goes to an ID the peer routes), so a peer's repeated frames under loss no longer reach CONNECTION_ID_LIMIT_ERROR, and an ID this side retired is not held again when its frame repeats while the retirement is outstanding (the 16 latest per space are remembered). The connection resolves each datagram's Destination Connection ID to its path ID and sequence (`find()`); the host's table keeps routing IDs to connections only. The frames are read since negotiation (above), path ID 0's replacements included; each further path ID's issuing up to the smaller maximum path ID comes with the lifecycle. Abandoning a path ID has two halves (section 3.4, landed 2026-11-22): `abandon()` retires the peer's IDs there at once, their tokens unwatched and no PATH_RETIRE_CONNECTION_ID owed (the PATH_ABANDON frame retires them), ignores the peer's frames for it from then on and issues, rotates and announces nothing more there, while this side's IDs stay routed so that packets still in transit open and draw no stateless reset (section 3.4.2); `close()` unroutes them when the three PTOs of retention end. A sent frame's record names its path slot as well as its space and number, since every path numbers from 0, and the connection numbers each path slot's Application space apart (its next and skipped numbers, owed probes and run of ACK-only packets).
- **Server-side open (landed 2026-11-22).** Path slots 1 to kQuicMaxPaths - 1 are allocated at construction when the limit is above 0 (`PathSlot`: recovery, sending state, 4-tuples and one ID space each), so a path ID opens without allocating on the peer's behalf. At negotiation an ID space opens for each path ID up to this side's limit and IDs are issued in those up to the peer's (`QuicCids::top_up`'s `max_path_id`, section 3.2.1). A confirmed server reads a packet to an ID of a path ID open in no slot in a free slot opened tentatively (`begin_path`: the protection's number space and the 4-tuples); the first packet there that authenticates commits it (`commit_path`: recovery, control, the 4-tuple's validation, `paths_opened`), and a datagram whose first packet does not authenticate undoes it with its amplification credit (`undo_path`). The open slots take turns in `send()`, each writing its own space's PATH_ACK, PATH_RESPONSE and PATH_CHALLENGE under its own amplification credit, no data and no PMTU probe before its 4-tuple validates, and nothing at all before it holds a peer ID of its path ID (`addressed`: a first packet that overtook the client's PATH_NEW_CONNECTION_ID is answered once that arrives); its challenge timers and expiry run with the handshake slot's, a failed validation leaving the slot without data. A PATH_ACK of a path ID whose ID space is open and not abandoned acknowledges a space never opened here: PROTOCOL_VIOLATION (RFC 9000 section 13.1). QuicHost watches `quic_path_ids()` path IDs' peer tokens per connection and keeps each connection's limit below its `QuicHostLimits::path_ids`.
- **Client open (landed 2026-11-22).** `add_path()` opens a client's further path (section 3.1) to the server's address or its preferred one, with `probe_path()`'s refusals; `disable_active_migration` forbids the handshake address alone (section 2.2), and two path IDs may share a 4-tuple (section 5.2). It takes the smallest path ID within both limits that no slot holds, whose ID space is open and not abandoned and that holds IDs both ways, in a free slot (`free_slot` and `claim_slot`, which the server's `begin_path` shares). The client's own 4-tuple is trusted (no amplification limit) and validated at once. Data and the PMTU search wait for the server's answer to the expanded challenge (`carries_data`: a server's further 4-tuple once `validated`, a client's once `proven`), and a path whose validation failed carries none and is abandoned (Lifecycle below). Section 3.1.2 allows any frame on a new path ID within the limits; data still waits, so that section 3.1's "MUST validate" and "If validation fails, the client MUST NOT use the path" never cost data sent into a path that fails. A refusal changes nothing else: NoMultipath; NoPathId, with a PATHS_BLOCKED carrying the server's limit when that one is the smaller (section 3.2.1); NoConnectionId, with a PATH_CIDS_BLOCKED for the smallest path ID without the server's IDs, its Next Sequence Number `QuicCids::peer_next` (section 4.7). Either BLOCKED frame is sent again when lost while what it reports stands, and the receiver counts it (`paths_blocked`). `QuicClient::add_path` opens one from a host socket.
- **Lifecycle (abandon landed 2026-11-22).** Either end abandons a path ID: `abandon_path()`, the peer's PATH_ABANDON, or a further slot's active 4-tuple failing validation (section 3.1: "the endpoint MUST explicitly close the path"; section 4.2.1 names no code for it, so PATH_UNSTABLE_OR_POOR). `QuicCids::abandon` retires the peer's IDs at once; the slot stops (`stop_path`: its packets in flight back to the queues as losses no controller hears; its control ended, leaving the coupling and the datagram size); a PATH_ABANDON is owed on any other path and sent again when lost; the receiver answers once, with NO_ERROR, whether the path ID was used or not. No frame names a path ID above the peer's limit (section 4): `abandon_path()` refuses one (NotOpen), and the peer's PATH_ABANDON of one above its own limit is not answered, its retention running from the frame. The stopped slot still opens and records what arrives, without following or validating, and its owed PATH_ACK rides at once in another slot's packet (section 3.4.3); PATH_ACK, PATH_STATUS and PATH_CIDS_BLOCKED frames of an abandoned or closed path ID are ignored (section 4). Retention (`QuicPathAbandon`): the slot and ID space close three PTOs (the largest of the paths still sending and the path's own, without backoff) after this side's frame is acknowledged, or after the peer's first frame when that comes later; copies extend nothing, and a peer that acknowledges and never answers holds nothing past those three PTOs (section 3.4 leaves it to the implementation). Closing unroutes the IDs, forgets the path ID's PATH_STATUS and frees the slot for the next path ID, numbered from 0. Path ID 0 (landed 2026-11-22) is abandoned as any other once another path sends (Figure 5): its frames and the answer go on another path, its stragglers are acknowledged there in ACK frames (path ID 0's on any path, section 2.3), and the lowest slot still sending leads (`lead_slot()`): `path()`, `paths()`, `path_control()`, the handover setters, the close and its answers, datagrams no slot claims (the stateless reset check), the PMTU report check and the validation timeout follow it. Path ID 0's own moves end with it (`probe_path()`/`migrate()` answer `Abandoned`, the preferred address is no longer followed). Reclaim (landed 2026-11-22): once path ID 0 closes, slot 0 is free like any other and holds a later path ID with the connection's own controller, the recovery's own state (`first_path()`) and the Application space's first storage. Its handshake roles go by path ID 0, not by the slot (`handshake_slot()`): the Initial and Handshake spaces, the amplification guard, ACK frames rather than PATH_ACK, the preferred address and RFC 9000's fallback; the server's address path ID 0 sent to is kept for `add_path()`, and receive timestamps stay path ID 0's. A path ID that spends its credit in slot 0 never disarms the connection's probe timeout (proven 2026-11-22). The leading slot is the lowest sending one whose active 4-tuple carries data (else the lowest sending), so a path ID still validating in a lower slot never takes `path()` or the close. The last path still sending: `abandon_path()` refuses it (`LastPath`), the peer's PATH_ABANDON of it closes the connection with NO_ERROR on that path (the SHOULD; path ID 0 alone before confirmation), and its failed validation discards the state silently (RFC 9000 section 9.3.2), as the handshake slot's failure with no fallback now abandons path ID 0 while others send. `QuicRecovery::stop_path` stops slot 0 once the handshake spaces are gone and never the last slot sending. A path still validating counts as sending: path ID 0 abandoned while a new path validates leaves the connection on that path (in effect section 3.4's MAY for a client trying a new path), and its failed validation then ends the connection without a CONNECTION_CLOSE; a server does not wait a PTO for a new path when its last one is abandoned, closing as the SHOULD asks. MAX_PATH_ID (landed 2026-11-22): each path ID that closes raises this side's limit by one (`local_max_path_id()`), the storage its ID space gives back opening the next path ID at once, so 1 + initial_max_path_id path IDs stay open for the connection's life and a closed one is never reused (sections 3.2.1 and 4.6); the frame is owed as the limit rises, is sent again when lost only while it still carries the latest limit, and the peer's frames are read under the raised limit. `add_path()` walks the open ID spaces (`QuicCids::open_after`), at most kQuicMaxPaths however far the limits rise, and a PATHS_BLOCKED owed at the server's old limit is dropped when MAX_PATH_ID raises it. Validations are paced (section 7.2, landed 2026-11-22): each validation of an address validated on no path ID holds one of kQuicMaxPaths turns (`validation_turn`) until its deadline, which it cannot outlive, so at most kQuicMaxPaths run at once over every path ID and 4-tuple (every further path ID and a rebinding together), and a further one starts when the earliest turn ends, its own full timeout counted from then. A validation underway takes no second turn; an address validated on any path ID (`address_proven`) is the peer's, so its checks, section 9.3.3's among them, wait for none. A deadline is never kNeverNs (`quic_validation_deadline`), so a saturating timeout still validates. PATH_STATUS frames share one rising sequence per path and an older one is ignored; MAX_PATH_ID never lowers, and PATHS_BLOCKED and PATH_CIDS_BLOCKED inform and are checked against the local limits (section 4.7).
- **Scheduling (path choice and status landed 2026-11-22).** Which open path carries the next data is a per-connection policy the application authors (`QuicPathChoice`, `set_path_choice()` live). `LowestRtt`, the default, gives a slot's data to the slot of lowest smoothed RTT (then the lower slot) that would send it in the same `send()` round: a usable data path not held for backup, its window and ledger with room for a whole datagram, its pacer released, its socket not held and amplification credit left (`yields_data()`), so a slot never yields to one that then sends nothing. Sparse data rides the lowest RTT; a backlog spills into every path's pacing gaps and full windows, using every path's capacity. `Turns` lets each path send as its own window and pacer allow. Under either choice a peer's PATH_STATUS_BACKUP path carries no data while another path it did not mark is usable (section 3.3: live, carrying data, no probe timeout pending); with every usable path backup, or the others dark, it carries data as any (`backup_held()`). A yielding slot's window is the application's limit (`on_app_limited`, no growth, no pacer armed); its acknowledgements, path frames and probes still go. `set_path_status()` sends this side's preference for any path ID open in this side's ID spaces and under the peer's limit (section 4.3): numbered per path ID from 0, nothing for the status in force, sent again when lost only while newest, never for an abandoned path ID, both ends' entries forgotten as the path ID closes. A redundant datagram (landed 2026-11-23, [S41](#quic-datagrams)) goes once on every path carrying data (`copy_paths()`: a data path neither held dark nor held for backup): the first slot to write it sends it as any, and a slot yielding its data writes only such copies and what is pinned to it (`m_own_open`, `own_allowed()`, `own_ready()`), inside its own window and pacer, which a waiting copy arms; never a first copy or unpinned stream data. A pinned datagram (landed 2026-11-23, `QuicDatagramSend::pinned` and `path_id`) is a flow kept on one path: queue() takes a path ID open in a slot (`QuicDatagrams::open_path()` from `commit_path`, slot 0 holding path ID 0 from the start; NoPath otherwise, Unsupported with `redundant`), and only that slot writes it, the other slots passing it by (their cursors skip it). It goes even while the slot yields its data or the peer marked the path backup, the application having chosen the route, as a copy goes: inside the slot's own window and pacer, which then hold it as data (`on_limited`, the pacer armed), the window marked application-limited only with nothing of its own waiting; a path held dark sends it only once it is no longer held. The ring frees in order, so what other paths sent behind it waits for it: the oldest datagram, never sent and pinned, gives way when queue() needs the room it holds that way (its path dark or slower while another sends), as owed copies do, while pinned datagrams with nothing sent behind them never give way (the application waits, as for any full queue). Its path stopping first (`begin_abandon`, `stop_path()`) drops it unsent where it stands, both Lost with outcomes and counted `unrouted`, so a reused slot never sends a stale pin; a datagram grown too large for the path is dropped where it stands too, so nothing waiting before it is touched. Streams pinned to a path (landed 2026-11-23, `QuicStreamSet::pin()` and `unpin()`, [S40](#quic-stream-set)) follow the same rule while the path is open: only that slot writes their data (`QuicStreamRoute`), also while it yields its data or is the peer's backup, inside its window and pacer, and lost data goes there again; their credit and control frames (MAX_STREAM_DATA, STREAM_DATA_BLOCKED, RESET_STREAM, STOP_SENDING) go on any slot carrying data, so a dark pinned path never stalls flow control. A path held dark sends their data only once it is no longer held: the application chose the route and may unpin. Their data is reliable, so once the path stops (`begin_abandon`, `QuicStreamSet::stop_path()`) the streams are unpinned and their data, lost or unsent, goes on any path. Every readiness query is routed (`has_data`, `gate_data`, `own_ready`, `has_content`), so a slot never counts another slot's pinned data as its own. An idle path's RTT is kept fresh (landed 2026-11-23, `path_refresh_ns`, 1 s by default, live through `set_path_refresh()`): a STREAM or DATAGRAM frame leaving on one slot makes every other `refreshable()` slot whose last ack-eliciting packet is that old owe two PINGs in two packets (`owe_refreshes()`, `kRefreshPackets`; a data path still sending, not `backup_held()`, section 3.3, nothing in flight and no probe timeout pending), which go as ACKs do; the second draws the peer's acknowledgement at once (RFC 9000 section 13.2.2), so the sample carries no ACK delay, which RFC 9002 section 5.3 would not take off a sample under the path's minimum (a path faster than it ever was), and it renews the slot's estimate (`QuicSentPacket::refresh`, `QuicRtt::sample`'s `renew`: smoothed RTT and variance replaced as by a first sample, the ACK delay taken off against the kept minimum), since one sample a second would move an exponential average too slowly to rank by. A path back from the dark (an ACK frame that ends its probe timeouts with a sample whose reported delay passed max_ack_delay, `QuicAckOutcome::rtt_held`, while another path is live, `owe_return_refresh()`; a tail loss whose probe is acknowledged on time keeps its estimate) owes the same two PINGs at once, whatever its idle time, and the first sample of a packet it sends from then on renews its estimate (`QuicRecovery::renew_rtt`): RFC 9002 section 5.3 counts the acknowledgements the dark held as path delay (a reported ACK delay of 3.25 s took a 40 ms path to a smoothed 469 ms), which ranked the path behind every live one until it idled a refresh period, so in three of the dark case's four runs it carried 22 to 42 of about 450 packets after it came back, where every run now carries 95 to 117 (2026-12-05). Section 5.9 asks for no keep-alives: only this side's data elsewhere starts one, so an end that only acknowledges sends none and a connection without data idles out as before; a refresh lost on a dead path becomes that path's probe timeout and dark-path handling before data goes there. Acknowledgements are placed by the choice too (landed 2026-11-23, sections 5.4 and 5.5). Under `LowestRtt` every path's PATH_ACKs (path ID 0's ACK frames) ride one carrier, the slot of lowest smoothed RTT among those that can carry them now (`carries_acks()`: `refreshable()`, so neither the peer's backup while another is usable nor a path with a probe timeout pending, and able to acknowledge); `choose_ack_slot()` keeps it until another ranks an eighth shorter (`kAckMoveShift`), so estimates crossing under jitter move nothing and the peer's minimum RTT restarts only on a real move (`ack_path_moves`). The peer then measures each path as its delay toward this side plus one return, so its own choice ranks paths by their delay its way, and a path left without data sends nothing (section 5.5's load). Under `Turns` (also switched to live) each path acknowledges itself, as does any path while the carrier cannot send (`ack_carrier()`). The timer, `has_content()`, the PMTU probe's ACK-first rule and the carried-along ACK all read `carried_ack_ns()`, so an owed acknowledgement is always one a slot that can send carries. Each rider's PATH_ACK takes a ledger record (`kRecordPathAck`) whose acknowledgement retires its ranges (RFC 9000 section 13.2.4); a full ledger holds none back. Fate sharing: ACK-only packets arm no probe timeout, so a packet carrying other paths' acknowledgements of more than PINGs (`m_beyond_ping`) carries a PING a round trip after the carrier's last ack-eliciting packet when none is in flight (RFC 9000 section 13.2.4; one outstanding, so its timeout is never pushed back). A carrier whose return goes dark meets that timeout within about a round trip and its probe period while the peer sends, and the acknowledgements go back to their own paths; acknowledgements of PINGs alone never elicit, so two ends whose carriers differ never trade PINGs while idle. The cost against per-path acknowledgements: a path that dies both ways takes the live path's acknowledgements with it for that one timeout. A path that goes dark holds no data back (section 5.7, landed 2026-11-22): no packet of a path is declared lost before an acknowledgement on it, so a probe timeout on a slot while another is live (`fresher_path(slot, 1)`: sending, carrying data on its active 4-tuple, no probe timeout pending, or one with a later `carried_ns`) settles every frame record of the slot's packets in flight as lost (`release_frames`): their frames go again on the live paths within their windows, a datagram among them is reported lost once, and the ledger's head is freed, while the packets stay in flight for recovery and the slot's controller, so a late acknowledgement or loss of one finds no record and counts nothing twice. A slot with a timeout pending carries no data while another data-carrying slot has fewer pending (`held_dark`, ranked rather than live or not): its probes are PINGs with its acknowledgements and path frames, so a path dark for long stays held while the path carrying its data takes a timeout of its own, and the path with the fewest pending sends as RFC 9002's single path does; of slots with as many pending, the one whose newest acknowledged ack-eliciting packet left later (`QuicRecovery::carried_ns`) ranks first, so a live path's own tail loss that ties a dark path at one timeout no longer lets the dark path's probes carry data (2026-12-06). A slot's window and pacer open only for its own probes, never another path's. With every path dark the first to time out still sees the others live and hands them its frames once; their timeouts then keep RFC 9002's probes.
- **Proof.** Landed: `test_quic_frame.cpp` `[multipath]` (every frame byte for byte, every truncation, every bound, placement, the frame properties), `test_quic_transport_parameters.cpp` (both ways, every refusal, the negotiation and its zero-length check, not remembered), crd-crypto's `test_quic.cpp` (section 2.4's nonce example, path separation in every AEAD, one limit across paths) and the codec fuzzer (path bounds, 1-RTT placement, PATH_ACK round trips, new seeds); `test_quic_packet.cpp` `[multipath]` (slots opened, refused and closed; one number on every path and each window's copies and stale numbers; a packet number decoded against its own path; another slot's packets forged under one integrity limit; a reused slot under its new ID; key phases across paths with per-path bounds; acknowledgements per space) and the packet fuzzer's path round trips (a packet opens only in its own slot, forged in slot 0, and is that slot's largest); `test_quic_recovery.cpp` `[multipath]` (eight cases: slots refused and read empty, each path's numbers, estimate, loss detection, thresholds and backoff under one timer, the minimum's restart, closing and reopening, slot 0's close, every path's owed ACK, the largest probe period, one path's new 4-tuple) and the recovery fuzzer's path slots (an isolation oracle: an operation on one slot leaves every other slot's estimate, thresholds, probe count, bytes in flight and largest acknowledged as they were; a closed slot's packets each reported lost off every estimate). `test_quic_path_control.cpp` (start and its refusals, every event's meaning, ECN validation and CE, the search's size reaching the controller, persistent congestion, moves that keep or restart, a live policy swap, schedule and learning, the pacer timer, a Retry's reset, two slots' controls apart) and the recovery fuzzer driving one control per slot, its isolation oracle covering each control's window, delivery, losses, ECN state, datagram size and pacer timer (an event routed to slot 0's control fails it). `test_quic_connection_ids.cpp` `[cids]` (spaces opened, refused at 2^32 and past kQuicMaxPaths, closed and reused; the peer's IDs per space under one connection-wide uniqueness, each limit and Retire Prior To its own space's, retirements bounded, sent, lost and acknowledged, a forgotten ID's repeated frame not held again; this side's topped up, rotated and retired per space; tokens watched while used) and `crd-fuzz-net-quic-cids`, every verdict against a model of each space with the host routing and watching exactly what is held. `test_quic_connection.cpp` `[multipath]` (negotiation in every offer combination, each accepted frame and every refusal under the limit, both ID forms, zero-length IDs, the config and `connect()` refusals) and the connection fuzzer offering multipath under its NET-STD bit (negotiated exactly when offered, the peer's limit never below its initial value). Abandoning (landed 2026-11-22): `[multipath]` cases of either end abandoning path ID 1 over lossy, duplicating links with data in flight, then path ID 2 in the freed slot; a lost PATH_ABANDON sent again; an unused path ID abandoned; a raw peer's 65 copies answered once, a straggler acknowledged on path ID 0 and the closed path ID's frames and packets ignored; a raw peer that acknowledges and never answers (closed at the bound, not a nanosecond before); path IDs above the peer's limit refused or left unanswered; both ends' failed validations; the refusals; `crd-fuzz-net-quic-recovery`'s stop operation (a stopped slot's packets lost off every estimate, then NoPath for sends and ACK frames, never a timeout's, closing reporting nothing more). Redundant datagrams (landed 2026-11-23): a `[multipath]` case over two paths 60 ms apart in RTT, each datagram of a voice-like flow arriving once per path with path ID 0's copy within its one-way delay and a stream beside it on path ID 0 alone (DataWatch), none on a path the peer marked backup, and with path ID 0 dark every datagram arriving over path ID 1 within its one way, nothing owed once path ID 0 timed out, each reported Acked once; 12 source mutations, each caught. Pinned streams (landed 2026-11-23): `[multipath]` cases over a path ID 1 30 ms slower each way that yields its data, each 500-byte chunk of a stream pinned to it read in 50 to 51 ms from either end and once the peer marks it backup while a plain stream beside it takes 21 ms; with path ID 1 dark the plain stream still in 21 ms and the pinned one waiting, never on path ID 0, until the path carries again, or, unpinned while dark, crossing path ID 0 within its 21 ms; a backlog pinned to the slower path growing its window, unmarked application-limited while flow control is far, and the faster path marked application-limited at once (2 ms, 37 packets in a second) when only data pinned elsewhere waits; over links losing 4%, duplicating 3% and jittering 4 ms, 160 KiB pinned to path ID 1 resent there (no full-size datagram on path ID 0) until either end abandons it, then completed whole on path ID 0 (four seeds); `test_quic_stream_set.cpp` (every refusal, the routes, a control frame never on a slot carrying no data, lost data resent on its slot, a stop unpinning and the slot reopened without the pin, a 0-RTT rejection keeping open paths); `crd-fuzz-net-quic-stream-set` opening and stopping slots, pinning and unpinning, with routes on every take (each STREAM frame on the route its pin allows, nothing else on a route carrying no data, has_frame() exact per route, every pin checked after a stop) and a `pins` seed; thirteen source mutations each caught. Pinned datagrams (landed 2026-11-23): a `[multipath]` case where path ID 1 is 30 ms slower each way and yields its data under LowestRtt (a stream beside it on path ID 0 alone, DataWatch), yet each datagram pinned to it arrives once in its own one way (50 to 51 ms), from either end, also once the peer marks it backup, path ID 0's in 21 ms; a pin to a path ID open nowhere refused; three waiting when the client abandons path ID 1 Lost there, never sent, a plain one beside them crossing path ID 0; a pinned backlog on the yielding path growing its window and never marked application-limited; with path ID 1 dark, the one waiting pinned to it giving way once 31 plain ones sent behind it fill the ring, so no plain one meets Full; `test_quic_datagram.cpp`'s pinned cases (every refusal, a yielding slot writing only its own, the slot reused under a new path ID, a datagram grown too large dropped where it stands with a pinned one before it untouched, expiry and a rejected 0-RTT) and `crd-fuzz-net-quic-datagram`'s slots opened and stopped with pins against its model. Idle-path refresh (landed 2026-11-23): a `[multipath]` case where path ID 1, 60 ms slower each round trip and idle under a trickle, is refreshed once or twice in two seconds and, once it is 20 ms faster (less than the peer's 25 ms ACK delay), takes the trickle from its refreshes alone; with refreshes off, live, a stale slower estimate keeps the trickle on a path that is now 20 ms slower, and turned on again it moves back; nothing for a backup path; a server that only acknowledges and grants credit refreshes nothing; five idle seconds send no datagram from either end; an idle path gone dark found by its refresh's probe timeout and given no data, its timeout pending only with refreshes on; `QuicRtt`'s renewing samples; the connection fuzzer's 0xF4 setting the refresh to none, the shortest or a refused value; four source mutations (no backup exclusion, any ack-eliciting packet as the trigger, no renewal, one PING) each caught. PATH_ACK placement (landed 2026-11-23): a `[multipath]` case where path ID 1, 30 ms slower each way, carries a stream pinned to it: the client's estimate is 70 to 75 ms under the server's `LowestRtt` (50 out, 20 back) and 100 to 105 ms under `Turns`, the server sends nothing on path ID 1 under `LowestRtt` and its received ranges retire, and once the client marks path ID 0 backup the PATH_ACKs move once; the server's carrier stopping carrying toward the client or both ways under a 1 MiB flood, a trickle and datagrams pinned to path ID 1 (no credit frame to arm a timeout), found within 400 ms (250 ms for the trickles) with everything delivered meanwhile, then moving back once; two paths of one RTT under 6 ms jitter with 4 MiB each way, at most one move per end. The raw server and the dark-path cases keep each path's acknowledgements on itself (`Turns`), which their checks are about, and `WindowWatch` starts at the slot's next packet. Ten source mutations, each caught; the reclaimed-slot case passes 64 seeds over its lossy link. Landed 2026-11-23: the connection fuzzer opens and abandons path IDs (0xF2 `add_path()` on a client socket to either server address, 0xF0 `abandon_path()` by either end with each error code), each answer checked against the state, both limits, the paths still sending and the earlier abandonments, nothing refused moving a counter; no path ID opens in a slot of either end twice; each end's limit is its initial one plus the path IDs it closed, its peer's view never above it. The one-path checks read path ID 0's slots (preferred address, follow, ECN per slot, the server's credit per address over every slot), and a confirmed pair keeps the client's lowest path ID for them. It found a send held back moving the PATH_ACKs' carrier and counting it: `send()` now restores both. Landed 2026-11-23: the server's credit is checked per slot, each client datagram counted by the slot that reads it (its path ID's, recorded when sent; the leading slot for a long header or an ID the server no longer routes), on every send and at every step against each unproven 4-tuple's `credit()`; a slot crediting another's receives or spending another's credit fails the committed corpus, which the per-address sum missed. The follow check asks for a failed validation only once the server opened a packet of the kept path ID from the client's current address sent since the client's last NAT rebinding or move (an older one moves nothing; a path ID left dark, its storage full, speaks again only at its probe timeout). `DataWatch` now attributes a datagram by the slot whose number moved for it in the fixture's new `Filter::sent()`, which also sees datagrams a socket down loses (it had charged path ID 0's next datagram to path ID 1). Owed by the next slices: the routing's branches once paths open (a 1-RTT packet for a path ID with no slot dropped, a PATH_ACK of a closed path ID ignored while one never opened under the limit is PROTOCOL_VIOLATION, PATH_STATUS for several path IDs with entries freed as path IDs close), the per-slot 4-tuples' branches (a datagram whose ID names a path ID open in no slot, now dropped before the stateless reset check, which is where the server-side open hooks in; a coalesced packet of another slot dropped; PATH_RESPONSE matched in the receiving slot's table only; `send()`'s amplification credit and `on_validated`'s unblocking still the handshake slot's; a slot's `Tuples` outliving `close_path`, whose lost packets `settle` reads them for; section 3.1's previously validated 4-tuple found across the slots' tables), and the budget boards against msquic and quiche multipath where they ship it. The hostile path landed 2026-11-23: the fixture's per-socket loss, copies and jitter make path ID 1's link alone hostile; a `[multipath]` case NAT-rebinds its socket mid-stream (a port, then a new address) and the server follows in path ID 1's slot before validating there, validates there, keeps that path's congestion state only for the port, and leaves path ID 0's 4-tuple, table and estimate untouched while 192 KiB cross whole (a path's blackout landed 2026-11-22 with the Scheduling bullet's dark paths). Against picoquic 2026.11.08 (landed 2026-11-23, `picoquic_interop.py`'s multipath cases, v1 and v2, both roles): offered by both ends multipath is negotiated, a Cerid client's `add_path()` opens path ID 1 from its second socket, picoquic's server holds the second path, and the client's last stream, held back until then and pinned to path ID 1 before its first byte (`--pin-added`), stays pinned until acknowledged, so picoquic reads at least its 262,144 bytes there (273,941 to 331,926 in six runs; held but unpinned, 15,360 to 216,099, and the harness's mutant without the pin fails `pin_kept`, both 2026-11-23); offered by one end alone neither negotiates it and the Cerid client's `add_path()` answers no-multipath. Past the first path (landed 2026-11-23, both roles): a picoquic client opens path ID 1 from a second socket (`picoquic_probe_new_path_ex`) and gives its held last stream that path's affinity once picoquic reports it available, and Cerid's server acknowledges at least the whole stream there (picoquic's `delivered` on that path); in the status cases the client marks path ID 1 backup and the server records PATH_STATUS_BACKUP for it; in the abandon cases the client abandons path ID 1 once its pinned stream is acknowledged or every echo has ended, each end reads the other's PATH_ABANDON (section 3.4), a Cerid client's space for it closes and a picoquic client deletes it. Three engine mutants fail exactly their case: a peer status not stored, BACKUP sent as AVAILABLE, a PATH_ABANDON not answered. picoquic drops a status for a path ID with no path yet ([TP-15](../third-party-defects.md#tp-15)), so a Cerid client sets its status once the path is validated. picoquic's ECN counts are summed over its per-path spaces.

<a id="ack-frequency"></a>
## Acknowledgement frequency

**S79. ACK_FREQUENCY and IMMEDIATE_ACK** (NET-PATH; [quic_frame.hpp](../../engine/foundation/net/include/crd/net/quic_frame.hpp), [quic_transport_parameters.hpp](../../engine/foundation/net/include/crd/net/quic_transport_parameters.hpp), [quic_recovery.hpp](../../engine/foundation/net/include/crd/net/quic_recovery.hpp), [quic_connection.hpp](../../engine/foundation/net/include/crd/net/quic_connection.hpp), `quic.ack-frequency`; draft-ietf-quic-ack-frequency-14, read in full 2026-12-03, 45,428 bytes, SHA-256 `aed59e2a…7dc6`). A data sender tells its peer how often to acknowledge, so a fast transfer costs fewer ACK datagrams at both ends without the sender losing its loss and congestion signals.

- **Negotiation.** `min_ack_delay` (0xff04de1b, provisional in the IANA registry since 2023-10-27, checked 2026-12-03) is a unilateral offer: a side that sends it reads the two frames, whatever the peer sends. A connection sends it behind `QuicConnectionConfig::ack_frequency` (off by default, see Interop) at `kQuicMinAckDelayUs`, RFC 9002's 1 ms timer granularity, or its own max_ack_delay when that is shorter. Above max_ack_delay (microseconds against milliseconds, in either parameter order) it is TRANSPORT_PARAMETER_ERROR; writers refuse it too. It is never remembered for 0-RTT, and neither frame may ride a 0-RTT packet (section 3).
- **The frames.** ACK_FREQUENCY (0xaf: Sequence Number, Ack-Eliciting Threshold, Requested Max Ack Delay in microseconds, Reordering Threshold) and IMMEDIATE_ACK (0x1f) are ack-eliciting, congestion controlled and not probing, in 1-RTT packets alone (PROTOCOL_VIOLATION elsewhere). On a side that sent no min_ack_delay both are of no known type (FRAME_ENCODING_ERROR, RFC 9000 section 12.4). A Requested Max Ack Delay below this side's min_ack_delay or at 2^14 ms is PROTOCOL_VIOLATION, also in a frame whose Sequence Number is obsolete; a Sequence Number not above the largest processed changes nothing.
- **Receiving (`QuicAckRule`).** The newest frame sets every Application space's rule (each path ID's with multipath): an ACK is owed at once once more than Threshold ack-eliciting packets arrived since the last ACK frame, and otherwise within the requested delay. Reordering 1 keeps RFC 9000's immediate ACK for any packet out of order or after a gap, 0 hastens nothing, and above 1 section 6.2's test applies: the smallest missing packet above Largest Acked less the threshold lies the threshold or more below the largest ack-eliciting one, or the packet itself is at or below Largest Acked less the threshold. Numbers the tracker forgot (ranges an acknowledged ACK frame retired, or full storage dropped) are not missing. Past a threshold of 1 only the first CE mark of a run hastens the ACK (section 6.3). Once a peer asked, an ack-eliciting packet more than a smoothed RTT after the last ACK frame is acknowledged at once (section 6.1). An IMMEDIATE_ACK makes its packet's owed ACK due as it is recorded (section 5). The defaults are exactly RFC 9000's rule, so a peer that never asks sees no change.
- **Asking (`quic_ack_request`, `QuicConnection::write_ack_asks`).** To a peer that sent min_ack_delay, with `ack_frequency` on, this side asks from its tightest sending path: one ACK for a quarter of the congestion window in full-sized packets and for no more than the window holds queued past the path (`quic_queued_packets`: the window's share of the smoothed RTT above min_rtt, taken across sending paths at its least), as a power of two from 2 to `kQuicAckRequestPackets` (32), so a wavering window changes nothing; a packet an ACK holds back is one the path does not get unless the queue covers it, so a window the path drains at once keeps RFC 9000's ACK every second packet; a quarter of the smoothed RTT (section 8.1: never min_rtt), at least the peer's min_ack_delay and at most 25 ms; and the loss detection's adaptive packet threshold as the Reordering Threshold (section 9). A new frame goes only for a relevant change (another threshold, or a delay outside half to twice the one sent), at most once a smoothed RTT, at once when the newest frame is lost (with a new Sequence Number) or a migration is confirmed (8.4). Neither frame draws a packet of its own: they ride a 1-RTT packet that carries data or is a probe. Until the newest frame is acknowledged, the probe timeout, the RTT samples' delay cap, persistent congestion and a new path's validation take the largest delay asked above the newest acknowledged one (section 7). Once it asked, IMMEDIATE_ACK replaces a probe's PING (7) and a PMTU probe's (8.3), and goes in the first eliciting packet sent with nothing in flight or after a move to another path (8.1.1, 8.4) and in the last packet of data when nothing more is buffered and it fits (8.1.1: "no further data is buffered to be sent"; data the peer's credit holds is buffered, and an acknowledgement frees none of it, `QuicStreamSet::has_unsent`). A writer its send buffer holds (`QuicStreamSet::writer_waiting`, counted so that the common answer is constant time) is not idle: like a sender its window holds (8.1) it resumes on the ACKs its flight draws, so its last packet asks only when no more than the threshold's packets are in flight on that path or the last repair (stream data sent again, whose ACK frees the buffer's front) went fewer than the threshold's packets before; the threshold is the largest the peer may hold, the newest acknowledged frame's or any newer one's (section 7, `QuicConnection::peer_ack_threshold`), as the probe timeout's delay is, since a lowered one is not in force until it arrives (`QuicConnection::clocked_by_acks`; 2026-12-05: 1,952 IMMEDIATE_ACKs to 1 with a 32 KiB buffer at 10 Mbit/s, goodput 0.5% up; without the repair clause a lossy 128 KiB row fell 0.8% under asking at every end, read with the held starved-peer window).
- **Proof.** `test_quic_frame.cpp`: both frames byte for byte, every truncation and bound, the round trip, placement and properties. `test_quic_transport_parameters.cpp`: the eight-byte identifier byte for byte, every bound in both orders, the refusals and the writer's. `test_quic_recovery.cpp` `[ack-frequency]`: the threshold and delay, the draft's tables 1 and 2 to the packet, the late-packet condition, forgotten numbers, CE runs, the idle rule, IMMEDIATE_ACK and the recovery's rule for every space. `test_quic_connection.cpp`: the parameter sent, the rule and sequence handling over a real server, every error and the unnegotiated side. `test_quic_recovery.cpp`: `quic_ack_request` and `quic_ack_request_changed` at every bound. `test_quic_congestion.cpp` `[ack-frequency]`: a SCReAM and a GCC sender that ask nothing and keep the server's RFC 9000 rule, a CUBIC sender swapped live to either asking for it again (and in `[handover]` the SCReAM and GCC runs equal asking or not); two connections over a 20 Mbit/s, 50 ms bottleneck, asking and not, with and without losing the datagram that carried the first ask: the probe timeout never assumes less delay than the server takes (checked at every client datagram), it takes the newest delay alone once acknowledged, a lost ask goes again with the next Sequence Number, a fourth of the ACKs or fewer, and nothing asked of or by a side without the parameter. A 64 KiB window: the last data buffered asks, the credit's end with data held does not. Fuzzing: `fuzz_quic_codec` (seeds and the placement oracle), `fuzz_quic_recovery` (rules and IMMEDIATE_ACK against the deadline oracle) and `fuzz_quic_connection` (seed `frames-ack-frequency`; a script opening with 0xEE runs both ends asking each other, seed `script-ack-frequency`).
- **Interop.** msquic 2.6.4 and picoquic 2026.11.08 send and read these codepoints; ngtcp2 1.26.0 implements none (their trees searched 2026-12-03). An msquic client sending bulk asks a Cerid server for its send batch plus one (45 to 47 packets an ACK on the loopback), which msquic_interop.py asserts. picoquic asks for a quarter of its window and of its RTT (a threshold of 16 to 32, 1 to 7.7 ms); its frames.c computes its own ACK gap only while the extension is not negotiated, so once negotiated picoquic acknowledges every second packet, within 1 ms, until it is asked (its quicctx.c; counted 2026-12-03 on the 4 MiB L4S relay rows: 6,021 to 6,126 ACK frames toward a Cerid client that does not ask, 1,065 to 1,944 without the parameter, 1,169 to 1,310 asked). On picoquic_interop.py's 4 MiB L4S relay rows (Cerid's Prague client, picoquic's Prague server, a 1 ms step or a 0.5 to 2.5 ms ramp) Cerid's client then took the step for a classic AQM in 4 of 6 runs with its frames obeyed and in 4 of 6 with them read and not obeyed, its own mean queue up to 2.0 ms where without the parameter it stayed under 0.5 ms in 5 of 6 runs and none failed; counted again on 2026-12-03, 3 of 9 failed unasked, 0 of 9 without the parameter. Asking, Cerid's client passes 9 of 9 (picoquic then acknowledges 1,167 to 1,310 times a run), and every one of picoquic_interop.py's 50 cases passes with the option on (`--ack-frequency`, which asserts a Cerid client asks) and off; msquic 10 of 10 (a Cerid client sending bulk asks msquic, now asserted) and ngtcp2 180 of 180. The default stays off. Asking for a quarter window alone cost a window below its path: after an early loss at 20 Mbit/s and 50 ms CUBIC's window stays below the path's 125 KB, each packet held it until the ACK of its group of eight (a byte's round trip 58.8 against 54.6 ms) and that transfer moved 7.4% less (1.35 against 1.46 MB/s; held to groups of 2 it moved 1.462). The queued bound (2026-12-05) brings it to 1.463 against 1.459 MB/s with 18% fewer ACKs, and at 100 Mbit/s with 4 ms and 10 Mbit/s with 200 ms within 1%, where a full buffer still takes a fourth of the ACKs or fewer (a sixth at 50 ms). A real-time controller's path (SCReAM v2, GCC: `congestion_real_time`) wants the peer's own RFC 9000 rule (`peer_ack_rule`: an ACK every second packet, at once on reordering, within its max_ack_delay), so a SCReAM or GCC sender asks nothing and one swapped live to it asks for that rule again: both read the queue from each acknowledgement's timing, and with both ends asking over a LEO handover SCReAM kept 1,210 to 1,521 of about 5,975 ACKs (its blind arms overflowing 41 to 59 datagrams where 22 to 24) while a GCC run took 23.4 s where 15.3, 17.0 with only the quarter-RTT delay asked and 19.0 with only the reordering threshold (2026-12-05); its runs are now bit-identical asking or not. With both ends asking, every other connection case passes but two: Prague's L4S step queues 4,168 bytes against 4,000 on one of its four trajectories, and the 15 s LEO case's blind arms count fewer datagrams taken than its oracle assumes (52 to 78 against 80, the server's ACKs among them); those hold the default. The window controllers' grid acknowledges every packet at once; its arm with the option is the grid with the return link acknowledging at the asked group size (`Flow::set_return_link`'s `ack_every`).

<a id="stun"></a>
## Reachability

**S80. STUN** (NET-REACH; threats T13 and T17; [stun.hpp](../../engine/foundation/net/include/crd/net/stun.hpp), `reach.stun`; RFC 8489 and its vectors RFC 5769, read in full 2026-12-07; codepoints checked that day against IANA's STUN registries). The messages ICE's checks, TURN's allocations and a public server's reflexive address ride on: sans I/O and allocation-free, read in place and written into caller storage.

- **Reading.** A message is checked whole before any attribute is read: the top two bits, the cookie, a length that is the datagram's and a multiple of 4, every attribute inside it, integrity attributes of their lengths (20; 16 to 32 in fours), FINGERPRINT last and equal to the CRC-32 (crd-containers' `crc32`) of what precedes it xor 0x5354554E. Section 9's rule is the reader's: the processed attributes end at the first integrity attribute; after MESSAGE-INTEGRITY only MESSAGE-INTEGRITY-SHA256 and FINGERPRINT count, after a lone MESSAGE-INTEGRITY-SHA256 only FINGERPRINT. Unknown comprehension-required attributes are those neither RFC 8489 nor the usage defines (an RFC 8489 attribute a usage does not expect is ignored, section 6.3), each listed once in linear time.
- **Integrity.** MESSAGE-INTEGRITY (HMAC-SHA-1) and MESSAGE-INTEGRITY-SHA256 over the message with its header length rewritten to end at the attribute, computed over two parts (the rewritten header and the rest) so a received message is never copied, and compared in constant time; a MESSAGE-INTEGRITY-SHA256 shorter than 32 bytes verifies only where the usage allows truncation (section 14.6; `StunServerConfig::min_sha256`). Typed values: addresses (XOR against the cookie and transaction ID), ERROR-CODE (classes 3 to 6, reserved bits ignored), text (well-formed UTF-8, 763 bytes read), UNKNOWN-ATTRIBUTES, PASSWORD-ALGORITHMS and the nonce cookie's 24 security feature bits (base64 from crd-core).
- **Writing.** Zero padding, a USERNAME under 509 bytes and other text under 128 characters, error codes 300 to 699, integrity and FINGERPRINT only through their own calls and only in their order; any refusal leaves the writer failed and its bytes empty.
- **Keys.** Short-term: the password. Long-term: MD5 or SHA-256 of `username:realm:password` (section 9.2.2, quotes and trailing NULs removed), and USERHASH. Fresh transaction IDs come from the provider's CSPRNG.
- **Transactions.** `StunTransaction` keeps section 6.2.1's schedule (RTO doubling, Rc = 7 sends, the last wait Rm = 16 first RTOs: 0, 0.5, 1.5, 3.5, 7.5, 15.5, 31.5 s and the end at 39.5 s), Ti on a reliable transport, Karn's rule, and ends IntegrityViolated rather than TimedOut when every response was discarded for its integrity (sections 9.1.4 and 9.2.5). `StunRto` keeps a server's RFC 6298 estimate through `QuicRtt`, forgotten ten minutes after the last transaction to the server (a sample, or `on_transaction` for one without).
- **The client** (`StunClient`, one per server IP address and port, section 9.1.5; `StunAttempt` per request across its transactions). `seal` ends a request: under short-term credentials USERNAME and the integrity the server is known to answer (both until a response teaches one, or the usage's external indication); under long-term credentials nothing on the first request (section 9.2.3.1), then USERNAME or USERHASH (the nonce cookie's anonymity bit), REALM and NONCE copied, PASSWORD-ALGORITHMS echoed byte for byte with PASSWORD-ALGORITHM (the first of the server's list the client supports), and MESSAGE-INTEGRITY-SHA256 alone once a list was seen. `on_response` judges in section 6.3's order: FINGERPRINT where the usage requires it, else not STUN (ignored); a long-term 401 or 438 before integrity (unknown attributes, the bid-down check, the retry rules: a 401 retries only with a new realm, a 438 only with a new nonce); a long-term 400 without integrity as never received (the transaction may time out); integrity with the algorithm match (one algorithm sent, the same back) under the key the request was sealed with (the key before the last change is kept); then unknown comprehension-required attributes and section 6.3.4's classes (5xx resent at most four times across transactions, 3xx, 4xx and 6xx fail with their code for the usage).
- **The Binding server** (`stun_answer_binding`) is stateless (Binding is idempotent, section 6.3.1): basic checks and FINGERPRINT where required, then section 9.1.3's short-term checks in order (400, 401), then 420 with UNKNOWN-ATTRIBUTES; a success carries XOR-MAPPED-ADDRESS, SOFTWARE, the integrity the request used (SHA-256 when it carried both) and FINGERPRINT. Anything not a Binding request is answered with nothing.
- **Decisions.**
  1. Sans I/O: transactions and the server take times and bytes. ICE and TURN, the next slices, drive them from the I/O loop on the socket QUIC uses.
  2. SHA-1 and MD5 are wire-dictated, never chosen: `crypto::legacy_hmac_sha1` and `crypto::legacy_md5` in crd-crypto, which owns every primitive (D2). A usage prefers MESSAGE-INTEGRITY-SHA256 and the SHA-256 password algorithm wherever the peer offers them; they are outside the policy generation, which governs the algorithms Cerid's own protocols negotiate.
  3. A socket that carries STUN or TURN beside QUIC sends no grease_quic_bit (RFC 9443 section 3: such endpoints MUST NOT), and demultiplexes by the first byte (0 to 3 STUN, 64 to 79 TURN channel data from a responding TURN server, else QUIC). Both land with ICE, which shares the socket.
  4. OpaqueString (RFC 8265) is the identity on printable ASCII, so text a key is made of is accepted there and anything else refused as Unprepared. PRECIS with NFC, its tables generated from the Unicode Character Database Python carries as crd-core's `text_fold` is, is a NET-REACH item.
  5. A username is taken as USERNAME carries it (prepared by its owner, checked as UTF-8): RFC 8489's key formula applies OpaqueString to realm and password only.
  6. The first RTO, 500 ms, is also the default floor of a measured one: RFC 8489 lifts RFC 6298's one-second minimum but asks at least 500 ms initially; a usage sets its own (ICE paces checks by Ta).
  7. RFC 8489 appendix B.1's MESSAGE-INTEGRITY-SHA256 was computed over a header stating 156 bytes while its printed attributes come to 136, so the printed message cannot verify; its USERHASH is proven, and SHA-256 integrity by round trips.
  8. RFC 8489 bounds no challenge retries; a request takes at most four 401 and 438 retries (`StunAttempt::kMaxChallenges`) against a server that never stops challenging. A challenge that arrives after newer credentials were learnt is retried with them, not learnt.
  9. Two kinds of discard: a response that fails integrity, carries another algorithm than the single one sent (section 9.1.4), or bears the bid-down sign (a nonce cookie promising PASSWORD-ALGORITHMS that are absent, which section 9.2.5 has the client ignore) is an integrity discard, ending IntegrityViolated (at once on a reliable transport); a long-term 400 without integrity is as if never received, ending TimedOut. The algorithm match is section 9.1.4's; Cerid applies it to long-term responses too (section 9.2.5 has no such sentence, and 9.2.4 has the server answer with the one it verified), and a response carrying both attributes to a single-algorithm request is discarded; the coturn and libjuice interop checks both.
- **Proof.** `test_stun.cpp` `[stun]` (16 cases: RFC 5769's four messages read and verified, the long-term one written byte for byte, B.1's USERHASH, every cut and flipped bit of the reader, the writer's forms and order, keys and refusals, the transaction's schedule and outcomes, the server's answers and refusals, a Binding transaction over loopback sockets, and the client's four: short-term integrity, the algorithm match and both discards against the Binding server and scripted responses; the error classes; the long-term challenge with USERHASH, the echoed list and SHA-256, 438, the refused and moved realm and the challenge cap; the challenges never retried and an RFC 5389 server; long challenge text echoed whole and seal's refusals), `test_provider.cpp` (HMAC-SHA-1 against Wycheproof's 170 cases and RFC 2202, gathered parts, MD5 against RFC 1321), `test_base64.cpp`, and `crd-fuzz-net-stun` (600 s of libFuzzer, 28.2 million executions, no finding; with the client oracle, 23.4 million more, no finding).

<a id="ice"></a>**S81. ICE** (NET-REACH; threats T13 and T17; [ice.hpp](../../engine/foundation/net/include/crd/net/ice.hpp), `reach.ice`, `reach.ice-consent`; read 2026-12-07 from rfc-editor.org for what this slice implements: RFC 8445 sections 5.1.1.3 to 5.1.3, 6 to 12, 14 and 19.5.1, Trickle ICE RFC 8838 sections 7 to 15, consent freshness RFC 7675 section 5 and the multiplexing scheme RFC 9443 section 3; codepoints checked that day against IANA's STUN registries). The agent that finds a path between two hosts behind NATs and keeps the peer's consent on it: sans I/O and allocation-free like S80, one session per `IceAgent`, every table fixed in size (32 local and 32 remote candidates, 100 pairs).

- **Candidates.** Section 5.1.2.1's priority with the recommended type preferences (host 126, peer reflexive 110, server reflexive 100, relayed 0); a local preference unique per type, so every priority is (`add_local` refuses a repeat). Foundations by type, base IP address and, for reflexive and relayed candidates, the server's IP address (section 5.1.1.3). A candidate whose address and base another has is redundant whatever its priority (RFC 8838 section 9). A server-reflexive candidate needs its base among the host candidates; a concealed base (a private host address kept from the peer) is sent from and answered on but never signalled or paired itself. Remote candidates of component 1 with a priority of 1 to 2^31 - 1 and a foundation of 1 to 32 ice-chars; a trickled candidate at a learnt peer-reflexive one's address takes its place and its pairs' priority (RFC 8838 section 11, 4.A); nothing after end-of-candidates.
- **Pairs.** One family; an IPv6 link-local address only with another (section 6.1.2.2). A server-reflexive candidate pairs through its base and is pruned against that base's pair, which takes the better priority only while Waiting or Frozen (RFC 8838 items 4 and 5): one pair per base and remote candidate. A new pair is Waiting when it heads its foundation or a pair of its foundation succeeded, else Frozen (RFC 8838 section 12, which a static set reduces to section 6.1.2.6). Priorities follow the role (section 6.1.2.3) and are computed, never stored, so a role switch reorders everything at once. The pair limit and the 32-entry remote table bound the checks a forged candidate list can aim at a third party (section 19.5.1); a pair is checked again only when an authenticated request triggers it.
- **Checks.** One per Ta (50 ms): the triggered-check queue first in first out, else the best Waiting pair, unfreezing per section 6.1.4.2 step 2 when none waits. A check is a Binding request from the pair's base: PRIORITY (the base's with the peer-reflexive type preference), ICE-CONTROLLING or ICE-CONTROLLED with the tiebreaker, USE-CANDIDATE when nominating, then `StunClient` seals USERNAME `RFRAG:LFRAG`, MESSAGE-INTEGRITY under the peer's password and FINGERPRINT, and judges the answer (S80). Retransmissions keep S80's schedule with section 14.3's RTO; a 5xx is resent in a new transaction, which Ta paces (S83 decision 2).
- **Answers.** Integrity first (a forged answer, a forged 487, is discarded and the check goes on), then section 7.2.5.2.1's symmetry (from where the check went, to its base) and XOR-MAPPED-ADDRESS, else the pair fails. A mapped address no local candidate has becomes a peer-reflexive candidate on the pair's base with the check's PRIORITY; the valid pair is that candidate with the remote one (the checked pair itself, another pair of the checklist, or a new valid entry); both succeed and the Frozen pairs of the foundation wait (section 7.2.5.3). An authenticated 487 takes the role the check did not claim, draws a new tiebreaker and queues the pair again (section 7.2.5.1); any other failure fails the pair; a failed nominating check, or a controlled agent's check triggered by a nomination, removes its valid pair and fails the checklist (section 7.2.5.3.4).
- **Requests.** `stun_judge_binding` (S80: short-term credentials whose username is this agent's fragment, a colon and more; FINGERPRINT required; PRIORITY and USE-CANDIDATE understood), then PRIORITY and exactly one role attribute (else 400) and section 7.3.1.1's role conflict (487 answered with the request's integrity, or the agent switches); `stun_write_binding_answer` answers from the base it arrived on, before the peer's credentials are known if need be (section 7.3). A request of this session (the peer's fragment, or any before it is known) then teaches a peer-reflexive remote candidate (foundation `~n`, never an ice-char), finds or inserts its pair and queues a triggered check; one in flight on that pair is cancelled (`StunTransaction::cancel`: no more retransmissions, its answer still taken until its schedule ends). USE-CANDIDATE from the controlling peer nominates the pair's valid pair when it succeeded, or the triggered check's.
- **Conclusion.** The controlling agent nominates the best valid pair (decision 6) by queueing the check that produced it with USE-CANDIDATE. The first nominated valid pair completes the agent: the highest-priority nominated pair is selected (an RFC 5245 peer's further nominations re-select by priority, section 8.1.1), the pairs not succeeded leave the checklist and their checks are cancelled (section 8.1.2), and three seconds later only the selected base still answers (section 8.3.1). The agent fails (`IceFailure::NoPath`) when every pair ended, none is valid and both sides' candidates are all in (section 7.2.5.4 with RFC 8838 section 8's two conditions).
- **Consent** (RFC 7675). From completion, a Binding request on the selected pair every 0.8 to 1.2 consent intervals (5 s, never under 4 s), each sent once with a new transaction ID and its answer taken until the expiry; consent lapses 30 s after the last authenticated answer from the selected remote address to its base (`IceFailure::ConsentExpired`; a later answer restores nothing) and an authenticated 403 revokes it at once (`ConsentRevoked`). `consent()` says whether data may go on a pair now: a valid pair answered within the expiry before a pair is selected, only the selected one after (section 12.1), never once the agent failed.
- **Entropy.** Credentials (an 8-character fragment and a 24-character password of ice-chars, 48 and 144 bits), the tiebreaker, transaction IDs and consent's draw come from the CSPRNG, or from a SipHash PRF over a counter under `IceConfig::entropy_seed` for a deterministic run (tests, the fuzz target, NET-SIM), as QUIC's `entropy_seed`.
- **The shared socket** (`ice_demultiplex`, RFC 9443 section 3): 0 to 3 STUN; 64 to 79 TURN channel data from a TURN server this socket allocated on, else QUIC; 80 to 127 and 192 to 255 QUIC; anything else (DTLS, RTP, ZRTP) never rides a Cerid shared socket and is dropped. Such a socket sends no grease_quic_bit (decision S80.3).
- **Decisions.**
  1. One data stream of one component: Cerid carries every flow of a session over one QUIC connection on one 5-tuple (as WebRTC's BUNDLE with rtcp-mux), so the checklist set is one checklist of component 1, and a peer's candidates of other components are left out, which section 6.1.2.2's reduction to the components both sides offer makes exact. Forking is not a Cerid signalling case: a request naming another remote fragment is answered and changes nothing.
  2. Checks carry MESSAGE-INTEGRITY alone: section 7.3 names it, RFC 8489 section 9.1.2 lets a usage's external indication choose, and every deployed agent answers it; HMAC-SHA-1 is not weakened by SHA-1's collisions. SHA-256 integrity waits for an ICE usage that signals it.
  3. Section 14.2's 5 ms floor across all agents of a process belongs to the host that drives several agents on its sockets: S83's `IceFloor`, joined to each agent's pacer (one per host; across the hosts of a process, S83 decision 5).
  4. One `StunClient` per agent: section 9.1.5's per-server learning is the integrity a server answers with, which decision 2 fixes, so one client per remote credential set is exact (`StunClient::reset` targets it once the peer's credentials arrive).
  5. RTO = MAX(500 ms, Ta x (Waiting + In-Progress)): section 14.3's printed formula multiplies again by N, the total of checks, which would put a check's first retransmission N times later still; section 14.1's aim (each check's first packet before any retransmission) holds without it, and the section allows another mechanism above 500 ms.
  6. Nomination (section 8.1.1 leaves the criterion to the agent): the best valid pair once no pair of higher priority is Frozen, Waiting or In Progress, or 500 ms (one first RTO, `IceTimers::nomination_wait_ns`) after the first valid pair, so a better check whose first packet was lost gets its retransmission's chance.
  7. Room under the pair limit is never taken from a pair In Progress, Succeeded or queued (RFC 8838 items 5 and 6 keep checks in flight and results); a newcomer below every other pair is dropped.
  8. Consent runs on the selected pair for the session's life and its requests are section 11's keepalives (one at least every 6 s, within Tr = 15 s); Binding indications received are taken silently. At most eight consent requests are outstanding (30 s of 4 s periods).
  9. ICMP errors are not processed (section 7.2.5.2.2's MAY): they are unauthenticated, and the check's own timeout decides.
- **Proof.** `test_ice.cpp` `[ice]`: the formulas against RFC 8838's 2130706431 and the demultiplexing table byte by byte; credentials, candidate forms, foundations, pairing, pruning and the link-local rule; the pair limit; two public hosts completing on one path and checks Ta apart; every pair of the four NAT classes (full cone, address restricted, port restricted, symmetric) completing, the symmetric side learning its mapping as peer reflexive, or failing NoPath exactly where no path exists without a relay; role conflicts from both roles; 32 seeds of 10% loss, 10% duplication and 40 ms of reordering jitter; trickled credentials and candidates after the peer's checks, and end-of-candidates governing failure; forged, misrouted and conflicting answers; requests judged for credentials, PRIORITY, roles and nominations; consent kept for two minutes at 4 to 6 s, lapsing within 30 s and revoked by 403; a failed nomination; the release rule and repeated nominations; freezing and thawing by foundation; a triggered check cancelling one in flight; the RTO's growth; a lite peer, another session's fragment, 5xx resends and their cap, a Failed pair giving its room, a full local table; completion's cancelled checks failing nothing; a concealed host; reproducible transcripts. `test_stun.cpp` adds the judge-then-write split, cancellation and the 487 and 403 paths. `crd-fuzz-net-ice`: two agents over a wire the input delivers, drops and duplicates, with forged datagrams, signed checks and answers (600 s of libFuzzer, 455,492 executions, no finding).

<a id="ice-gathering"></a>**S82. ICE gathering** (NET-REACH; threats T13 and T17; [host_addresses.hpp](../../engine/foundation/net/include/crd/net/host_addresses.hpp), [ice_gather.hpp](../../engine/foundation/net/include/crd/net/ice_gather.hpp), `reach.ice`, `reach.ice-multihomed`; read 2026-12-07 from rfc-editor.org: RFC 8445 sections 5.1.1, 5.1.2.2 and 14.3, RFC 8421 whole, RFC 7721 for the privacy rule, RFC 5389 section 12). What S81's agent pairs: host candidates from the host's own addresses, server-reflexive ones from STUN servers and QUIC address discovery, kept alive until completion. Sans I/O and allocation-free like S80 and S81; the host's interfaces are read by one function, the only reader of them (D1).

- **The host's addresses** (`host_addresses`). Every unicast address of every interface that is up, with its interface index, on-link prefix, kind (wired, wireless, cellular, tunnel, virtual, loopback, unknown) and IPv6 flags (temporary, stable privacy, deprecated, unusable). Windows: `GetAdaptersAddresses` (a `SuffixOrigin` of random is a temporary address and of DHCP a stable private one, the DAD state gives deprecated and unusable, `IfType` and `GetIfEntry2`'s hardware flag the kind). Linux and Android: `getifaddrs`, the IPv6 flags (`IFA_F_TEMPORARY`, `IFA_F_STABLE_PRIVACY` and the DAD states) from an unbound netlink `RTM_GETADDR` dump (allowed to Android apps, unlike `RTM_GETLINK`), the kind from sysfs (ARPHRD type, a wireless or WWAN device, hardware under it; Unknown where sysfs is closed). Apple: `getifaddrs`, the flags from `SIOCGIFAFLAG_IN6` (`IN6_IFF_SECURED` a stable private address), the kind from the link entry's type and its media (Wi-Fi is Ethernet-typed with IEEE 802.11 media), a link-local address's embedded scope moved to its scope.
- **Host candidates** (`ice_host_candidates`). Section 5.1.1.1's exclusions: loopback, deprecated, tentative and duplicate addresses, multicast, IPv6 site-local and IPv4-compatible ones, and IPv4-mapped ones unless the application is IPv6-only. RFC 7721's rule: an address that prevents location tracking (temporary, or a stable private one the host reports: RFC 7217, secured, DHCPv6) removes every other global address of its interface and prefix and every IPv6 link-local address. Order (decision 1): interface kind (wired, wireless, unknown, virtual, tunnel, cellular), then IPv6 first with IPv4 intermingled after RFC 8421's head start Hi = (N_4 + N_6) / N_4 (an IPv4 address once Hi x (IPv4 placed + 1) IPv6 ones are placed), then temporary addresses first (RFC 6724 rule 7) and link-local last. Local preferences 65535 down in steps of 256, unique as section 5.1.2.1 requires; at most 32 (the agent's table).
- **Server-reflexive candidates** (`IceGatherer`). Each host candidate, bound to its own socket (UDP sockets bind one address; the I/O slice owns them), sends an unauthenticated, attribute-free Binding request (RFC 5389 section 12.1's form, which a classic server answers) to each configured STUN server of its family, one new transaction per Ta through the `IcePacer` it shares with the session's agent (decision 2), retransmitted on RTO = MAX(500 ms, Ta x bindings, the server's own estimate). An answer counts only from the server the request went to on the base it left; XOR-MAPPED-ADDRESS, or a classic server's MAPPED-ADDRESS with RFC 3489's four reserved comprehension-required attributes ignored; ALTERNATE-SERVER is a failure, never followed; a 5xx is a new transaction paced by Ta, at most four. A mapped address equal to the base is no candidate (no NAT) and ends the binding. QUIC address discovery's reports (S77) become candidates the same way, the reporting peer as their server.
- **Keepalives** (section 5.1.1.4). Each answered binding is refreshed 15 s after its last answer, under the 30 s a NAT may keep an idle UDP mapping; a refresh that reports another address is a new candidate (the NAT rebound); a binding never answered is given up; `stop()` at completion ends them all (consent keeps the selected path). `done()` holds once every binding's first transaction ended, when the agent's end of candidates may go.
- **Decisions.**
  1. Interface kind before family: RFC 8421 section 3 puts unreliable interfaces last without intermingling, and cost (cellular) and reach (a hypervisor's host adapter, a VPN) are what the application knows without metrics; with no kind known every interface ranks alike, as section 3 asks.
  2. One Ta budget per session: gathering and checks run together under trickle, and section 14.2 counts both as new transactions, so `IceGatherer` and `IceAgent` spend one `IcePacer`, each at its own Ta; section 14.2's 5 ms floor across sessions stays the host's (S81 decision 3).
  3. A base's server-reflexive local preferences are its own minus 1 + server + 8 x mapping (8 server slots, 31 mappings per base and server): unique among server-reflexive candidates while following the host order, as RFC 8421's example ranks them. A 32nd mapping of one base and server is not reported.
  4. An address prevents location tracking only when the host says so (temporary, RFC 7217 stable privacy, secured, DHCPv6): RFC 7721's table 1 finds IEEE-identifier, static and constant opaque identifiers (Windows' long-standing random one, section 4.3) all allow it, and no address's bits tell a constant identifier from a stable private one. Windows' `IpSuffixOriginRandom` as its temporary address is from Microsoft's documentation, not yet seen on a host with global IPv6.
- **Route netlink** (`netlink_addresses`, rtnetlink(7); 2026-12-07). The one reader of Linux's address messages: the RTM_GETADDR dump `host_addresses` reads the IPv6 flags from (the host watch, S84, reads no notice's contents: each of the kernel's RTM_NEWADDR, RTM_DELADDR and link notices is a hint that the addresses are read again through this dump). Portable (the layouts are fixed, every field copied out at its offset, so no alignment is assumed), checked against the kernel's headers on Linux: only the walked sequence's messages, IFA_LOCAL before IFA_ADDRESS and IFA_FLAGS' 32 bits before ifaddrmsg's 8; a malformed message, an error, an overrun or an address message shorter than its ifaddrmsg fails the dump (every address then reads as preferred), and a dump the kernel marks interrupted (NLM_F_DUMP_INTR) is read again on a fresh socket, at most three times.
- **Proof.** `test_ice_gather.cpp` `[netlink]`: crafted datagrams at any alignment, a dump over two datagrams with skipped sequences, types and a no-op, point-to-point and nested-bit attributes, notifications at sequence 0, wrong sizes and families left out, a full table, and every malformed, error, overrun and interrupted case; `crd-fuzz-net-netlink`. `test_ice_gather.cpp` `[ice-gather]`: every exclusion; both halves of the privacy rule, reported and unreported stable addresses and the prefix; RFC 8421's two-and-six example, one family alone, one of each, three to one; kinds and temporary order; the 32-entry cap; the host's own addresses (loopback present and flagged, none chosen, every chosen one binds a socket); Ta pacing across bases and servers; no NAT; lost requests and the RTO's growth; a silent server; a classic server; ALTERNATE-SERVER; 5xx resends and their cap; answers from elsewhere or to another base; keepalives across a NAT that forgets after 30 s and a rebinding; the cap of 31 mappings per base and server; a symmetric NAT; QUIC reports; `add_base`'s refusals; a real loopback Binding. `test_ice.cpp`: all 16 NAT class pairs again with gathered and trickled candidates, gathering and checks sharing one Ta, and a server-reflexive path that survives a minute's wait only through keepalives. `crd-fuzz-net-ice-gather`.

<a id="ice-host"></a>**S83. ICE on the host's sockets** (NET-REACH; threats T13 and T17; [ice_host.hpp](../../engine/foundation/net/include/crd/net/ice_host.hpp), [io_loop.hpp](../../engine/foundation/net/include/crd/net/io_loop.hpp), `reach.ice`; read 2026-12-07 from rfc-editor.org: RFC 8445 sections 5.1.1.1 and 14.2 with appendix B.1, RFC 9443 section 3). What runs S81's agents and S82's gatherers on real sockets, beside the QUIC connection that then takes the path they found: one I/O loop, one socket set, no second receive path.

- **Sockets** (`ice_open_sockets`). A UDP socket sends from the one address it binds, so each host candidate gets its own socket (port 0, the candidate taking the socket's address and port as address and base), best first in `ice_host_candidates`' order, up to the set's `kMaxSetSockets`; a candidate whose address no longer binds is left out.
- **Sharing** (`IoLoopConfig::multiplexed`, `MultiplexHandler`). On a shared socket every datagram is classed by its first byte before any admission stage reads it: STUN (0 to 3) whole to the loop's `MultiplexHandler`, QUIC (64 to 127, 192 to 255) on to the ingress as before, anything else (ZRTP and DTLS 4 to 63, RTP 128 to 191, a cleared QUIC bit) dropped and counted (`IoLoopCounters::foreign`), and STUN cut short dropped and counted apart (`stun_cut`, 2026-12-13); 64 to 79 is TURN channel data only from a TURN server the socket allocated on, which the TURN slice names, so until then it is QUIC's; a coalesced train is split first. So a STUN datagram never draws a stateless reset or a Version Negotiation. The loop refuses a shared socket whose ingress handler greases the QUIC bit (`IngressHandler::greases_quic_bit`, which `QuicClient` and `QuicServer` read from their connection configuration): decision S80.3 is enforced, not documented. The loop's turn returns the earlier of both handlers' timers.
- **Routing** (`IceHost::on_stun`). A Binding request goes to the session whose fragment is the whole first part of its USERNAME (`RFRAG:LFRAG`, section 7.2.2; never a prefix); a response to the session whose gatherer sent its request, else whose agent awaits it (`IceAgent::awaits`: a check or consent transaction still taking answers); a Binding indication (a peer's keepalive, section 11) is taken silently. Anything else, a request naming no session included, is counted (`unmatched`) and never answered: an unauthenticated source draws no bytes and learns nothing (T13).
- **Sending.** Each turn the host polls its sessions that are due or changed since their last poll (each agent's and gatherer's `revision()` moves with every call that may change what it sends or when, the application's trickled candidates included; until it does, the `deadline_ns()` read after its last poll holds, and a change an event's handler makes after that poll has it polled at the next turn, which the host asks for at once), gatherer then agent, into a `SendQueue` of its own over the set (`kIceHostDatagram`, 1232-byte slots: IPv6's minimum MTU less its headers), each datagram by the socket whose address is its base. A datagram for a socket the queue holds back is dropped and counted as the path would drop it: its transaction retransmits, and no other base waits. What the host cannot take yet (Busy) is offered again within 1 ms.
- **Pacing.** One `IceFloor` per host, joined to each session's `IcePacer` when the session is added. Every new transaction of every session spends it: checks, gathering requests and 5xx resends wait for the later of their session's Ta and the floor and spend both (`IcePacer::at`, `due`, `spend`); consent's requests, paced by their own period, wait for the floor alone and spend it (`floor_at`, `spend_floor`). `poll()` and `deadline_ns()` read the same times, so a waiting loop never spins. The turn starts after the session that last spent the floor, so the floor is taken in turn.
- **Events.** `on_candidate` for each host candidate `add()` took and each server-reflexive one gathered (through STUN or `observed_address`, S77's reports), `on_gathered` once per session, `on_state` for each change; completion and failure stop the session's gatherer (section 5.1.1.4: consent keeps the selected path alive).
- **QUIC on the selected pair.** `IceHost::socket_of(base)` names the selected base's socket and `QuicClientConnect::socket` opens the connection there; a Version Negotiation successor keeps its socket.
- **Consent in the QUIC host** (`PathConsent`, `QuicHost::guard_paths`; RFC 7675 sections 1 and 5.1). A QUIC host guarded by the loop's `IceHost` asks, before a connection's first datagram leaves, whether an ICE pair of a live session carries its path (`IceAgent::carries`: a checked or valid pair from the socket's base to the peer, whatever its consent); such a connection is guarded for its life, either role (a server's on the path its client's first packet arrived by). `QuicHostCounters::guarded` counts them. Each datagram of a guarded connection leaves only on a path some live session's agent consents to (`IceAgent::consent`, O(1) once a pair is selected; the connection's hint names the session asked first); any other, its CONNECTION_CLOSE, PTO probes, ACKs and migration probes included, is written and dropped as the path would drop it (`QuicHostCounters::consent_refused`), from the instant consent expires or is revoked and from the instant every session carrying the path is removed. Each datagram is asked about by its own path (multipath paths taken in turn share a drain). STUN, consent's own requests among it, stays outside the gate, and so do the loop's stateless answers and a server's refusals (each answers its address's own datagram and is never larger, RFC 9000 sections 8.1 and 10.3). A connection no pair carries keeps QUIC's own rules, and a host not guarded asks nothing.
- **Restart** (`IceHost::restart`; RFC 8445 sections 9 and 12.1, read 2026-12-07 with RFC 8838 sections 13 to 15). A session's next generation is added beside it: a new agent, so a new fragment and password (drawn together; `add()` refuses the old fragment while the old session lives, and an agent from the same seed is refused for it), with the old agent's current role (sections 6.1.1 and 9 keep roles), over some, none or all of the old candidates. A completed session keeps its selected pair, its consent (requests and answers under its own credentials, routed by its own fragment) and so its grant to a guarded connection, until the application removes it: data stays on the previous pair until the new one is selected (section 12.1). A running or failed session carries nothing on and ends at once; a refused restart changes nothing; a next generation that fails leaves the completed one as it was. Callable from the host's own events (a restart from `on_state(Failed)` is polled at the next turn).
- **Decisions.**
  1. At most `kMaxSetSockets` (four) bases per host. Section 5.1.1.1 asks a candidate on each address (SHOULD); the set is what one QUIC host follows a connection across (`kQuicMaxPaths`), and RFC 8421's order (S82) puts the best four first, so a host with more addresses leaves out its lowest-ranked ones (virtual and tunnel adapters, cellular after wired and wireless). Raising the bound is raising the QUIC host's paths, not a reachability change.
  2. The floor counts every transaction a session starts, as section 14.2 says ("the combination of all transactions from all agents"): consent's requests included (each then leaves up to 5 ms after its RFC 7675 time, inside its 4 to 6 s window), and a 5xx's request again, which S81 had sent at once, is a new transaction that Ta paces as S82's gatherer already did. Retransmissions follow their RTO.
  3. Responses are matched by transaction (96 random bits) rather than by base and source: a session's checks and its gatherer's requests share bases, and a forged response the transaction does not match is counted and dropped before any agent reads it.
  4. RFC 7675's consent is enforced in the QUIC host, not left to the application (2026-12-07): a guarded connection whose consent lapsed sends nothing more, so the application's close after `ConsentExpired` or `ConsentRevoked` (or an ICE restart's move to a new pair) can no longer leak a byte. Consent is the 5-tuple's (RFC 7675 section 1): any live session that holds it on the path grants it, so two sessions between the same sockets never refuse each other's connection; a removed session grants nothing (fail closed). Binding a connection to one session was rejected for exactly that case: a connection does not name its session, and the first session carrying the tuple could be the wrong one. So a guarded connection moves only where ICE holds consent: QUIC's own migration, a NAT rebinding it would follow and a multipath path's PATH_CHALLENGE to a tuple no session consents to are refused like any datagram there, until ICE (a restart, or a pair found later) consents to it; a connection opened on a path no live session carries, after `remove()` included, is not guarded.
  5. One floor across the I/O loops of a process (2026-12-07). Section 14.2 asks one across every agent of a process, so `IceHostConfig::floor` gives the hosts of several loops, each on its own thread, one `IceFloor`: every new transaction claims it by one compare-and-swap of its next time before anything the transaction starts (`IcePacer::claim`, `claim_floor`), so two loops never both start one within the interval, and a claim lost to another loop starts nothing. The floor is injected, never a process global: tests, fuzz targets and NET-SIM run many simulated hosts in one process, each with its own. Every loop sharing a floor reads one monotonic clock (`HostClock`). A claim whose transaction then cannot start (no entropy) spends its interval. A host's turn order follows its own sessions' claims (`IcePacer::claims`), never another loop's.
  6. The host never retires a generation itself (2026-12-07): moving the data is QUIC's and the application's, and an automatic retirement would black-hole a connection the new pair cannot carry. With the same remote address, the client migrates (`QuicClient::migrate` to `socket_of(base)`) and removes its previous generation once its connection forgot the path left (`QuicPaths::fallback()` empty: one validation timeout, `QuicConnection::validation_timeout_ns`, after the server followed; 2026-12-14, before that one validation timeout after the new path validated, which a late check could outlast): a failed validation falls back to the previous pair, which needs its consent, and the server's section 9.3.3 check of the path left is answered there, under the generation's consent, while QUIC keeps that path (2026-12-14: before that keep, the client dropped those checks unanswered, so the macOS refusal that a97505578 ascribed to this answer is not explained by it; with the keep, the relay leg held past the direct path's validation makes removal at validation refuse the answer, the regression case); the server follows the migration and removes its own once its connection's section 9.3.3 check of the path it left has ended (`QuicPaths::validating`), since that check's resends on the left path are refused once the path's consent is gone (decision 4; removed sooner, the loopback case saw one refused in two runs of three). A next generation whose selected remote differs from the connection's server address cannot be followed by QUIC version 1 (a client never changes its server's address, RFC 9000 section 9): the previous generation is kept until QUIC NAT traversal (a NET-REACH item) moves the connection, or the application opens a new one on the new pair.
- **Proof.** `test_io_loop.cpp` `[ice-host]`: all 256 first bytes on a shared socket (4 STUN to the handler, 128 QUIC to the ingress, 124 dropped; no STUN answered while the same byte on an unshared socket draws a reset), STUN cut short, a train split into three STUN datagrams, the earlier of both timers, and the refusals (no handler, a socket the set lacks, a greasing handler). `test_ice_host.cpp`: twelve sessions per host over a 1 ms wire with per-session STUN servers and a full-cone NAT, every session completing with two gathered candidates, every host's new transactions at least 5 ms apart with the floor binding (consent's through twenty more seconds), the first twelve one per session, nothing reaching QUIC and nothing unmatched, no gathering request after completion, and a floor held for ten seconds holding every consent request until it passes; a request naming no session, one whose first fragment only begins a session's, and a response none awaits, all unanswered; a stalled socket whose datagrams drop while the other base completes every session; `add()`'s refusals, `remove()`, a full host and a floor under 5 ms; one socket per candidate on the loopback, up to four, skipping a reflexive candidate and an address the host lacks. `test_quic_client.cpp`: ICE over real loopback sockets choosing the client's second socket, a QUIC connection opened on it echoing streams, consent's first request arriving through the same loops, and a greasing client refused a shared loop. `test_ice.cpp`: 5xx resends paced by Ta. `test_quic_client.cpp` `[ice-host]` (consent, 2026-12-07): a guarded connection's QUIC migration to an unconsented socket sending nothing there, failing and finishing its streams on the first; a multipath connection taking paths in turn whose second path loses consent, nothing leaving there while the first answers sixteen pings; a guarded connection and a free one on one client host to two servers, the guarded server's sends stopping at its lapse while the client's pings still arrive, the client's at its own, its pings, probes and CONNECTION_CLOSE never leaving while the free connection's pings are answered, a new connection on the lapsed path never sending its Initial, each connection asked once; over real loopback sockets, each side's session removed stopping its QUIC sends at once. `test_ice_host.cpp`: a path granted exactly while some session's agent consents (both bases, stepped through 30 s of B's silence to the expiry), never returning, carried still, refused at once when every session carrying it is removed though the agents still consent; `test_ice.cpp`: an authenticated 403 refusing consent at that instant. Fifteen mutations (the floor not joined, consent ignoring it, a 5xx resent unpaced, no turn order, the gatherer kept, gathering's end untold, responses unmatched, prefix routing, every datagram by socket 0, a floor under 5 ms, no demultiplexing, cut STUN handed on, a greasing handler sharing, the ICE timers ignored, connect on socket 0) each fail a case. `crd-fuzz-net-ice-host` (562 s of libFuzzer, 102,601 executions, no finding). Cost (2026-12-07, `quic_board.py --guarded N`, linux-gcc-release on WSL2, both ends' MiB per CPU-second): unguarded HEAD level with the tree before the split (708 and 731 against 700 and 746 at 1 MiB windows, 439 and 441 against 436 and 439 at fixed 64 KiB); one guarded session level with unguarded (756 and 753 against 734 and 751; 405 and 435 against 407 and 440); 64 sessions cost 7% and 10% while each datagram walked every session and each turn polled them all, so a connection keeps a hint (`PathConsent::granted`: the session that granted it last, asked first; the answer never depends on it) and the host polls only sessions due or changed: 64 sessions then 790 and 781 against 797 and 799 ([session](../sessions/2026-12-07-net-reach-guarded-board.md)). Restart (2026-12-07, [session](../sessions/2026-12-07-net-reach-ice-restart.md)): `test_ice_host.cpp`, a completed session restarted onto A's other socket keeping its grant at every step until the next generation completes, both generations keeping consent for twenty seconds, the previous one refused at once when A removes it and B's lapsing within the expiry, unanswered; the refusals (the other role, the session's own credentials, no agent, a session not live) changing nothing; a running session replaced at once, a refused restart ending nothing; a failed session restarted from its own `on_state` and served within a floor; a next generation the peer never runs failing NoPath while the completed one keeps consent for a minute. `test_quic_client.cpp`: over real loopback sockets, a guarded connection pinged on the first generation's pair until the next completes, then migrated to its socket, the client retiring its previous generation once the new path is validated and the server after its section 9.3.3 check, nothing refused on either side. Four mutations (no role check, every generation kept, none kept, a refused restart ending the session) each fail a case; `crd-fuzz-net-ice-host` restarts sessions on both hosts, its oracle modelling each generation's index (a seed restarting a completed session fails the mutation that ends it). Shared floor (2026-12-07, [session](../sessions/2026-12-07-net-reach-floor-and-netlink.md)): `test_ice_host.cpp`, two hosts on one floor whose merged new transactions stay 5 ms apart while every session completes and keeps consent, eight threads claiming at one instant for 500 rounds with one winner each and at times drawn from one clock with the winners at least the interval apart (also under linux-clang-tsan), a shared floor under 5 ms refused; per-host floors and a load-then-store claim (10 runs of 10) each fail a case. Cost: guarded by 64 sessions, HEAD level with d10145471 in the same rounds (`quic_board.py --baseline-guarded`: 792 / 790 and 771 / 798 at 1 MiB windows, 748 / 743 and 734 / 741 at fixed 64 KiB).

<a id="host-watch"></a>**S84. Watching the host's addresses** (NET-REACH; threats T13 and T17; [host_watch.hpp](../../engine/foundation/net/include/crd/net/host_watch.hpp); read 2026-12-07: rtnetlink(7) and netlink(7) for the multicast groups and the sender's port, route(4) for Apple's routing socket, the IP helper's NotifyUnicastIpAddressChange, NotifyIpInterfaceChange and CancelMibChangeNotify2 on learn.microsoft.com; RFC 8445 section 5.1.1.1's SHOULD that a host's candidates follow its interfaces). What keeps the users of the host's addresses current when an interface comes, goes or loses its link, or an address changes state: ICE's host candidates and gathering (S82, S83), a QUIC client's paths, NET-LIVE and every later product. One reader of the interfaces still (D1): the watch reads them only through `host_addresses`.

- **Notices are hints** (`HostAddressWatch`). Linux and Android listen on a route netlink socket in the link and the IPv4 and IPv6 address groups (the link group because an interface that loses its carrier, IFF_RUNNING, takes its addresses out of `host_addresses`); each datagram whose sender is the kernel (port 0) is a notice, any other sender's is dropped and counted (`foreign`), and ENOBUFS (notices lost to a full socket) is a notice and an `overflows` count. Windows registers the IP helper's unicast address and interface notifications, whose callbacks run on a thread of the host's and only set the watch's event (their context), so nothing of the watch is touched off its thread; CancelMibChangeNotify2 returns once no callback runs, so the event outlives them. Apple reads a routing socket, whose address and interface messages (RTM_NEWADDR, RTM_DELADDR, RTM_IFINFO) are notices and whose route, neighbour and multicast messages are skipped (`route_notice`, portable: the header's fields copied out, checked against `<net/route.h>` on Apple). A notice says only that something may have changed: `poll()` takes every notice waiting (at most 64 a poll; more keep the handle readable) and then reads the addresses once, so a burst costs one read and a notice whose change the read does not show costs nothing more.
- **Opened before the first read.** The notices are opened at construction and the first `poll()` reads, so no change between the two is lost; its read adds every address (each user starts from the same stream). The wait handle (the socket's descriptor, or the event) is what `DatagramSocket::wait_handle` waits on, so a loop waits on it beside its sockets; `wait()` waits on it alone.
- **Degraded, never silent.** Where the host refuses the notices (an Android app's netlink bind since Android 11, a host without the interface) or `notices` is false, the addresses are read every `reread_ns` (2 s by default), and after a failed read too, watched or not; `notice()` is the embedder's own hint from any thread (Android's ConnectivityManager callback), taken at the next poll.
- **Changes** (`host_address_changes`). An address is the same one while its address, scope included, and its interface are; its state is its prefix, link kind and flags (temporary, stable_privacy, deprecated, unusable), and a state that differs is Changed. A repeated address is matched in order. Removed come first in the last read's order, then Added and Changed in the new read's. Both reads are cut to `kHostWatchAddresses` (64), `complete()` saying when the host had more.
- **Decisions.**
  1. Notices are not parsed for their contents. Reading the addresses again is the truth on every platform: a notice can arrive before the state it reports is readable (Linux's linkwatch delays carrier changes up to a second, and its notice then comes with them), several notices report one change, and an IPv6 address's lifetime refresh notices with nothing changed. A parse would duplicate `host_addresses`' rules per platform for a cost the host pays rarely (a read is one getifaddrs and one dump, or one GetAdaptersAddresses).
  2. Only the kernel's netlink datagrams count (T13): another process with CAP_NET_ADMIN in the namespace may unicast to the watch's port, and its datagrams start no read.
  3. A watch that cannot watch reads on a timer rather than failing: ICE then follows the host's interfaces within `reread_ns` instead of never.
- **What uses it: ICE** (2026-12-12). `IceHostConfig::watch` hands `IceHost` a watch, which it reads on the loop's thread when the watch noticed a change (degraded: when its re-read is due); its handle joins the loop's wait (`MultiplexHandler::wait_handles`, `IoLoop::wait`, `SocketSet::wait_readable` with up to `kMaxWaitAlso` more sources, each reported by its bit), whose readiness wakes the host (`on_wake`, the watch's `notice()`), so a turn costs one comparison until the kernel speaks. Each read reaches `IceHost::on_addresses`: a base whose address is gone, or unusable, is lost. Every session's agent loses it (`IceAgent::lose_base`: its candidates, reflexive ones included, are lost for the generation, its pairs fail with their checks cancelled, its valid pairs leave the valid list so consent ends at that instant, requests on it go unanswered and nothing trickled on it is taken) and every gatherer (`IceGatherer::lose_base`: its bindings end, first transactions included, so end-of-candidates waits for none of them). A selected pair on it, or a pair being nominated by either side, fails the session (`IceFailure::BaseLost`, which `on_state` tells: the application restarts, RFC 8445 section 9); any other session carries on over its other bases. The host stops naming it (`socket_of`), drops what is queued for its socket (`SendQueue::discard`), and routes nothing from it. A lost base whose address returns is restored for later sessions: its socket stays bound to the address, so a restart's next generation takes it again.
- **Decisions** (2026-12-12).
  4. A base is lost only when its address is gone or unusable, not when it stops being a candidate: a deprecated address keeps carrying communication under way (RFC 4862 section 5.5.4) and a privacy address that appears only changes what `ice_host_candidates` offers to new sessions. An incomplete read (more than 64 addresses) loses only what it reports unusable, and a socket on the unspecified address follows every address. A link that loses its carrier takes its addresses out of the read (`host_addresses`), so its bases are lost at once too: nothing can leave by it, and failing then lets the application restart over another interface (as libwebrtc drops a network that goes down) instead of riding out consent's 30 s on a dead link; a single-interface host's sub-second blip costs a restart's round trip, which it would pay anyway once its path changed.
  5. A lost base stays lost for the generation's agents: re-adding it would need a pair state machine to thaw failed pairs, and the peer has failed its checks too; a restart (both sides, new credentials) is the one way back, as for every other path change (S83 decision 6).
  6. A nomination in flight on a lost base fails the session rather than nominating another pair: the controlled side may already have selected that pair, and two sides on different pairs would hold no consent between them.
  7. The socket set is not changed: a lost base's socket stays in the set, idle, so every index (`QuicPath::socket`, a datagram's socket, the consent hint) keeps naming the same socket. A new address takes a free slot instead: a closed socket the set holds from construction, opened in place (its object, which every holder names, on the loop's thread), so the set never grows or moves.
- **Free slots** (2026-12-12, [session](../sessions/2026-12-12-net-reach-free-slots.md)). A closed socket of a set is inert until it opens (`DatagramSocket::is_open`): `SocketSet::features()` judges the open sockets alone (a closed one no longer turns ECN and PMTU discovery off for every connection) and `wait_readable` leaves closed ones out, so a set of real sockets and free slots still waits in one host wait (none open: on the other source alone, or for the time, so a loop with no address yet does not spin). The I/O loop provisions plain, train and lent storage for a free slot at construction, looks at it once a turn (`m_closed`), and takes it up when it opens in place (`sockets_opened`) only from the storage the loop holds, or refuses it, reading nothing (no train, lent or plain storage for what it reads, `receive_bytes` under `slot_bytes`: `sockets_refused`); a socket that closes in place is a free slot again, not a receive error, and one open at construction that closes and opens again is judged the same way. A `SendQueue` owes a socket that a flush with work finds closed no share, so a live socket keeps the whole queue, and `held()` costs one pass over the shares, not one per socket. `QuicClient` opens, moves and adds no path on a free slot (`QuicHost::socket_open`: `NoSocket`, a refused connect), `QuicServer` refuses a preferred address on one, and `IceHost` holds no base on one (`slot_free`: never named, given a host candidate, routed, sent from, granted or lost). Proof: `[free-slot]` cases on simulated and real sockets (a slot read by no turn and no wait, opened as a coalescing socket and its train split, closed and opened again, refused twice and then taken up; a plain loop's socket reopened coalescing or lending refused and plain taken up; the set's one host wait of 20 ms with one or two open sockets, with and without another source; a set and a loop with nothing open waiting out the time; an answer from a slot opened in place; `IceHost` naming no slot and refusing a host candidate there), the send queue's shares, the client's and server's refusals, and sixteen mutations each failing a case; the loopback board, with three free slots on each end, meets the two-run 2% rule against f0c0842b8 (after the shares stopped reserving for closed sockets). The fuzz oracles for a slot came with the slice that opens one (below).
- **Gained addresses** (2026-12-12, [session](../sessions/2026-12-12-net-reach-gained-addresses.md)). Each address read reaches `IceHost::on_addresses`, which runs `ice_host_candidates` over it: an address it offers that no socket holds is wanted, best first, and `IceHostConfig::slots` (an `IceSlotOpener`; `UdpSlotOpener` binds the set's `UdpSocket`s as `ice_open_sockets` does) opens a free slot in place for it. The slot is a base only once the loop takes it up: the loop tells its multiplex handler each verdict on a socket it shares (`MultiplexHandler::on_slot`: `SlotTurn::Taken`, `Refused`, `Closed`), and until `Taken` it is never named, routed, sent from or granted. Taken, its host candidate goes to every session whose agent takes it (`IceAgent::add_local`: running, candidates open), under the highest step of `ice_host_candidates`' grid at or below its rank that the session's host candidates leave free (`IceAgent::preference_used`), else the lowest above; then to that session's gatherer, whose end `on_gathered` tells again; then to the application (`on_candidate`, unless `conceal_gained`). `host_candidates()` lists the bases served, best first, for `add()` and `restart()`. Tentative and deprecated addresses take no slot (`ice_host_candidates`), so the read that shows duplicate address detection passed opens it.
- **Decisions** (2026-12-12).
  9. With no free slot, a socket whose base is lost and whose address a complete read lacks is reclaimed: closed, then opened for the gained address only after the loop reports it `Closed`, one at a time, never under a turn's reads (the loop's storage for a socket is judged when it opens). An address still present but unusable keeps its socket for its return. A QUIC connection still on a reclaimed socket was dead (its address gone); its later datagrams leave from the new address, which its peer validates as a rebinding (RFC 9000 section 9.3), and a guarded one is refused by consent.
  10. A slot opened without the ECN or DF the set's open sockets carry is closed again (`slots_refused`): `QuicHost` reads them from the set when it builds a connection, and a path moved onto the slot would lose them. A slot the loop refuses is closed again and offered nowhere. A failed or refused open is tried again 1 s on, doubling to 32 s while the address is wanted; each read starts again at 1 s.
  11. An opening slot whose address leaves, or which another hand closes, before the loop takes it up is free again at that read. A base the application closes in place is lost in every session and free; while the host still has its address, the next read wants it again.
  12. Sessions whose candidates ended (signalled end-of-candidates), completed or failed are offered nothing (RFC 8838 section 13); a session without a gatherer takes the host candidate alone.
- **Proof** (2026-12-12). `test_ice_host.cpp` `[free-slot]`: a wired address joining two wireless ones opens the free slot, which is no base, granted nothing and offered nothing until the loop's next turn; then it is offered to the gathering session at 65023 (its rank, 65535, and the next step held), to its gatherer (gathering's end told again, its server-reflexive candidate signalled, the session completing), and to no session whose candidates ended; `host_candidates()` puts it first. A failed open is retried at 1 s and 2 s, a slot without the set's ECN marking closed at once (the loop never reads it), one the loop refuses (under `slot_bytes`) closed after its turn and offered nowhere, and the slot taken up at last 8 s on. With no free slot, an unusable base is kept and a gone one reclaimed, opened a turn after the loop saw it close and taken the next; the failed session's restart over `host_candidates()` completes over it; a base closed in place is lost and free; an address leaving before its slot is taken frees it; tentative and deprecated addresses open nothing until the tentative one passes; a slot closed by another hand while opening is opened anew at the next read. `UdpSlotOpener` binds in place, refuses an open socket, an out-of-range slot and an address no interface holds. `test_io_loop.cpp`: each verdict told once, only for sockets the handler shares. On Linux in a namespace of the case's own (`[.netns]`), the kernel's notice of `ip addr add` opens a slot, its candidate is trickled to the running session, and once the first base's address leaves the session completes over it. Sixteen mutations each fail a case. `crd-fuzz-net-ice-host` gives A a free slot and two addresses to gain, its reads choosing any of the four with failed and loop-refused opens: a socket that is no base is never granted and sends nothing, the loop's slots taken up are the host's, and `host_candidates()` lists served bases alone; its `gained` seed opens the slot, reclaims a socket and restarts onto both (591 s of libFuzzer, 12,832 executions, no finding).
  8. A watch's notices reach the host only through a wait on its handle (`IoLoop::wait`, `run()`): looking at the handle each turn would cost a call per turn on the hot loop. An executor of its own waits on `IceHost::wait_handles()` and calls `on_wake()` with the bits of those ready, or runs the watch degraded (read every `reread_ns` at the turns), which is how NET-SIM and the portable test drive it.
- **Proof** (2026-12-07). `test_host_watch.cpp`: the changes on written reads (every state field, the scope, an interface change, repeats in order, the order, a smaller table, the cut); Apple's routing messages crafted (route messages alone none, each interface type a notice, off alignment, every malformed length, a cut header, another version); the watch degraded by choice (read at once, every `reread_ns`, at each `notice()`, a saturating deadline, `reread_ns` 0 refused); on Windows the first notice through the host's own thread and the event reset before the read; on Linux in a private network namespace (`[.netns]`, `unshare -Urn`) a veth pair's IPv4 address added once the link comes up, removed and added again with the peer's carrier, an IPv6 address added and deprecated (Changed), removed and removed with its link, every change from the kernel's notices; a forged datagram from another netlink socket counted foreign and reading nothing; forty addresses added past a socket of the kernel's smallest buffer overflowing it and read whole; an interface named as another namespace's hardware not classed by that one's sysfs. Eight mutations (the interface ignored in matching, `deprecated` ignored, RTM_IFINFO no notice, `notice()` ignored, a removal reported as added, no re-read when degraded, another sender's datagram counted a notice, the link group not joined) each fail a case (2026-12-12, [session](../sessions/2026-12-12-net-reach-host-watch.md)). `crd-fuzz-net-host-watch` (558 s of libFuzzer, 668,360 executions, no finding).
- **Proof of the ICE half** (2026-12-12, [session](../sessions/2026-12-12-net-reach-bases-follow-the-host.md)). `test_ice.cpp`: a lost base's pairs fail and the session completes over the other; requests on it go unanswered; candidates on it, and its own, are refused while a remote candidate pairs with the bases left; a completed session keeps its selected pair, its consent and its consent requests when a base before it in the valid list leaves, and fails with `BaseLost` at the instant its own does; a nomination in flight on it fails either side. `test_ice_gather.cpp`: its bindings end at once, `done()` waits for none of them, nothing is refreshed from it and a QUIC report for it is no candidate. `test_ice_host.cpp`: over the simulated wire through a NAT, the session on the lost base fails and is told while the other's consent goes on, nothing leaves its socket for twenty seconds (what was queued while it stalled included), B's consent requests there are dropped, deprecated and incompletely read addresses keep their bases, an unusable one is lost, both return and a restart selects the restored base; on Linux in a private namespace the kernel's notice of `ip addr del` wakes the loop's wait and fails the session, after `ip addr add` a restart completes over the same bound socket, and a veth peer taken down fails that generation (carrier lost) and restores the base when it comes up; a degraded watch is read at the turns on every platform. A valid un-nominated pair's consent ends with its base, a frozen pair of its foundation is checked next, and losing every valid pair restarts the nomination wait. Eighteen mutations each fail a case. `test_quic_client.cpp`: a guarded QUIC connection over real sockets is refused from the instant its base is lost. `test_io_loop.cpp`: the loop's wait ends at the handler's handle beside one, two or simulated sockets; `SendQueue::discard` keeps the other socket's order and its lent slots. `crd-fuzz-net-ice-host` reads A's addresses with a base missing or both, its oracles holding the lost base exactly, no consent and nothing sent there, and restarts refused on it.

<a id="turn"></a>**S85. TURN** (NET-REACH; threats T13 and T17; [turn.hpp](../../engine/foundation/net/include/crd/net/turn.hpp), `reach.turn`; RFC 8656 sections 5 to 12, 14, 17 to 19 and 21.1.7 to 21.4 and RFC 8489 section 9.2 read 2026-12-12; codepoints checked that day against IANA's STUN registries). The relay every product class falls back to when no direct path exists, and the base of Cerid-operated relays: its messages and the server's allocations, sans I/O like S80.

- **The long-term server** (`StunLongTermServer` in stun.hpp, section 9.2.4). Its checks in order: no integrity (401 with REALM, a fresh NONCE and PASSWORD-ALGORITHMS), USERNAME or USERHASH, REALM or NONCE missing (400), the password algorithms under a nonce cookie that promised them (both attributes, the list byte for byte as sent, the choice in it: 400; neither is MD5), the user (unknown, another realm, USERHASH without anonymity offered, an algorithm not offered: 401), the integrity under the user's key (MESSAGE-INTEGRITY-SHA256 when present: 401), then the nonce (438). An authenticated response carries MESSAGE-INTEGRITY-SHA256, or MESSAGE-INTEGRITY for a request processed as MD5 without the algorithm attributes. `StunLongTermUsers` hands keys, never passwords (RFC 8656 section 6), and a user identity TURN keys its state by.
- **The nonce** is stateless: the cookie (password algorithms, username anonymity where offered), then the base64 of its expiry in seconds and 14 bytes of HMAC-SHA256 over the expiry and the source's address and port under a 32-byte secret drawn at construction. No two sources share one (section 9.2.4), nothing is kept for a client before it authenticates, it lives at most an hour (RFC 8656 section 5) and a restarted server's are stale.
- **The wire.** ChannelData (section 12.4): channels 0x4000 to 0x4FFF, the reserved range refused, the length held to the datagram with at most its padding to four bytes. Typed readers and writers for LIFETIME, CHANNEL-NUMBER, REQUESTED-TRANSPORT, the two address family attributes, EVEN-PORT, ICMP and ADDRESS-ERROR-CODE; `turn_understood` lists TURN's comprehension-required attributes, DONT-FRAGMENT only where DF can be set.
- **The server** (`TurnServer`). Allocations keyed by their 5-tuple (a listener and the client's address) in a keyed table (S2's `ConnectionIdTable`), relays by the host's socket handle, users by identity; every table, the permission and channel pools, the deadline heap and one scratch message from the injected allocator at construction. A request is judged by the long-term server, then for comprehension-required attributes (420), then by its method; Allocate and ChannelBind from a Teredo or 6to4 client are refused (403, section 21.4); every other request needs the 5-tuple's allocation (437) made by the same user (441), and an allocation past its lifetime is reaped before any request reads it, whether or not `on_timers` has run (a Refresh never revives it; its 5-tuple takes a new Allocate). Allocate runs section 7.2's checks in order: a retransmission of the Allocate that made the allocation is answered again from it (the stateless stack approach), any other is 437; REQUESTED-TRANSPORT (400, 442); RESERVATION-TOKEN with the attributes it excludes (400) or not held (508); both family attributes (400); a family not served (440); EVEN-PORT's R with ADDITIONAL-ADDRESS-FAMILY or ADDITIONAL-ADDRESS-FAMILY not IPv6 (400); the user's quota (486); the server's capacity (508). A dual allocation stands on one family with ADDRESS-ERROR-CODE (440 or 508) for the other. EVEN-PORT's R holds N + 1 under a random 8-byte token for 30 seconds. Lifetimes: the request's capped at the maximum (600 to 3600 s) and never below 600; Refresh per family or both, zero deleting (one family's deletion keeps the other's permissions and channels, section 8.1); a delete after the end is 437, which section 8.3 has the client take as done.
- **Permissions and channels.** Per relayed address, per IP, 300 seconds, installed or refreshed only by CreatePermission and ChannelBind (all the request's addresses or none: 400, 443, 403, 508). Channels one-to-one per allocation for 600 seconds, rebinding the same pair refreshing both. Send needs XOR-PEER-ADDRESS, DATA, an allowed peer and a live permission; ChannelData a bound channel; a peer's datagram the source address's permission, ports not compared, and goes back as ChannelData on the channel bound to exactly that endpoint, else as a Data indication. Nothing on the data path refreshes anything. ICMP errors (ICMPv4 3 and 11, ICMPv6 1 to 3) go back as Data indications with ICMP when the quoted destination is permitted, the next hop's MTU kept only for Packet Too Big and fragmentation needed.
- **Abuse.** Peers a policy refuses (403 to a request, dropped from a Send): never the unspecified address, multicast, IPv4's reserved range and broadcast, IPv4-mapped or IPv4-compatible IPv6, Teredo or 6to4 (section 21.4's MUST NOT); by default not loopback, private, shared, link-local, site-local, benchmarking, discard-only or NAT64 prefixes, which an operator's `allow` can lift and `deny` can extend. Per user: allocations at once (486) and relayed bytes per second both ways (a GCRA gate, quota.hpp; the excess dropped and counted, section 5). Per allocation: permissions and channels (508), and a CreatePermission naming more addresses than both families can hold refused at once. A forged datagram draws at most a 401 of 120 bytes here (128 with FINGERPRINT: ERROR-CODE, REALM, NONCE and both algorithms, no SOFTWARE), a 400 or a Binding answer: a reflection about six times the smallest request, which RFC 8489's challenge makes inherent; the per-source bound on unauthenticated answers (Binding and TURN's 401 alike) is a NET-REACH item.
- **Relaying** (section 14). ECN copied both ways (preferred); DF set for a Send with DONT-FRAGMENT, else the incoming DF taken as 0, and DSCP left at the socket's default, Best Effort (the alternates, since a socket reports neither); `TurnUsage` counts what each allocation relayed and dropped and is reported when it ends (relay-cost accounting).
- **Decisions.**
  1. Sans I/O: datagrams, ICMP errors and times come in; responses, relayed datagrams and opened relays go out through `TurnServerOutput` and `TurnRelays`. Its host on the host's sockets is [S87](#turn-host); the client is S86.
  2. The nonce is stateless and per source (above), so an unauthenticated flood costs the server one HMAC per datagram and no memory.
  3. ChannelData from the client is relayed only while its peer's permission lives. Section 12.6 is silent; section 3.3 has permissions decide what is relayed, so a channel outliving its permission (600 s against 300 s) relays nothing until ChannelBind or CreatePermission refreshes it.
  4. A method the server does not support, or a class its method does not allow, is dropped silently (RFC 8489 section 6.3), not answered: no reflection.
  5. Data indications take a fresh transaction ID from the CSPRNG each (RFC 8489 section 5); ChannelData is the hot path and carries none.
  6. 403 is the codepoint `reach.ice-consent` registers; the register generates one constant per codepoint.
  7. Section 7.4 ends an Allocate on 508; the STUN client's 5xx resend (RFC 8489 section 6.3.4) is not TURN's, and the TURN client applies section 7.4's waits.
  8. SOFTWARE only on responses to authenticated requests, against RFC 8656 section 5's SHOULD for every Allocate and Refresh response: an unauthenticated 401 or Binding answer carries the least it can, so a forged request reflects no more than the challenge itself.
  9. Section 21.4's "addresses known to be tunneled" is read for both ends: no Allocate or ChannelBind from a Teredo or 6to4 client (403), and no permission, channel or Send to such a peer.
  10. Over a stream (TCP or TLS; RFC 8489 section 6.2.2, RFC 8656 sections 3.1 and 12.5, read 2026-12-15) `turn_frame` tells each message by its own header: a first byte of 64 to 79 is ChannelData, 4 + Length padded to four; 0 to 63 a STUN message, 20 + Length, its length a whole of fours and RFC 8489's cookie in place; any other byte, an odd length or another cookie is Invalid as soon as the bytes show it, and its connection closes, since a stream cannot be read past a message whose length it does not know (section 12.6 discards a reserved-range datagram, which no stream can); a TLS or DTLS record (first byte 20 to 63) fails the STUN branch's length or cookie. A Partial frame names the bytes the message needs once its length is read, so a host refuses one larger than it holds before it comes. What the server writes goes onto a stream padded with zeros to four (`turn_stream_bytes`), and it takes ChannelData with that padding. A stream connection's close ends its 5-tuple's allocation (`TurnServer::on_closed`; one past its lifetime ends as expired): RFC 8656 says nothing of it, but RFC 8489 section 6.2.2 has what a client learns over a connection last while it is open, nothing can refresh or use the allocation after it, and keeping it to its lifetime would hold its relays and its user's quota for a peer to fill (T13). The host's stream listeners and section 15's Not-ECT landed as S87 decision 7 (2026-12-15); the sans-I/O client over a stream as S86 decision 7 (2026-12-15); its host's connection is the next slice.
- **Proof** (2026-12-12, [session](../sessions/2026-12-12-net-reach-turn-server.md)). `test_turn.cpp` `[turn]` (16 cases): the long-term server against crafted requests (each missing attribute and each password algorithm rule (400), the legacy MD5 branch, an unknown user, another realm and a wrong key (401), then the nonce: another source's, expired, a changed byte, a second server's secret (438), integrity judged before it), USERHASH with and without anonymity, a server offering SHA-256 alone and the configuration's bounds; ChannelData and every typed attribute; the peer policy's never, special and ordinary ranges with `allow` and `deny`; the server driven by `StunClient` long-term clients: an allocation, its retransmission, the 5-tuple's mismatch (437) and another user's request (441); section 7.2's checks in order; quotas, capacity and a server without IPv4; dual allocations, refresh and deletion per family, lifetimes, expiry and the usage report; EVEN-PORT and reservation tokens with their expiry; permissions with Send and Data (ECN and DF carried, every dropped Send, expiry, no refresh by data); channels one-to-one and both ways, their permission and their lifetime; ICMP, the user's rate, Binding and what is not TURN; the server's end; an allocation past its lifetime refused to requests before the timers run; Teredo and 6to4 clients refused. 27 mutations, one per rule, each fail a case. The net suite passes on win-debug (every `[net]` case: 1215, 8 skipped) and whole on linux-gcc-debug (1438, 8 skipped); `[turn]` and `[stun]` on linux-clang-tsan. `crd-fuzz-net-turn` (programs of forged datagrams, sealed requests, Send, ChannelData, peers' datagrams, ICMP, time and refusing relays, judged against each client's model of what it was granted): 315,159 libFuzzer executions in 529 s on linux-clang-fuzz, the corpus grown from 5 to 1,217, no finding.

<a id="turn-client"></a>**S86. TURN's client** (NET-REACH; threats T13 and T17; [turn.hpp](../../engine/foundation/net/include/crd/net/turn.hpp) `TurnClient`; RFC 8656 sections 6 to 12 read 2026-12-13). One allocation on one server over one 5-tuple, sans I/O like S85's server: the application's calls, the 5-tuple's datagrams and times come in; requests, Send indications and ChannelData go out through `TurnClientOutput`, with the state, permissions, channels, data and ICMP errors reported back.

- **The Allocate** (section 7.1): REQUESTED-TRANSPORT UDP; REQUESTED-ADDRESS-FAMILY or ADDITIONAL-ADDRESS-FAMILY by `TurnFamilies`; LIFETIME, DONT-FRAGMENT, EVEN-PORT and RESERVATION-TOKEN as configured, section 7.1's forbidden combinations refused at construction. Credentials through S80's `StunClient` with TURN's attributes understood and SHA-256 whenever the server offers it beside MD5, wherever it stands in the list (section 6: `StunClientConfig::sha256_first`).
- **Its answer** (section 7.3): every XOR-RELAYED-ADDRESS of a family the client handles and asked for, a LIFETIME, an XOR-MAPPED-ADDRESS of a handled family and an ADDRESS-ERROR-CODE naming a family not relayed; anything else is deleted (`TurnEnd::Unusable`) and the server not asked again until `reset()`. ADDRESS-ERROR-CODE 440 marks its family never again; 508 holds that family a minute.
- **Its errors** (section 7.4): 508 is never resent (decision S85.7) and, without EVEN-PORT or a token, holds the server a minute; 486 a minute; 437 (an allocation on the 5-tuple the client does not hold: its own, whose answer it lost or that a replayed Allocate made, section 7.2's note) is answered once per `allocate()` by a delete under the client's credentials and the Allocate asked again (a 437 to that delete as good); a delete refused (another user's allocation, 441) or unanswered, or a second 437, keeps the 5-tuple from an Allocate for the longest lifetime the server could have granted (the one asked for, never below the default) and counts toward three such 5-tuples, after which the server is held two minutes (2026-12-14, [session](../sessions/2026-12-14-net-reach-stale-tuple.md)); 440 never that family; 420 naming DONT-FRAGMENT goes again at once without it, after which a Send refuses DF; 300, 400, 401, 403, 441, 442, another 420 and an answer the STUN client cannot use (no algorithm, a bid down, no usable challenge) block until `reset()`. The waits, 440's families and the kept 5-tuples are the server's facts and survive `reset()`, but for one kept from a delete of what an Allocate may have made, which new credentials try again (each kept 5-tuple ends at its own time; the client keeps three).
- **Refresh** (section 8): a minute before expiry (halfway through a shorter lifetime); one unanswered goes again at once while the allocation lives, one refused leaves it to expire; 437 ends it (`Lost`). A dual allocation left with one family names it. `release()` deletes (437 to a delete is its success, section 8.3); `release_family()` deletes one family, its permissions and channels with it, never the other's (section 8.1).
- **Permissions and channels** (sections 9, 10 and 12): kept while the application wants them: CreatePermission a minute before the five minutes end, ChannelBind a minute before the ten, a wanted channel holding its peer's permission (which outlives no binding refresh: section 12.1's note). A refusal is reported and the entry no longer kept; a ChannelBind's 400 deletes the allocation for a fresh one (`OutOfSync`, section 12.3). An expired binding's number and peer stay quiet for five minutes (section 12's MUST); 437 to either request ends the allocation.
- **Data** (sections 11 and 12): a Send needs a relayed address of the peer's family and a live permission (section 11.1's MUST); a bound channel carries ChannelData unless DF is asked, which only a Send indication carries. Only the 5-tuple's datagrams are taken: a Data indication with XOR-PEER-ADDRESS from a peer whose permission the client believes live, then ICMP (section 11.6) or DATA, unknown comprehension-required attributes dropped; ChannelData on a channel bound or being bound, from a permitted peer (section 12.6).
- **Decisions.**
  1. What a request grants counts from its first send, never from the answer: the client never believes in a permission, a channel or an allocation the server has already dropped.
  2. A retransmission sends the stored request again byte for byte (`kTurnRequestBytes` per transaction), never sealed anew: Refresh, CreatePermission and ChannelBind run at once and a 438 to one changes the nonce the others carry.
  3. One address per CreatePermission, so a refusal names its peer; a channel's ChannelBind and its permission's CreatePermission both go out when it is bound.
  4. Data from a peer is taken while its permission or binding is being asked for: the server may relay as soon as it installs it, before its answer (section 12).
  5. A 300's ALTERNATE-SERVER blocks this client; following it is NET-REACH's redirection item, with DNS discovery.
  6. `on_permission` follows what the client believes of a wanted permission (2026-12-14, [session](../sessions/2026-12-14-net-reach-permission-lapse.md)): installed (code 0, Answered) when an answer, a CreatePermission's or a ChannelBind's, leaves it live and it was not; lapsed (code 0, Pending) when its lifetime passes unrefreshed, asked for again; a failure otherwise. An answer later than its request's lifetime reports nothing.
  7. Over a stream (2026-12-15, [session](../sessions/2026-12-15-net-reach-turn-client-stream.md); RFC 8489 section 6.2.2, RFC 8656 sections 3.1, 12.5 and 15, read 2026-12-15). `TurnClientConfig::stream` makes the 5-tuple a TCP or TLS-over-TCP connection: no request goes twice (Ti, 39.5 s, is its whole wait), ChannelData goes padded to four, nothing carries ECN, and the host hands in whole messages as `turn_frame` frames them, Not-ECT, so the per-datagram receive path is unchanged. The connection's end (`on_closed`: closed, reset, failed or never made) fails every transaction on it and ends the allocation `Closed` with nothing sent: the server ends it with the connection (S85 decision 10), and the next connection is another 5-tuple, so a 5-tuple kept for a failed delete (`SameTuple`) goes with it. A request unanswered for Ti ends everything the same way (`error()` TimedOut): TCP retransmits for the client and the server answers every request, so the connection does not work and the host resets it (section 6.2.2's RST); no delete then goes over it, and an Allocate on the same connection meets what the server still holds as 437, which the client already clears. `reset()` keeps the transport as it keeps the server.
  8. The connection under a stream client (2026-12-15, [session](../sessions/2026-12-15-net-reach-turn-stream.md); [turn_stream.hpp](../../engine/foundation/net/include/crd/net/turn_stream.hpp) `TurnStream`; RFC 8489 section 6.2.2, RFC 8656 sections 3.1, 12.5 and 15). One slot of a `StreamPoller` carries one client's 5-tuple: `open()` connects and what the client writes meanwhile waits for it, so the connection's making counts toward each request's Ti and a connection never made ends at Ti like any other (the owner resets it). Reading cuts the stream with `turn_frame` into whole messages that `next()` hands on in order; one longer than `receive_bytes` is read past by its known length, never a reason to close, and bytes no message begins with reset the connection (`Invalid`). Writing queues each message whole and padded to four, or not at all, so the server never reads part of one; a request has `requests` x `kTurnRequestBytes` kept for it past indications and ChannelData, which are dropped whole once only that room is left (a dropped request would end the allocation at Ti, since none goes twice), and a request that still finds no room ends the connection at once (`Refused`) instead of a 39.5 s wait. The server's end and a read error end the connection only after every whole message read before them is handed on (a message cut is dropped and counted); a write error ends it at once. The owner tells the client (`on_closed`) after its own call returns, never from inside `send()`, which the client calls from its callbacks. Room is asked for exactly while a write is blocked and reading while the buffer has room, so an ordinary turn changes no interest.
- **Proof** (2026-12-13, [session](../sessions/2026-12-13-net-reach-turn-client.md)). `test_turn.cpp` `[turn-client]` (11 cases), each against S85's server over a wire that queues every datagram with its delay: the allocation's lifetime from the first send, its refresh a minute early, a retransmission byte for byte beside a retry under a new nonce, three hours with the nonce renewed by 438 and the delete; SHA-256 against a server listing MD5 first (a STUN client following the list picks MD5 there); permissions kept for three hours, Send with ECN, Data from permitted peers only (forged indications for another peer, without XOR-PEER-ADDRESS or DATA, with an unknown required attribute dropped), a zero-byte DATA, ICMP; channels both ways, their refresh, DF never over ChannelData, and the quiet time; 486, 508 never resent, 508 with EVEN-PORT, 437 on three 5-tuples, 440, 401 and 403 blocking until reset, 420 retried without DONT-FRAGMENT; dual allocations, ADDRESS-ERROR-CODE 440 and 508, one family released and the refreshes naming the other; an unusable answer deleted; expiry, a refresh unanswered then answered, 437 from a restarted server, a ChannelBind's 400; two hours of data over four seeds of 20% loss, 10% duplication and 60 ms of jitter with nothing lost for good; only the 5-tuple's datagrams, the configuration's bounds and reservation tokens. 27 mutations, one per rule, each fail a case. `crd-fuzz-net-turn-client` (a hostile server's forged answers, data and datagrams beside an honest server over a wire the input drives): 282,000 libFuzzer executions in 488 s on linux-clang-fuzz, the corpus grown from 4 to 1,432, no finding; with the Data indication's permission check removed it fails in 13 executions, with 508 resent in 4. The net suite passes on win-debug (every `[net]` case: 1233, 8 skipped); `[turn]`, `[stun]` and ICE on linux-gcc-debug; `[turn]` and `[stun]` on linux-clang-tsan.

<a id="turn-host"></a>**S87. TURN's server on the host's sockets** (NET-REACH; threats T13 and T17; [turn_host.hpp](../../engine/foundation/net/include/crd/net/turn_host.hpp), [socket_poller.hpp](../../engine/foundation/net/include/crd/net/socket_poller.hpp); RFC 8656 sections 7.2, 13 and 14 and RFC 6056 section 3.3.1 read 2026-12-13, sections 3.1 and 15 on 2026-12-15). S85's server behind real sockets: a relay holds one socket per relayed address, far more than an I/O loop's `SocketSet` (four), so the host has a set of its own.

- **The ready set** (`ReadySet`, private to crd-net's sources). The stream host's readiness (S53: epoll, kqueue, a completion port with socket notifications or AFD's poll, the poll set where the host refuses both) moved out of `TcpPoller` into one owner of handle-level, level-triggered readiness over numbered tokens; `TcpPoller` keeps its slots and listener over it, and the Windows poll set's notes stay beside the sockets whose calls clear them (`NoteOf`).
- **The datagram set** (`DatagramPoller`, and `HostPoller`, which replaced `UdpPoller` on 2026-12-15): numbered slots of `UdpSocket`s over the ready set, read through `receive()` and waited on through `wait()` alone, never a ring or Registered I/O (buffers posted ahead for each relay would hold memory for every one). An error reads as readable: Linux's ICMP report is taken by the next receive, so a report never holds a slot ready.
- **The host** (`TurnServerHost`): listeners and relayed sockets are slots of one `HostPoller`, the relayed ones from a free stack; a listener's datagram goes to `on_client`, a relayed socket's to `on_peer`, and every ICMP error about a relayed datagram to `on_icmp` with the kernel's type and code (2026-12-14: relayed sockets ask for every report, `UdpOptions::icmp_reports`; before, Packet Too Big alone), its data the next hop's MTU for Fragmentation Needed or Packet Too Big (its IP and UDP headers added back to the report's payload) and 0 otherwise; the server relays only section 11.5's types toward a permitted peer. A listener's reports, about what the server sent its clients, go nowhere. Linux's sockets read them; Windows' and macOS' read none, so a host there relays no ICMP error (a Remaining item). What the server sends is staged per socket and sent when the socket changes or the stage fills; a datagram the host cannot take now is dropped and counted. `poll()` serves the slots a wait found readable, runs the server's timers and flushes; `wait()` and `run()` as the I/O loop's.
- **Decisions.**
  1. A relayed port is drawn from the CSPRNG in `first_port` to `last_port` (49152 to 65535 by default, section 7.2; never below 1024) and drawn again while the host holds it, RFC 6056's Algorithm 2, at most `port_draws` (64) times before the Allocate meets 508: an exhausted range costs a bounded number of binds, where the RFC's count is the whole range. A port the host keeps from applications (Windows' excluded port ranges, `Permission`) is drawn again too, proven on Linux in a namespace whose privileged ports reach 1100, bound by a thread without CAP_NET_BIND_SERVICE (2026-12-13). Not Algorithm 1's walk on from one draw: Windows keeps such ranges in blocks of a hundred ports (this host holds fifteen between 50000 and 61910), and a walk of 64 from a draw inside one met nothing else, failing an Allocate in about one run in three. EVEN-PORT draws even ports; its R binds N + 1 beside N, both or neither.
  2. DF (section 14): a relayed socket sends with DF only for a Send carrying DONT-FRAGMENT, switched per socket when the wanted state changes (`UdpSocket::forbid_fragments`), and otherwise allows fragmentation (IPv4's DF clear, section 14's alternate taking the incoming DF as 0 since a socket reports none); listeners allow it too. A host that cannot switch it (macOS until MAC.1) serves without DONT-FRAGMENT, answering it 420.
  3. Section 13 (read 2026-12-13): DONT-FRAGMENT sets DF in IPv4-to-IPv4 relaying alone; a translation between the families or IPv6 to IPv6 ignores it (`TurnServer::on_send`, fixed here). TTL, hop limit, traffic class and the flow label take the host's defaults, section 13's alternate behaviour, as user-space sockets set them; IPv6's fragmentation follows the host's default.
  4. The host is its own executor beside any I/O loop: a relay serves no QUIC, so it neither shares a loop's sockets nor its turn.
  5. Trains (2026-12-14, [session](../sessions/2026-12-14-tsan-permute-segv-and-turn-trains.md)). Every socket asks for coalesced receives (`TurnHostConfig::coalesce_receive`, UDP GRO or URO) and reads them into `train_slots` slots of `kMaxTrainBytes`, each train split in place by the helper IoLoop uses (`detail::split_train`), so a client's or a peer's segmented send reaches the server whole instead of being segmented on the sender's time. A readable socket's turn counts datagrams, not receives (`batch` times `batches_per_poll`, IoLoop's rule), so a sender that does not segment keeps its share. The send stage holds two of the host's longest trains end to end (128 datagrams in 144 KiB, where `batch` slots of `slot_bytes` held 2 MiB by default), so a train read whole leaves in one segmented send.
  6. The poller is injected (2026-12-14, [session](../sessions/2026-12-14-net-reach-turn-host-injected-poller.md)). `TurnServerHost` takes any `DatagramPoller` (NET-SIM's virtual sockets, a test's), listener i in slot i and the relays after; with none it makes its own `HostPoller`. It closes every slot it opened when it ends, a refused listener's earlier ones too, and never destroys an injected poller. DF goes through the seam too (`DatagramSocket::forbid_fragments`, refused by default), and the host asks it of a relayed socket it opens and closes at construction instead of a kernel socket of its own. A switch a socket refuses later drops a datagram whose Send asked DF (never sent fragmentable; counted in `send_dropped`) and sends one that did not with DF still set. Every relayed socket is asked to allow fragmentation as it opens, on a host that switches DF or not (before, only where the probe passed, so a host without DONT-FRAGMENT relayed with the DF its sockets opened with); one that refuses is recorded as keeping DF, so a Send asking DF needs no switch and is not dropped.
  7. TURN over TCP (2026-12-15, [session](../sessions/2026-12-15-net-reach-turn-tcp-listeners.md); RFC 8656 sections 3.1 and 15). One wait covers every kind of socket: `SocketPoller` adds stream listeners and stream slots to the `DatagramPoller` seam and a wait whose reports name their kind (`SocketReady`), and `HostPoller` (the host's UDP and TCP) keeps the datagram slots, the stream slots and the listeners as token ranges of one ready set, the Windows poll set's notes found by range; two pollers cannot share one wait (a completion port nests in nothing, and an injected poller has no handle), so NET-SIM's virtual sockets implement the one seam. `TurnHostConfig::tcp_listeners` (up to eight) are its listeners; each connection is a 5-tuple of its own, the server's listener `kTurnMaxListeners` + its slot (so at most `kTurnMaxConnections`, 65,528, at once, and `to_client` finds the connection with no table), its messages framed by `turn_frame` and handed on Not-ECT (section 15: TCP carries no ECN to relay). Bounds, every buffer from the allocator at construction (`stream_message_bytes` + `stream_send_bytes` a connection, 36 KiB by default): a message longer than `stream_message_bytes` is read past by its known length and dropped (`stream_oversize`), never a reason to close; a first byte no message has closes the connection with a reset (`stream_invalid`); a connection without an allocation for `stream_setup_ns` (30 s, from its accept or its allocation's end, which `on_ended` reports by the 5-tuple `TurnUsage` now carries) or inside one unfinished message for `stream_frame_ns` (10 s) is reset (`stream_timeouts`); with every slot held, one spare slot accepts a connection only to reset it, so its client learns at once (`stream_refused`); a listener whose accept fails for a reason of the host's (no descriptor) rests 100 ms instead of ending every wait at once. What the server writes a client is queued whole, padded to four, and written at the turn's end or when the socket is writable; a message is dropped whole when it does not fit (`stream_dropped`), and relayed data is queued only while `kTurnStreamAnswerBytes` (4 KiB, above the longest answer the server writes) stay free beside it, while a connection is read only while they do, so a request read always has room for its answer: a stream client never retransmits (RFC 8489 section 6.2.2), so a dropped answer would cost it Ti. A connection's close (the client's FIN after what was queued for it, a reset, a failed write, a bound) ends its allocation (`TurnServer::on_closed`, S85 decision 10) before its slot is free again, so a reconnect from the same address and port starts with none.
  8. A connection's stream stays whole and its turn stays bounded (2026-12-15, [session](../sessions/2026-12-15-net-reach-turn-stream-fuzz.md)). After the client's end, the whole messages it sent are still handed on within the turns' budgets. A stream that reports its end with its last bytes (`StreamResult` allows it) loses none. The connection ends with a FIN only once its socket took all that was queued for it, at the client's end and as the host goes. Bytes left (a message cut where the socket stopped taking, or whole ones it never took) end it with a reset, so a client never reads a FIN as the end of a cut message or of what the server wrote (at the client's end only past `stream_drain_ns` since decision 10). Before, the host closed every connection with a FIN as it went, without writing first, and after the client's end whatever its socket had taken. Room is asked for only while a write left bytes (SocketPoller's contract), since what a turn queues is written at its end; before, each answered request cost two interest changes. A connection hands on `batch` x `batches_per_poll` messages a turn however often it is served; before, one served for its waiting messages and again as readable got two budgets. `crd-fuzz-net-turn-host` drives the streams through the scripted poller's connections and listeners.
  9. No host spins on a connection's end (2026-12-15, [session](../sessions/2026-12-15-net-reach-stream-no-spin.md)). A ready-set host tells a socket the peer's end only while it asks to read, as readable, and an error as every interest it holds, on every host: epoll asks `EPOLLRDHUP` with a read and kqueue reads the end through its read filter, but Windows reports a hang-up whatever a socket asks (`WSAPoll` POLLHUP alone, AFD's DISCONNECT, a notification's HANGUP; a reset is POLLERR, ABORT or ERR beside it, build 26300). So socket notifications register HANGUP with a read alone, AFD's poll asks DISCONNECT with a read alone, and the poll set reports a hang-up alone to a reader only, keeps it owed for a reader after a read (no recv signals it again), and while a look sees one no entry reads sleeps on its event (a reset or room sets it) instead of in `WSAPoll`, which would end at once. One socket's wait (`StreamSocket::wait`) takes the same rule, waiting for room alone in `select()` where it waits in `WSAPoll`. Before, a connection that waited for room alone (the TURN host's, the QMux host's) after its client's FIN woke every wait at once on all three Windows hosts, until the client read: a spin a client could start at will. The scripted poller now reports an end while asked to read whether read or not, as a socket does, and names a stream or listener the last two waits reported unchanged and still unchanged (`spinning()`), which `crd-fuzz-net-turn-host` checks after two turns in a row that leave the host asleep (one asleep turn may leave bytes a spent budget did not read, which the next turn's budget reads).
  10. A client's end drains what it is owed, within a bound (2026-12-15, [session](../sessions/2026-12-15-net-reach-stream-drain.md)). A client that half-closes (its FIN) still reads, so the answers and data the host holds for it, and the requests it sent whole that wait for an answer's room, are owed it: from the end's read the connection has `stream_drain_ns` (10 s by default, the frame bound's order) to hand on its whole messages and have its socket take all it holds, asking for room alone. Once no whole message waits, its allocation ends (`TurnServer::on_closed`), so no peer's data queued after the end holds the FIN back, and a message the end cut is dropped, running no frame bound. It ends with a FIN the moment its socket took the last byte (in the turn's writes, as room comes, or at the turn's end), and with a reset at the bound however little was taken, never a FIN after part of a message; the setup bound still runs for a connection without an allocation. Before, decision 8 reset it at the end whenever its socket had not yet taken all: a client that half-closed after its last request lost the answers in flight. The bound counts from the end and is never extended by progress, so a slow reader holds its slot `stream_drain_ns` at most. `crd-fuzz-net-turn-host` checks that a connection of whole requests is reset after its end only at that bound or its setup bound, and that none outlives it.
  11. One source cannot hold every connection slot (2026-12-15, [session](../sessions/2026-12-15-net-reach-source-setups.md); threat T13). Before, any one address could open `connections` connections and hold each for `stream_setup_ns` (30 s) without an allocation, so one client starved every other of TCP. A connection now counts against its source from its accept to its first allocation or its close; with `source_setups` (16) counted, the next is accepted only to be reset (`source_refused`), its slot free again. A source is its address's prefix, `source_ipv4_bits` (/32) and `source_ipv6_bits` (/64, admission S3's: one IPv6 subscriber holds a /64), an IPv4-mapped address taken as the IPv4 address it carries; the counts live in a `ConnectionIdTable` (S2's keyed table, the prefix's 4 or 16 bytes its key, the count its value) of `connections` entries from the allocator at start, so a turn allocates nothing and a source cannot aim its prefixes at one probe run. Decision 12 counts a connection again when its allocation ends. Many clients behind one NAT are refused only while 16 of them are between their accept and their Allocate's success, a round trip or two each.
  12. A connection counts again when its allocation ends (2026-12-15, [session](../sessions/2026-12-15-net-reach-source-recount.md); threat T13). Under decision 11 a source with credentials that allocated and released on each connection in turn kept them all off the count, each for another `stream_setup_ns`; `user_allocations` bounds its allocations at once, not its connections. Now an allocation's end (a delete, an expiry) marks its connection, and at that turn's end, once what the server answered is queued, the connection counts against its source again; one whose source then holds `source_setups` closes there (`source_closed`), with a FIN when its socket took all it holds (the delete's answer) and a reset otherwise, as one more connection from that source would be refused. The count waits for the turn's end because the server ends an allocation inside its own callbacks (a Refresh of lifetime 0 within `on_client`): closing there would cut the answer and the connection under the message loop, and a Refresh followed by an Allocate in one read never counts. A drain ends the connection's allocation from inside the host, so it counts there instead: a connection that holds its slot after its client's end, its socket not yet having taken all it holds, counts against its source until it closes, and past the cap it closes at once, as above. So allocating and then releasing, letting it expire or ending the connection holds no more slots than never allocating; a credentialed source ending each connection with its answers unread would otherwise hold every slot `stream_drain_ns` (10 s) at a time.
- **Proof** (2026-12-13, [session](../sessions/2026-12-13-net-reach-turn-host.md)). `test_udp_poller.cpp` (since 2026-12-15 `test_socket_poller.cpp`, with three `[socket-poller]` cases and six TCP `[turn-host]` cases beside: [session](../sessions/2026-12-15-net-reach-turn-tcp-listeners.md)) `[udp-poller]` (6 cases: the readable 4 of 256, level-triggered; four reports a wait starving none of 40; a closed slot; the wait's time; Linux's ICMP report never spinning; the bounds) and `test_turn_host.cpp` `[turn-host]` (7 cases: S86's client over loopback sockets, Send, Data and ChannelData both ways, the delete freeing the port; 32 draws over 1,024 ports scattered, even ports and the pair with its token; a held one-port range's 64 draws and 508, a two-port range's free port every time, then the freed one; DF switched per Send; IPv6 relays, a dual allocation, an advertised address and two listeners, DONT-FRAGMENT ignored from IPv4 to IPv6 and from IPv6 to IPv4; expiry and the host's end freeing ports; the bounds and every allocation refused, nothing left behind), on win-debug in all three ready-set arms (best, AFD, poll set; both arms' CTests five times over), linux-gcc-debug and linux-clang-tsan; `[.netns]`: 1400 bytes over a 1280-byte hop fragment without DONT-FRAGMENT, and with it the router's Fragmentation Needed reaches the client as ICMP 3/4 with MTU 1280. Eleven mutations, one per rule: nine fail a case, two survive, the poll set's note cleared by a receive (it saves a look, never a report) and a refused port drawn again (no test host keeps a range from applications on demand). Section 13's DF rule: `[turn]`'s dual and IPv6-client cases, and `crd-fuzz-net-turn`'s new oracle (DF to IPv4 peers alone; 292,282 executions in 400 s, no finding), though 200,235 executions of the server without the rule did not reach a Send to an IPv6 peer; `crd-fuzz-net-turn-client`: 244,647 executions, no finding. Every ICMP error (2026-12-14, [session](../sessions/2026-12-14-net-reach-relayed-icmp.md)): `[udp]`'s loopback case (a closed port's 3/3 and 1/4 quoted whole, a datagram in a report's slot no report, 80 reports read 64 a call beside the datagram behind them) and `[turn-host]`'s (both reach the client, data 0); `[.netns]`, both families, the far host's closed port, the router's prohibited (3/13, 1/1) and unreachable (3/1, 1/0) routes and a loop's Time Exceeded (11/0, 3/0) read by an asking socket and dropped by a plain one, the host's own oversized send dropped, and all four relayed to a client; `crd-fuzz-net-turn`'s new oracle (only section 11.5's types relayed, data the MTU for Packet Too Big alone) and seed `icmp-errors`; a forged ICMPv6 error of type 0 reaches no client and one of type 1 does. Eight mutants each fail a case or the corpus.

<a id="ice-sdp"></a>**S88. ICE's SDP attributes** (NET-REACH; threat T13; [ice_sdp.hpp](../../engine/foundation/net/include/crd/net/ice_sdp.hpp); RFC 8839 sections 5.1 and 5.4 and RFC 8840 sections 4.4, 8.1 and 9.2 read 2026-12-13). The text a signalling channel carries between Cerid's agent and any other: `read_ice_attribute` takes one line, with or without "a=" and its CRLF or LF, and says what it is (a candidate, one to leave out, end-of-candidates, a fragment, a password, another attribute, or malformed); `write_ice_candidate` writes the agent's candidates. Sans I/O and allocation-free; what the reader returns points into its text.

- **Reading.** Section 5.1's grammar field by field on single spaces (at most 64 fields), its ranges (component 1 to 256, priority 1 to 2^31 - 1, a port of at most five digits to 65535, 1 to 32 ice-chars of foundation) and RFC 5234's case-insensitive literals (Chrome writes "udp"); "a=" and "end-of-candidates" are case-sensitive (RFC 8840's %s). Extensions are token and VCHAR pairs, checked and left. "raddr" and "rport" are diagnostic: a name in raddr leaves `related` unspecified.
- **Writing.** RFC 5952 addresses without a zone, "UDP", and raddr and rport on every type but host (section 5.1's MUST): the base given, or section 5.1's privacy form (0.0.0.0 or ::, port 9) for a concealed base. `kIceMaxCandidateText` (175) bounds every text; a candidate the reader would not take back writes nothing.
- **Decisions.**
  1. Left out (`Ignored`), once the line is well-formed: a transport other than UDP (RFC 6544's TCP), a candidate type the agent does not know, an address that is a name (section 5.1 has the agent ignore FQDNs, so mDNS's ".local" names are never resolved here), and the unspecified address.
  2. A zone is the sender's own numbering: the reader refuses one and the writer leaves it out.
  3. RFC 8840 section 4.4's own example address (200a0b:12f0::1) is no IPv6 address; it reads as malformed and is a fuzz seed.
- **Proof** (2026-12-13, [session](../sessions/2026-12-13-net-reach-ice-sdp.md)). `test_ice_sdp.cpp` `[ice-sdp]` (6 cases, 389 assertions): Chrome's, libnice's and libjuice's lines; every candidate left out; 30 malformed lines, one per rule, and the 64-field bound; credentials' lengths and characters, end-of-candidates' case and value; the writer's forms, refusals, every truncation and its round trip; credentials and a candidate read from text into `IceAgent`, which checks the pair. `crd-fuzz-net-ice-sdp`: 13,831,146 and 6,026,714 libFuzzer executions, no finding.

<a id="ice-relay"></a>**S89. ICE's relayed candidates** (NET-REACH; threats T13 and T17; [ice_relay.hpp](../../engine/foundation/net/include/crd/net/ice_relay.hpp); RFC 8445 sections 5.1.1.2, 7.2.1, 7.3.1.2, 8.3 and 14, and RFC 8656 sections 7.2 and 9's note, read 2026-12-13). `IceRelay` holds one S86 `TurnClient` from each host candidate to each TURN server of its family (at most eight a relay), shared by the host's sessions (decision 3), sans I/O like `IceAgent` and `IceGatherer`: datagrams and times in, datagrams to the servers out through `IceRelayOutput`, candidates found and lost through `next()`.

- **Gathering** (section 5.1.1.2). Each first Allocate is a new transaction of the Ta of a session waiting for it (the `IcePacer` its agent and gatherer share, joined to the host's floor), and so is every retry after a recoverable error while that session stays (section 5.1.1.2; decisions 3 and 5). An allocation's relayed addresses are relayed candidates (preferences unique among them, two an allocation, a dual allocation's IPv6 one after its IPv4 one), each reported with the Allocate's mapped address as its related address (RFC 8839 section 5.1's rel-addr, for `write_ice_candidate`); a relayed address equal to a host candidate is discarded; its XOR-MAPPED-ADDRESS goes to the gatherer as a report from that server, so it is a server-reflexive candidate under the gatherer's preferences (`on_observed_address`). A server that lacks the resources (486, 508) is asked for the mapping by a Binding request instead (`IceGatherer::add_binding`). `done()` holds until every first Allocate ended and every candidate was taken.
- **Permissions** (section 7.2.1). `IceAgent` asks `IcePermits` (`IceConfig::permits`) before a check from a relayed base: an absent permission is asked in that check's Ta slot and the check goes in a later slot once it is granted; a pair whose permission is in flight is neither checked nor counted as ready (no busy loop, no Ta spent); a refused one fails its pairs at once. The relay holds the union of its sessions' permissions until every session settles (decision 3), and sends toward no peer a session did not ask for.
- **Data** (section 7.3.1.2). A peer's datagram the server relays comes out of `on_datagram` as if it arrived on the relayed base from the peer, its bytes pointing into the datagram given (no copy), taken back after the client returns so the agent's answer never re-enters it. `send()` sends from a relayed base through the allocation; an answer to a check that arrived after the server installed a permission and before its success reached the client is held (the latest, at most 1200 bytes) and sent on the grant.
- **Completion and loss** (section 8.3.1). A session's `complete()` binds a channel from a selected relayed base to the remote (channels deferred until then, section 7.2.1); `release_ns` (3 s) later the session is settled, and once every session is, each allocation no settled session selected is deleted and a selected one keeps its sessions' remotes' permissions alone. An allocation that expires, meets 437 or is released, and every allocation of a host address that leaves (`lose_base`), has its relayed candidates told Lost to each session that was told them, for `IceAgent::lose_base`.
- **Decisions.**
  1. NAT keepalives belong to the TURN client (section 9's note: NATs forget a UDP binding long before a refresh): a Binding indication whenever nothing else went to the server for `TurnClientConfig::keepalive_ns` (15 s, RFC 8445's Tr; 0 for none, at least 1 s), taken silently by S85's server (`keepalives`).
  2. The client's belief stays section 11.1's: a permission is live only once answered. The answer a peer's early check needs is held rather than inferring the permission from the relayed request, which would believe in a permission the server may have dropped (decision S86.1).
  3. One relay per host, its allocations shared by the host's sessions (2026-12-13, superseding "a session's relay is its own"): RFC 8656 section 7.2 makes one allocation per 5-tuple, so a second session's Allocate from a socket the sessions share would meet 437 (S85's server answers it so). A session is a user (`join`, `leave`, `next`, `done` and `complete` take its number): an allocation already made is its candidates at once, with no Allocate and no Ta; one it waits for is made at the Ta of a user waiting for it (the starter), whose Ta also pays its retries while it stays (the relay's own Ta on the host's floor after); one that ended is made again for a user joining, once a delete on the wire is answered. Candidates are told level-triggered (each user's told addresses against the allocation's epoch), so one lost before a user looked is never told. Permissions are the union of what the users asked; channels are bound per selecting user and unbound when no user selects that peer. Section 8.3.1 waits for every joined user to settle (complete plus `release_ns`): then each allocation no settled user selected is deleted and a selected one keeps its users' remotes' permissions alone. An ICE restart's next generation is another user of the same allocations, so the previous generation's channel survives the move. The relay sends only toward a peer some user asked for: a permission the users dropped may stay installed at the server until it expires, but `send()` refuses it (libFuzzer, 2026-12-13). An allocation keeps the credentials it was made with (section 7.2: a refresh carries the same username); new ones apply to allocations made after.
  4. Completion ends the allocations still waiting for Ta, and the channel it binds records its peer's permission, so `permission()` and `send()` agree; an allocation that ended (its base lost included) takes its late answers without handing them to its client, which sends nothing more (all three found by libFuzzer, 2026-12-13).
  5. Every new transaction a `TurnClient` starts asks `TurnClientOutput::pace` first (2026-12-13): a retry (after 401, 438, a 5xx, section 7.4's 420, or no answer) as `TurnPace::Retry`, anything else (an asked request, a refresh, a delete, completion's ChannelBind) as `TurnPace::New`. Refused, it waits in its transaction slot, unsent and matching no answer, until `pace_at_ns`; retransmissions never ask. `IceRelay` answers a retry from the session's Ta and the host's floor, anything else from the floor alone (as consent), and the request its own call paid for (a first Allocate after its Ta claim, a permission in the check's slot IceAgent claimed) from that claim, so no slot carries two transactions. An Allocate held after its challenge or 420 never reached an allocation, so a release then deletes nothing. A client outside ICE keeps the default: every transaction at once.
  6. A selected pair's channel is asked for again while the pair stays selected on that allocation (2026-12-14, [session](../sessions/2026-12-14-net-reach-channel-rebind.md)): `TurnClient` reports a refused ChannelBind and keeps the entry no longer (S86), so `IceRelay` times it (RFC 8656 sections 12.2 and 12.3 name 400, 403 and 508; RFC 8489 section 6.3.4 the 5xx): 403 (the server's policy for that peer) and 420 (a server without channels) stand for the allocation; 508, a 5xx after its four resends and a challenge that never passed ask again after section 7.4's minute (`TurnClient::kServerWaitNs`), as do a completion's bind that found no number free (every one in use or in section 12's quiet time) and one whose binding's refresh was refused; 400 and 437 keep their ends (a fresh allocation, or none), and an unanswered request the client retries itself. State drives it, not the event: a user selects the pair while it is joined, its completion chose that relay and the relay's epoch is the one it chose (a later allocation of the relay is not the pair's), and each time the relay's timers run it binds every selecting user whose time came, so a leave or a restart's other pair asks nothing more, and two users on one pair ask once (the second's `bind()` finds the binding wanted). The refusal arrives inside the client's call, which carries no time, so it is recorded and timed by the next `rebind()`, which `timers()` runs before the client's own after every call into the client but a peer's data (a refusal comes only with an answer, through `on_datagram`). A peer's data refuses, grants and retimes nothing, so the relayed path's received datagrams run no timers and `poll` runs them at `due_ns`: running them after each held a relaying receiver's end 7.1% and 8.2% lower in MiB per CPU-second (2026-12-14, [session](../sessions/2026-12-14-net-reach-server-relays-board.md)). Meanwhile the data goes as Send indications, under the permission ICE asked for the pair, which the relay keeps refreshed while the pair is selected.
  7. A base whose socket closed is removed from the relay (2026-12-14, [session](../sessions/2026-12-14-net-reach-freed-relay-entries.md)): `IceHost` calls `IceRelay::remove_base` when the loop reports the slot Closed (S84 decision 9's reclaim, or the application's close), the one point a base is gone for good (`restore_base` needs the same socket). The base is lost if it was not, forgotten, and its entries freed in place (client, held answer and permissions table released, nothing sent: the 5-tuple is gone and what its server holds expires there); every user that selected a pair on them is left with none, so no leave, prune or channel touches the freed entry. Entries never move: an entry's index is its relayed sockets' numbers, its users' owed bit, epoch and told slots, and its candidates' preference, so a later base takes a free entry in place (a new one only when none is free), once no user is still owed its old candidates' loss (`next()` names their server, kept), and the entry's epoch carries on, so no user's epoch or selection matches the next allocation in it. Before this, entries stayed until the relay ended: under address churn the eight filled and every later base went unrelayed without a count, and the same address and port back (a fixed-port socket reopened) was refused as known. `add_base` now returns false when a server of the base's family found no entry, which the host counts (`relay_bases_refused`). An allocation made anew in an entry a session already held a candidate of (a freed entry, or one expired or lost and made again) carries the entry's preference, which that session's agent still holds for the lost candidate, so the agent refused it: the host lowers a relayed candidate's preference by `kIceRelayedSockets` until it is free in that session (RFC 8445 section 5.1.2.1), as a gained base's is (`free_preference`). A base back on its old 5-tuple meets the allocation its server still holds with 437, deleted under the relay's credentials and made anew (S86, fb3a2ed51).
  8. A server over a stream (2026-12-15, [session](../sessions/2026-12-15-net-reach-ice-relay-streams.md); RFC 8656 sections 3.1 and 5.1.1.2, RFC 8489 section 6.2.2): a `TurnClientConfig::stream` server's allocation from each base is carried on a connection of its own, one connection per allocation. The relay hands its messages, whole and unpadded, to `IceRelayOutput::to_stream` under the entry's number (below `kIceMaxRelays`), and the owner makes the connection from the base's address at the entry's first message, pads what it writes and hands each whole message the server sends to `on_stream`; a datagram from the server's address on the base's UDP socket is never the stream allocation's (the same server may also be configured over UDP), and `allocated_on` names no stream allocation, whose channel data never comes over UDP. The connection ends with the allocation: when the client goes idle the relay calls `end_stream`, a reset after a request unanswered for Ti (the connection does not work) and a FIN after any other end (deleted, expired, lost, refused), and the next allocation of the entry opens a new connection, a new 5-tuple: the relay also tells the idle client the connection closed, clearing any 5-tuple it kept (a refused delete keeps one over UDP), since the server ended what the connection carried. The owner's report of the connection's end (`on_stream_closed`: the server's end, a reset, a connect never made) ends the allocation (`TurnClient::on_closed`), its candidates lost, with no `end_stream` back; a base lost or closed resets its connections, and its return allocates anew on a new connection, never resuming by a refresh (the server ended the allocation with the old connection, S85 decision 10). The allocation's mapped address is the connection's mapping, so it is never a server-reflexive candidate, and a server without the resources (486, 508) is asked for no Binding instead. `IceHost` carries the connections (S91 decision 7).
- **Proof** (2026-12-13, [session](../sessions/2026-12-13-net-reach-ice-relay.md); pacing, [session](../sessions/2026-12-13-net-reach-turn-retries-paced.md)). `test_ice.cpp` `[ice-relay]` (11 cases) over the simulated NATs with S85's server: all 16 NAT class pairs complete, through the relay exactly where no direct path exists and with every first Allocate, CreatePermission and check a Ta apart; a 403 fails the relayed pairs within 5 s; 486 falls back to a Binding; completion binds the channel and deletes the rest; the keepalive holds a NAT with a 30 s timeout past a minute (none fails); a lost host address fails a session selected on its relayed base; eight seeds of 10% loss, 10% duplication and 40 ms jitter complete, holding answers; a relayed address equal to a host is discarded; a dual allocation's two candidates, their related address and raddr, and an IPv6 peer's permission, send and data on the IPv6 one alone; the bounds. `test_turn.cpp` adds the keepalive case. 16 mutations, one per rule: all fail a case. `crd-fuzz-net-ice-relay` (an honest server over a wire the input drives, bases lost, permissions, sends, completion, release, hostile datagrams) and `crd-fuzz-net-turn-client`; numbers in the session. Decision 5: `[turn-client]`'s pacing case (a challenge's, a stale nonce's, a 500's, a 420's and an unanswered request's retry each in a Ta slot of its own, a refresh and requests asked together on the floor, a release while the challenged Allocate waits deleting nothing), `[ice-relay]` counting every TURN request against Ta and a host floor over all 16 NAT pairs and two allocations' completion and release, a held answer made deterministic, and the oracles of `crd-fuzz-net-turn-client` (each new transaction leaves only on a grant; a permission or channel is believed only for a peer a request named) and `crd-fuzz-net-ice-relay`. Decision 3 ([session](../sessions/2026-12-13-net-reach-shared-allocations.md)): three sessions on one socket make one allocation (no 437), each told its candidate (a late joiner at once, with no Allocate and no Ta), each completing with its own peer; the union of permissions held while one still checks, its selecting sessions' remotes alone once all settle; a leaver's channel expiring while the other's stays refreshed past 11 minutes; deleted when the last selecting session leaves, made again for one joining while the delete is on the wire, and a session looking late told the old candidate lost before the new one; a restart's next generation keeping the shared channel after the previous leaves; a starter leaving while its retry waits handing it to the relay's own Ta; a base lost under an Allocate in flight; a 486's wait refusing a late joiner's try at once. `crd-fuzz-net-ice-relay` runs two users that join, leave and complete, each event held per user.

<a id="ice-lite"></a>**S90. ICE lite** (NET-REACH; threats T13 and T17; [ice.hpp](../../engine/foundation/net/include/crd/net/ice.hpp), [ice_sdp.hpp](../../engine/foundation/net/include/crd/net/ice_sdp.hpp), `reach.ice`; RFC 8445 sections 2.5, 5.2, 6.1.1, 6.2, 7.3, 7.3.2, 8.2, 8.3.2, 9 and 12.1.1, RFC 8839 sections 4.2.1.4, 4.4.1.3, 4.4.2.2, 5.2 and 5.3, RFC 6724 sections 2.1, 3 and 6, read 2026-12-13). A public server's agent (`IceConfig::lite`): the same `IceAgent`, no second one, with no checklist, no check, no consent request and no Ta spent.

- **Candidates** (section 5.2). Host candidates alone, at most one per IP address; their priorities stay section 5.1.2.1's unique ones from `ice_host_candidates` (RFC 8421's order refines RFC 6724's precedence, which section 5.2 suggests as the local preference but which two addresses of one family share, against the MUST of unique priorities).
- **Roles** (section 6.1.1). Facing a full peer the lite agent is controlled and the full one controlling, whatever `IceConfig::role` says; two lite agents keep the signalled roles. A lite agent repairs no role conflict (section 7.3.1.1 is a full agent's); a full agent facing a lite one answers a conflicting request with 487 and fails a pair a 487 answers rather than give up control. `IceHost::restart` lets a generation's role change exactly when either side changed between full and lite (section 9).
- **Requests** (sections 7.3 and 7.3.2). Judged and answered as a full agent does, before the peer's credentials if need be; nothing is learnt from a plain check. A request of the session with USE-CANDIDATE and ICE-CONTROLLING makes its pair, from the base it arrived on to its source (peer reflexive when unknown), the one valid, nominated and selected pair: the agent completes. Three seconds later only the selected base answers (section 8.3.2 allows it at once).
- **Two lite agents** (sections 6.2 and 8.2). Once both sides' candidates are in, the pairs of one family: none fails the session (`NoPath`), one completes both, several are decided by the controlling agent with RFC 6724's destination rules 2, 5, 6, 8 and 9 (`rfc6724_before`), which it signals as RFC 8839's remote-candidates (`write_ice_remote_candidates`); the controlled agent completes on `conclude()` with them, as does a controlling agent that lost glare, taking the controlled role.
- **SDP.** `read_ice_attribute` reads "ice-lite" (`IceSdpKind::Lite`, no value) and "remote-candidates" (component 1's address in `chosen`; a triple per component, each once, component 1 required; a name or the unspecified address `Ignored`).
- **Decisions.**
  1. One agent, two modes: lite shares the judge, the answer, the tables, the release and `lose_base` with the full agent; only pairing, checks and consent requests are off.
  2. The first nomination selects for good. A lite agent never proves return routability, so a later nomination (an RFC 5245 aggressive peer's, or a replayed request from a spoofed source, T13) changes nothing; RFC 8445's controlling agent nominates once (section 8.1.1). A peer that settles on a later nomination than its first leaves the lite side on the first, which then lapses (decision 3): the interop runs against libjuice and libwebrtc check that their controlling agents nominate once.
  3. Consent: a lite agent obtains none (RFC 7675 section 1), but the full peer's own consent requests on the selected pair, authenticated, prove it still checks that pair; 30 s without one (`IceTimers::consent_expiry_ns`) fails the session with `ConsentExpired`, and one after that restores nothing (RFC 7675 section 5.1), so a server stops sending to a peer gone silent. STUN carries no replay protection, so an on-path attacker replaying the peer's requests can hold the selected pair; what goes toward it is bounded by QUIC, which sends on a path only once it is validated and within the anti-amplification limit before (RFC 9000 sections 8 and 9).
  4. Two lite agents send nothing, so no consent exists between them: the selected pair is granted for the session's life, and QUIC's idle timeout ends a dead path.
  5. A nomination before the peer's credentials counts (section 7.3: the request is authenticated by this agent's own password, which only the signalled peer holds; forking is not a Cerid case, decision S81.1).
- **Proof** (2026-12-13, [session](../sessions/2026-12-13-net-reach-ice-lite.md)). `test_ice.cpp` `[ice-lite]`: a full agent behind each NAT class and none completing with a public lite agent that sends no request and claims no Ta (a symmetric mapping learnt as peer reflexive), consent kept a minute by the full agent's checks; 32 seeds of 10% loss, 10% duplication and 40 ms jitter; section 5.2's refusals, no pairing, no NoPath; the first nomination's pair, nominations from a controlled peer or another fragment refused, a later nomination ignored, consent renewed only on the selected pair and lapsing exactly 30 s after, the release; a nomination before credentials, a lost base; 487 kept and sent by a full agent facing a lite one; two lite agents with one pair, dual stack by remote-candidates, RFC 6724 rules 6 and 9, glare, no pair. `test_ice_host.cpp`: a lite host on the I/O loop through a NAT, its grant held 40 s by the full host's consent, a restart from lite to full taking section 6.1.1's roles and a same-kind role change refused. `test_quic_client.cpp` `[ice-host]`: over real loopback sockets, a lite server's session completing, a QUIC connection guarded on both hosts echoing beside the client's consent checks, and each side's removal stopping its sends, as with a full server. A request on the selected pair at the expiry restores nothing. `test_ice_sdp.cpp`: both attributes, 16 malformed lines, the writer's truncations and round trip. Mutations: 30 of 30 fail a case. Fuzz oracles: `crd-fuzz-net-ice` (a lite A sends nothing, claims no Ta, completes only on an answered USE-CANDIDATE and ICE-CONTROLLING request and keeps that pair; 573,170 libFuzzer executions, no finding; its working corpus fails three of the mutations, and a seed renominating over the other base the fourth) and `crd-fuzz-net-ice-sdp` (remote-candidates read and written back; 18,527,090 executions, no finding). Cost: the guarded loopback board (64 sessions, linux-gcc-release) within the two-run 2% rule of ce9d9a237, numbers in the session.

<a id="ice-turn-host"></a>**S91. TURN on the host's sockets** (NET-REACH; threats T13 and T17; [ice_host.hpp](../../engine/foundation/net/include/crd/net/ice_host.hpp), [io_loop.hpp](../../engine/foundation/net/include/crd/net/io_loop.hpp); RFC 9443 section 3 read 2026-12-07 for S83; RFC 8445 sections 5.1.1.2, 7.2.1 and 8.3.1 and RFC 8656 sections 7.2 and 12 read 2026-12-13). S89's relay driven by S83's `IceHost` on the I/O loop's shared sockets.

- **The relay.** `IceHostConfig::relay` names the TURN servers; the host makes one `IceRelay` from its allocator over its bases (each open socket at construction, each slot it takes up for a gained address), every full and running session a user under its own index (`add` joins (one already completed or failed never would complete or leave, so it takes none), completion `complete()`s on the selected pair, failure and `remove` leave, `remove` at the time of the loop's clock, `IceHostConfig::clock`, what leaving sends claiming the floor then and sent at once), a lite session none (section 5.2). A full agent's `IceConfig::permits` must be the host's (`permits()`): `add` refuses any other keeper, which would answer for allocations the host never sends through.
- **Receiving.** A Binding message stays ICE's and the gatherers' (a TURN server that also answers STUN keeps its Binding answers for the gatherer); any other STUN method from a server on that base goes to the relay. TURN channel data (first byte 64 to 79) is told from a QUIC short header only by its source (RFC 9443 section 3), so the loop offers that range to the handler (`MultiplexHandler::on_channel`) only on the sockets it names (`channel_sockets()`: a base holding a made allocation, or one whose delete is unanswered), reading the names after each call into the handler; elsewhere those bytes are QUIC's without a look. A peer's datagram the server relays reaches the sessions as if it arrived on the relayed base from the peer (STUN alone so far, decision 1).
- **Sending.** A datagram a session sends from a relayed base goes through `IceRelay::send` (Send indications, then ChannelData once its channel is bound); what the relay sends to its servers joins the host's queue on its base's socket.
- **Timing.** The relay is polled at its deadline and at the turn after it took a TURN message, which then polls every relayed session, so a candidate or a granted permission reaches its session at that turn; channel data the relay takes polls nothing. Gathering's end (`on_gathered`) waits for the session's first Allocates. A lost base's relayed candidates reach every session at its next poll, which the agent's own `lose_base` brings to the next turn.
- **Decisions.**
  1. QUIC on a selected relayed pair (wrapping in ChannelData, the 4-byte cut from the path MTU, consent on the relayed path) was the next slice; it landed as [S92](#relayed-quic) (2026-12-13).
  2. A host ends its allocations by removing its sessions and turning the loop until `channel_sockets()` is 0 (section 8.3.1's deletes, each paced on the floor as decision S89.5 requires); a host destroyed with allocations leaves them to expire at their servers rather than send unpaced deletes.
  3. `IceHostEvents::on_candidate` carries the related address RFC 8839 section 5.1 needs (`write_ice_candidate`): a server-reflexive candidate's base, a relayed one's mapped address, none for a host candidate.
  4. Two faults the host's fuzz target found, both fixed (2026-12-13). A session removed between turns had the relay claim its deletes at the time of the last turn and send them at the next one, beside that turn's own new transaction, two on the wire at once against section 14.2: `remove` now leaves at the loop clock's time and sends at once (deferring the leave to the next turn instead was refused: the application may end the session's pacer and gatherer after `remove`, which the relay would still use). And `IceAgent` counted a Frozen pair ready while a Waiting pair's permission was in flight, although section 6.1.4.2's step 2 unfreezes nothing while a pair is Waiting: its deadline stayed in the past and the host asked for a turn at once, again and again. A third, a 437 to a new Allocate, is the server's due answer: an old Allocate the wire delivered again after A's delete made the server an allocation on that 5-tuple, which A's relay never asked for. `TurnClient` deletes it under its own credentials at that 437 and asks again, so the session waiting gets its relayed candidate (2026-12-14, [session](../sessions/2026-12-14-net-reach-stale-tuple.md); before, as read from the code, the 437 put socket 0 on the client's mismatch list, which only a third 5-tuple or a success cleared, so that base was never relayed again); the same holds for an allocation the refreshes whose answers were all lost kept at the server past the client's expiry, and a 5-tuple kept after a failed delete serves the next session joining once it ends. An Allocate A abandoned with a delete that overtook it on the wire made the same stale allocation (found by the fuzz target on 2026-12-13): a client defect, fixed the same day ([session](../sessions/2026-12-13-net-reach-relay-route-guard.md)). `TurnClient::release` never puts a delete on the wire while the 5-tuple's Allocate is unanswered: the Allocate keeps its transaction and retransmissions, its success is deleted when it comes, and a refusal ends the release with nothing to delete. An Allocate that carried credentials and ends with no answer, a 401 (which any altered copy draws, unauthenticated, under its ID) or a 438 after more than one send leaves unknown whether one of its sends made the allocation, so the client deletes what it may have made, released or not (a 437 to that delete as good), and only then reports the failure, or, where the answer was a challenge it would have retried (a 438, or a 401 naming a new realm), asks again, still allocating; should the delete fail, it keeps the 5-tuple from an Allocate for the longest lifetime the server could have granted. A 438 to one send is retried at once, and `reset` with other credentials clears a 5-tuple kept for such an unknown allocation, never one kept for an allocation the client held (2026-12-14, [session](../sessions/2026-12-14-net-reach-unknown-allocate.md); `crd-fuzz-net-ice-host`'s `crash-9de5c1c0…`: a released client took an altered copy's 401 as nothing allocated). `IceRelay` gives the users of a client that goes from Allocating to Deleting their outcome at once and makes the allocation anew for a user that joins once the delete is answered. The fuzz oracle excuses only an Allocate the wire itself replayed, until the server answers a delete on that 5-tuple (2026-12-14), and checks that A sends no delete from a socket whose latest Allocate is unanswered: before an answer to it (its success or an error) reached that socket, or its last send (Rc) went. That oracle found two more on 2026-12-14 ([session](../sessions/2026-12-14-net-reach-allocation-ends-live.md)): the server's 401 to a first Allocate, one byte of its type flipped, was matched by its transaction ID alone and taken as a success, and the unusable allocation it named was deleted. A STUN transaction now matches a response by ID and method (`StunTransaction::start` takes the method), and under the long-term mechanism a success to a request that went without credentials is discarded as an integrity failure (`StunClient::on_response`), since a TURN server authenticates every request (RFC 8656 section 5): a forged success can no longer name a relayed address.
  5. A base whose address returns under the same socket gets its allocations back (2026-12-14, [session](../sessions/2026-12-14-net-reach-restored-base.md)): the 5-tuple's allocation outlives the address's absence (RFC 8656 section 7.2: one per 5-tuple), so an Allocate there would meet 437. `IceRelay::restore_base` resumes one whose lifetime has not passed by a refresh at once while a user still gathers or checks (`TurnClient::resume`: the requests on the wire when it left abandoned, nothing else asked and nothing carried until the server answers, which reports it Allocated again, as does a 441 or 443, which section 5 answers only for an allocation it holds; a 437 ends it Lost and the relay makes it anew; unanswered through its transaction, or refused before the server looked the 5-tuple up, it ends, the users waiting are told, and its 5-tuple takes no Allocate before it would have expired); its relayed address is told again under a new epoch, and a session still gathering has its gathering's end told again after it. Any other allocation the server may hold (one no user wants, one past its lifetime here whose refresh the server may have taken, an Allocate or delete on the wire when it left) is deleted, a 437 to that as good (section 8.3), and made anew for the users waiting once that is answered; one with none is made anew. A user that leaves meanwhile unbinds its channel whatever the allocation's phase, so a resumed allocation keeps no leaver's channel. A Refresh success carries no relayed address (section 8.2), so only an allocation the client knows is resumed. A delete that fails (refused, or unanswered) leaves the server's copy until it expires, so `TurnClient` refuses an Allocate on that 5-tuple until then (`SameTuple`; the lifetime an Allocate's success granted when the delete is of a release that met it on the wire): found by `crd-fuzz-net-ice-host` the same day, a restored base's delete refused by a 401 and the relay's next Allocate meeting 437. A delete names its socket a channel socket (`allocated_on`) only for an allocation that stood when it was released: one released before its Allocate's answer, or after its base was lost, never carried a channel, and the application's `remove` and address read are no calls of the loop's, which reads `channel_sockets()` only after its own, so naming it there let the server's channel data reach QUIC on a socket the host named (two more `crd-fuzz-net-ice-host` findings the same day, the first from the pre-existing release of an Allocating relay by `remove`).
  6. The permissions the relay asked for are its allocation's (RFC 8656 section 9), so an allocation made anew starts
     with none (2026-12-14, [session](../sessions/2026-12-14-net-reach-netns-turn-resume.md)). Before, the table
     outlived the delete: a session to a peer the ended allocation had permitted read `Granted`, asked for nothing, and
     the server dropped every check. Found by decision 5's `[.netns]` arm, which resumes an allocation over real
     sockets on the kernel's notices and deletes, then remakes, one that no session wants. The relay reads a
     permission `Granted` only while its client believes it live (2026-12-14,
     [session](../sessions/2026-12-14-net-reach-permission-lapse.md)): a wanted permission whose lifetime passes
     unrefreshed (its refreshes' answers lost, or a base away past its 300 s, decision 5) is reported lapsed
     (`TurnClientOutput::on_permission`, code 0 and outcome Pending) and reads `Asked` while the client asks again, so
     a check waits for it; the answer that installs it again, a CreatePermission's or a ChannelBind's (section 12.3),
     reports it once, and one later than its request's lifetime reports nothing.
  7. A stream server's connections on the host (2026-12-15, [session](../sessions/2026-12-15-net-reach-ice-host-streams.md);
     RFC 8656 sections 3.1, 12.5 and 15, RFC 8489 section 6.2.2). `IceHostConfig::streams` (a `StreamPoller`: the host's
     `TcpPoller`, NET-SIM's streams, a test's pipes) holds a `TurnStream` per relay entry in slot i, built at
     construction (requests' room: the most transactions of any stream server); a stream server without it leaves the
     host not ready. `to_stream` starts the entry's connection from its base's address at the first message since the
     relay last heard it end, and `end_stream` closes it with nothing told back. A connection that ends under the
     relay (the server's end, a reset, a connect or write that failed, a request with no room) is told
     (`on_stream_closed`) at the end of a turn's reading of the connections, never inside a relay call; until then
     whatever the relay sends to that entry is dropped, never a new connection (which would carry the old
     allocation's requests on a 5-tuple that holds none), and an end found inside a send asks for that turn at once.
     The stream set's handle is the loop's second wait source (`kNoWaitHandle` keeps the watch's place); since the
     loop waits only when idle, the host looks at the set once a turn while a connection stands
     (`MultiplexHandler::next_streamed`, asked after the sockets' datagrams and before the timers, up to the turn's
     budget) and a UDP-only host pays one comparison. A peer's QUIC over the connection reaches the loop in place, in
     the connection's receive buffer (`TurnStream::next` yields it writable), received on the relayed socket Not-ECT
     (`IoLoopCounters::streamed`); TURN's messages go to the relay and a peer's STUN to its session. A relayed socket's
     QUIC on such an allocation is ChannelData through the connection (`RelayRoute::stream`: `wrap` writes the header
     in place and returns `Sent`, the cached `RelayHint` too), padded, never its datagram socket, which then neither
     carries it nor holds it back while another socket of the set has room (`QuicHost::relay_held`; the host writes
     into some socket's queue slot first, so with every socket held, a one-socket host's backed-up datagram socket
     stalls the stream path until it drains: open, 2026-12-15); probes and Send indications go through the relay, and so
     through the connection. The full-connection rule: what the connection has no room for past its requests' room is
     dropped whole, as a full path drops a datagram, and QUIC's recovery and congestion control answer for it (holding
     the connection back instead would need a per-datagram look at the stream on every relayed send; a throughput lead
     for NET-TUNE.16). Sizes stay a datagram leg's (S92): conservative over TCP, whose leg carries any size. A datagram
     socket's Packet Too Big report never names a stream route, even from a server also configured over UDP.
- **Proof** (2026-12-13, [session](../sessions/2026-12-13-net-reach-turn-on-host.md)). `test_ice_host.cpp` `[ice-relay]` (8 cases) over virtual sockets with S85's server behind a firewall: completion through the relay and 40 s of channel-data consent both ways, the candidate at the Allocate's turn with its related address, the Binding answers kept by the gatherer; the per-socket gate; a shared allocation, a freed index rejoining, deletes on the floor from a removal between turns, a joiner waiting for an unanswered delete; a gained base's allocation; a lost base failing its session at the next turn; refusals (permits elsewhere, lite, failed, too many servers). `test_io_loop.cpp`: the gate's names read after each call. `test_ice.cpp`: the readiness case. 28 mutations, one per rule, each fail a case. `crd-fuzz-net-ice-host` with a TURN server and relay oracles (no input completes through the relay yet); the board rows in the session, within 2%.

<a id="relayed-quic"></a>**S92. QUIC on a relayed pair** (NET-REACH; threats T13 and T17; [io_loop.hpp](../../engine/foundation/net/include/crd/net/io_loop.hpp), [quic_host.hpp](../../engine/foundation/net/include/crd/net/quic_host.hpp), [ice_host.hpp](../../engine/foundation/net/include/crd/net/ice_host.hpp); RFC 8656 sections 3.7, 11, 12 and 13 and RFC 8899 section 3 read 2026-12-13). A QUIC connection on S91's selected relayed pair, both roles.

- **Path identity.** A relayed address is a socket of its own, a *relayed socket*: `kFirstRelayedSocket` (after the set's `kMaxSetSockets`) plus 2 x its allocation's entry plus its family, below `kMaxRelayedSockets`, kept while the entry holds its base (a closed base's entry, freed, gives the number to the next base's allocation: S89 decision 7). `IceHost::socket_of()` names it for a relayed base, so `QuicClientConnect::socket` and `QuicPath::socket` carry it as any socket; its consent (`carries`, `granted`) is the relayed pair's, never that of the set's socket under it, and a direct pair from that socket to the same peer stays a path apart.
- **Receiving.** A peer's QUIC the server relays (channel data, or a Data indication before the channel is bound) is unwrapped by `IceHost` in place: `MultiplexHandler::on_stun` and `on_channel` fill a `RelayedDatagram`, which the loop admits through S1 to S3 as received from the peer on the relayed socket, after checking it lies inside the datagram it read (else counted foreign), and never offers to the handler again (`IoLoopCounters::relayed`). A peer's datagram that is neither STUN nor QUIC is dropped (`relayed_unrouted`).
- **Sending.** A connection whose active path is relayed writes behind `kRelayHeaderBytes` of room in the QUIC host's own queue slot; `PathRelay::wrap` writes ChannelData's header there and names the set's socket and the server (`QuicHost::relay_paths`), so the hot path copies nothing. Until its channel is bound the relay sends it as a Send indication of its own (a copy, through the IceHost's queue, whose slots now hold one around a 1472-byte datagram): nothing is held or lost while the ChannelBind is in flight. The route and channel are cached per connection (`RelayHint`) while `IceRelay::routes()` is unchanged and the binding lives. A relayed socket is held while the set's socket under it is. The loop's stateless answers and a server's refusals to a relayed datagram go back through the relay, or are dropped when none stands.
- **Sizes.** Each path takes its socket's sizes as it starts (`QuicPathLimits`, which `QuicHost` gives every connection it builds; 2026-12-13): a path on a relayed socket writes at most the host's largest datagram less 4 and takes as its base what both legs carry: the peer's (1232 bytes over IPv6) and the server's less the header (1228 bytes over an IPv6 server leg, or with no route standing; over an IPv4 one the peer's own, 1200 bytes beside an IPv6 peer, where QUIC already takes 1200 bytes as given). It keeps that base unless its server took DONT-FRAGMENT and the host's sockets set DF, when it searches by probes of their own (decision 2); such a search confirms its base by a probe too, and an IPv6 server leg's 1280 bytes hold no probe's Send indication above 1200 bytes, so there it starts from QUIC's floor (before 2026-12-14 its 1228-byte base probe failed on such a leg into the Error state until the raise timer). A connection built on a relayed socket advertises `max_udp_payload_size` 4 bytes under what the loop reads; one built direct keeps the loop's whole read after a move to a relayed path, where a peer's datagram above it less the header arrives cut and is lost, which the peer's search takes as its answer (as in decision 5). A host with a relay writes every datagram behind 16 bytes of room, whichever path the connection picks, the header in its last 4, and its queue's slots (a multiple of 16) hold that room beside the largest datagram, so a direct path keeps its whole size and every datagram starts where a slot does modulo 16, as on a host without a relay (with 4 bytes of room and 1476-byte slots, the loopback board's fixed 64 KiB rows lost about 2% in both runs; 2026-12-13); a relayed socket is held while the set's socket under it is, whether the path is active or not. `socket_open` opens no relayed socket on a host whose largest datagram leaves under 1200 bytes behind the header.
- **Packet Too Big on the server's leg** (2026-12-14). A report on a socket holding an allocation, from its server, quotes what a relayed socket sent there: `turn_read_quote` reads ChannelData's channel, or a Send indication's XOR-PEER-ADDRESS, and the start of the peer's datagram from a quote cut anywhere; `IceHost::relayed_too_big` names the relayed socket of the peer's family on that allocation (ChannelData's peer by the channel the allocation holds); and the loop hands the report on as that relayed socket's from the peer (`IoLoopCounters::relayed_too_big`), its limit the largest probe whose Send indication fits the report's (`TurnClient::indication_room`: the allocation's own indication toward the peer's family, with its FINGERPRINT and DATA's padding; 2026-12-14, [session](../sessions/2026-12-14-net-reach-kernel-too-big.md)), so the search never tries a probe the hop cuts and takes the hop's whole room (the IPv6 worst case's 63 bytes put every IPv4 report from a 1280-byte hop under QUIC's floor, and the search found that hop by loss alone). A router's real reports are proven in both families by a `[.netns]` case. QUIC then matches the quoted packet as on any path (RFC 9000 section 14.2.1). Any other report goes on as it came. An ICMP error the server relays from the peer's leg (a Data indication's ICMP attribute, which quotes nothing) reaches no connection: nothing in it can be validated (RFC 8899 section 4.6.1).
- **Decisions.**
  1. Before ChannelBind is answered, Send indications rather than a hold: holding the path a server round trip would cost every relayed handshake that round trip, and a 1200-byte Initial in a Send indication (1236 to 1256 bytes with the peer's address and FINGERPRINT) fits every common client leg; over an IPv6 minimum-MTU client leg it may be lost, and QUIC's PTO resends it, by then as ChannelData.
  2. A path MTU probe on a relayed path leaves only as a Send indication carrying DONT-FRAGMENT, through a server that took DONT-FRAGMENT in its Allocate (2026-12-14, [session](../sessions/2026-12-14-net-reach-relayed-pmtu.md)): ChannelData carries no DF, and RFC 8656 section 13 lets a server fragment it on the peer's leg (S87's server allows fragmentation there unless a Send indication carries DONT-FRAGMENT), where a probe would arrive in fragments and confirm a size the path drops (RFC 8899 section 3); a Send indication carrying DONT-FRAGMENT has the server set DF (section 11.2), so only a size both legs carry whole arrives. The connection marks the datagram it wrote as a probe (`QuicConnection::sent_probe`), the host hands it to `PathRelay::probe`, which the relay sends as an indication of its own (a copy through the IceHost's queue, toward a pair a live session carries, never held for a permission), and the path searches up to the largest probe the host's queue slot holds beside its STUN (`RelayRoute::probe_bytes`: 1536 less `kTurnSendIndicationBytes`, 63) and the slot less ChannelData's header. Data at the size found goes as ChannelData, 4 bytes over it, which the larger indication proved the server's leg carries. Through a server that did not take DONT-FRAGMENT, or from sockets that cannot set DF (a probe the client's leg may fragment proves nothing), the path keeps its base and probes nothing. The peer facing a relayed address cannot know it is relayed; its probes are judged by its own DF and loss, as any peer's.
  3. Binding keepalives continue every 15 s while data flows: zero-copy ChannelData bypasses `TurnClient::send`, which counts what the server last heard; one indication of at most 28 bytes per 15 s is the price of not touching the client per datagram.
  4. A connection moves between a direct and a relayed path when an ICE restart selects the other pair (S83 decision 6; 2026-12-13, [session](../sessions/2026-12-13-net-reach-direct-relayed-move.md)): the client migrates to the selected socket and each path takes its socket's sizes (above), so the relayed path probes only through a server that took DONT-FRAGMENT (decision 2) and the direct one searches again. Only the client's own base can change: its server's address stays, which QUIC version 1 follows. A relaying server whose next generation selects a direct pair changes its client's remote, which waits for QUIC NAT traversal (a Remaining item) as any other remote's change does. RFC 7675 grants only the selected pairs, so a guarded connection probes only a pair some live generation selected.
  5. Until the relaying side's channel is bound, the server relays the peer's datagrams as Data indications, up to 60 bytes longer than as ChannelData, so one near the advertised size outgrows the loop's slot: the loop counts it cut (`IoLoopCounters::stun_cut`, apart from `foreign`) and drops it. Only the peer's path MTU probes reach that size so early (its data stays at the base until a probe succeeds), and RFC 8899 takes a lost probe as its answer and probes again, by then as ChannelData; advertising 60 bytes less for the connection's life instead would cost every relayed datagram after the bind. Over the loopback the bind, paced on the floor, can trail a whole handshake, so the proof sees such cuts.
  6. `wrap` sends a connection's datagram only to a peer a live session asked for (2026-12-13, [session](../sessions/2026-12-13-net-reach-relay-route-guard.md)): ChannelData only on a channel a joined user's completion selected toward that exact peer, on the relayed socket of the peer's family (`IceRelay::channel`), and a Send indication only toward a pair a session still using the relay carries (`IceAgent::carries`) and through `IceRelay::send`'s permission check. A channel stays bound at the server for up to ten minutes after its user leaves (section 12), and TURN's permissions are per address and kept for every session still checking (S89's prune), so neither the server's state nor the relay's permission table alone tells a live route; `IceRelay::leave` changes `routes()`, so no sender keeps a hint found before. The per-datagram branch (a hint that stands) is unchanged; only a hint's miss pays the user scan.
  7. An allocation that ends under a standing session takes its relayed socket's route, consent and wrap at the turn it ends, before any sender's next datagram (2026-12-14, [session](../sessions/2026-12-14-net-reach-allocation-ends.md)): an expiry, a 437 (section 8.3) and section 12.3's out-of-sync delete all end it in `IceRelay` (`end`, a new routes revision, its candidates lost, so the session fails on the lost base). `TurnClient` reports Deleting to its output as it starts a delete of its own, and gives no channel and sends nothing unless allocated and unexpired; a channel's `until_ns` (what a `RelayHint` keeps) is bounded by the allocation's expiry, and a send through the relay that ended an allocation has the host read its allocations and poll its sessions that turn (`IceHost::note_routes`), as does channel data the relay takes as no peer's datagram, which runs the allocation's timers too (`IceHost::on_channel`; read from the code after a `crd-fuzz-net-ice-host` failure whose input was not kept, 2026-12-14, [session](../sessions/2026-12-14-net-reach-allocation-ends-live.md)). Its server's channel data is taken while the delete is unanswered; after an expiry or a 437 the client holds none, so what the server sent before reaches QUIC as a datagram of no connection, which draws no stateless reset toward a TURN server (`MultiplexHandler::turn_server`, `IoLoopCounters::turn_unanswered`).
- **Proof** (2026-12-13, [session](../sessions/2026-12-13-net-reach-relayed-quic.md)). `test_quic_client.cpp` `[relayed-quic]`: over real loopback sockets through S85's `TurnServerHost`, a relay-only client and a relay-only server each complete ICE, run QUIC's echo on the relayed pair guarded by consent both ways (Send indications, then ChannelData in place; the cut parameters; no probe, also through a server that took DONT-FRAGMENT), and once the relaying side removes its session nothing more of its connection leaves. `test_ice_host.cpp`: the relayed socket's route, consent, wrap and hint, a Send indication to an unbound peer, the peer's QUIC to the loop from the relayed socket, and all of it gone with the allocation. `test_io_loop.cpp`: admission from channel data and Data indications in place, answers through the relay or dropped, and a handler's bytes outside the datagram refused. `test_turn.cpp`: ChannelData wrapped in place. Seventeen mutations, one per rule; sixteen fail a case, and the survivor (a relayed socket not held with the set's socket under it) waits for a back-pressure case (Remaining). The loopback board's unrelayed rows against 015e62bdd in the session. The move (2026-12-13, [session](../sessions/2026-12-13-net-reach-direct-relayed-move.md)): `test_quic_client.cpp`, over real loopback sockets through S85's server, a guarded connection moved by two ICE restarts from a direct pair to a relayed one (no probe, its ceiling the slot less the header, pings through the relay) and back (the direct path's state and ceiling again), each side retiring its last generation with nothing refused; in the simulated network through the TURN stand-in, the relayed path probed with its data direct while the TURN server's socket is held back (one slot each), validated at both ends, then moved to and back, the direct search reaching 1472 bytes each time; `test_quic_path_control.cpp`, a restart taking the sizes it is given. Five mutations (the header's room only while the active path is relayed, no relayed limits, no room in the slot, a restart keeping the old sizes, the held mask only for the active path) each fail a case.

<a id="path-privacy"></a>
## Paths, metadata privacy and faulty peers

- **LEO and mobile paths**: scheduled handovers (the Starlink 15-second cycle) and cellular handover are expected
  events, not loss signals; NET-PATH's congestion response and migration handle them, and NET-DEBUG replays recorded
  traces.
- **IPv6-only networks** are first-class: IPv6 first with IPv4 fallback, NAT64 and DNS64, 1280-byte MTU floor (T17).
- **Metadata privacy**: ECH (RFC 9849) on public endpoints; channel padding policies (none, bucketed sizes, constant
  rate for high-privacy calls) declared per channel and paid for in measured bandwidth; connection ID rotation on
  migration; keyed pseudonyms for session and peer identities in crash packs (T15).
- **Faulty and compromised peers**: every receiver treats peer state as untrusted input. Servers validate
  transitions; a plaintext integrity hash taken at serialisation and verified after decryption catches a sender's
  own memory fault that the AEAD tag cannot see (HW-RESILIENCE.1); lockstep and rollback exchange state hashes; a
  mismatch yields a typed error and a named culprit, never silent divergence (principle h).
- **Relays** are abuse targets: allocation is authenticated, permissions cover only the session's peers, quotas and
  accounting are per allocation, and Cerid relays sit behind DDoS fronting (T13).
- **CRA reporting duty**: the crash pool flags clusters with security impact and drafts the Article 14 reports for
  human submission; the legal side is COMPLY.3's (T23).

<a id="decisions"></a>
## Decisions

<a id="d1"></a>**D1.** `crd-net` is the one owner of sockets, transport, sessions, channels, admission, conditioning,
NAT traversal, relays' client side and capture. No other module opens a socket.

<a id="d2"></a>**D2.** Cryptography has its own foundation owner, `crd-crypto`, because its consumers are wider than
the network: SUPPLY signing, policy and rule generations, crash pack protection and the key store. `crd-net`
depends on it; it depends on no network code. NET-STD created the module with the algorithm identifiers, the
signature verification interface and the policy generations (2026-10-31); NET.2 adds the providers behind that
interface.

<a id="d3"></a>**D3.** Game and project traffic are separate session types with separate protocol identifiers, key
labels, schemas and authorisation contexts; only transport, admission and cryptography are shared.

<a id="d4"></a>**D4.** Every path that can reach a non-loopback address is authenticated and encrypted in every build;
plaintext exists only in NET-SIM's in-process virtual sockets.

<a id="d5"></a>**D5.** Capabilities are signed, expiring, attenuating tokens bound to their session; authentication
and authorisation are separate stages; 0-RTT carries only schema-declared idempotent operations.

<a id="d6"></a>**D6.** Admission is the eight stages above in that order; their numeric bounds are measured
configuration published by NET.4, not constants fixed in this design.

<a id="d7"></a>**D7.** Policy generations are monotonic and signed by offline hardware-held keys; additions are
reviewed releases, removals may be pushed at once.

<a id="hand-off"></a>
## Hand-off

| Clause | Implemented and proven by |
|---|---|
| Standards register ([contract](registers.md)), negotiation, GREASE, algorithm identifiers, the verification interface, policy generation mechanism ([wire](#policy-wire)) | [NET-STD](../ROADMAP.md#slice-net-std) |
| Legal register entries for every networked flow | [COMPLY.0](../ROADMAP.md#slice-comply.0) |
| Cryptography inventory and export classification | [COMPLY.1](../ROADMAP.md#slice-comply.1) |
| `crd-crypto` providers, the first policy generation and its offline keys, handshakes, capabilities, keys, MLS, ECH, the verified model | [NET.2](../ROADMAP.md#slice-net.2) |
| Network math (FEC, estimators, quantisation) | [HESAP-NET](../ROADMAP.md#slice-hesap-net) |
| Message schemas' authorization (the signed schema, the operation verdict and early data bound to the schema, [S18](#message-schemas)) | [NET.2](../ROADMAP.md#slice-net.2) |
| [Schema wire formats](#wire-formats) generated per message, admission stages S6 and S7 calling S18's verdict, padding policies | [NET.3](../ROADMAP.md#slice-net.3) |
| Adversarial and load evidence, fuzzing, interop, admission budgets | [NET.4](../ROADMAP.md#slice-net.4) |
| `crd-net` transport, paths, browser-facing server, stages S0 to S5, the QUIC bit greased (RFC 9287) and compatible version negotiation (RFC 9368) | [4.2a](../ROADMAP.md#slice-4.2a) |
| PMTU, ECN, pacing, congestion control, migration, offloads | [NET-PATH](../ROADMAP.md#slice-net-path) |
| Tuning carried at NET-PATH's close: congestion versions, ACK frequency, BBR and Prague, CPU per byte, the boards' remaining arms, host waits, real-NIC and old-Windows measurements | [NET-TUNE.1](../ROADMAP.md#slice-net-tune.1) to [NET-TUNE.15](../ROADMAP.md#slice-net-tune.15), [NET-TUNE](../ROADMAP.md#slice-net-tune) |
| ICE, STUN, TURN, MASQUE, relays, IPv6-only and NAT64 | [NET-REACH](../ROADMAP.md#slice-net-reach) |
| Determinism substrate | [4.2b](../ROADMAP.md#slice-4.2b) |
| Seeded fault simulation of every networked component | [NET-SIM](../ROADMAP.md#slice-net-sim) |
| Conditioning, capture, record and replay, packet inspector | [NET-DEBUG](../ROADMAP.md#slice-net-debug) |
| Windows and Linux qualification and deployment | [NET.5](../ROADMAP.md#slice-net.5) |
| Privacy of packs and telemetry | [COMPLY.2](../ROADMAP.md#slice-comply.2) |
| Network context in reproduction packs, the crash pool | [CRASH-FIX.1](../ROADMAP.md#slice-crash-fix.1), [CRASH-FIX.2](../ROADMAP.md#slice-crash-fix.2) |
| Browser matrix | [WEB.5](../ROADMAP.md#slice-web.5) |
