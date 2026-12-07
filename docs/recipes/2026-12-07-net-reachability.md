# Recipe — Reachability: STUN, the messages NAT traversal rides on

<!-- doc-role: reference -->
> Technique reference. Live owner: [NET-REACH](../ROADMAP.md#slice-net-reach) (Partial). Current work:
> [ROADMAP](../ROADMAP.md); current rules: [AGENTS](../../AGENTS.md).

Two machines behind home routers cannot simply send to each other: each router (a NAT) rewrites the private address
and port of outgoing datagrams and drops unsolicited incoming ones. NAT traversal is the craft of learning the
address the world sees (the *reflexive* address), trading it with the peer, and punching matching holes, with a relay
when nothing else works. STUN (RFC 8489) is the small request-response protocol every piece of that craft speaks: ICE
(RFC 8445) sends STUN checks between candidate addresses, TURN (RFC 8656) allocates relays with STUN methods, and a
public STUN server answers "where did this come from?". Contract: [S80](../design/network-foundation.md#stun); code:
[stun.hpp](../../engine/foundation/net/include/crd/net/stun.hpp).

## The message, in five rules

1. **Header (20 bytes).** Two zero bits, a 14-bit type (12 method bits with 2 class bits interleaved: Binding request
   0x0001, success 0x0101, error 0x0111), a length that excludes the header and is a multiple of 4, the magic cookie
   0x2112A442 and a 96-bit random transaction ID. The zero bits, cookie and length are what let STUN share a socket
   with QUIC or RTP (RFC 9443: first byte 0 to 3 is STUN).
2. **Attributes** are type-length-value, padded to 4 bytes (the length excludes the padding). Types below 0x8000 must
   be understood; an unknown one in a request earns a 420 error listing it.
3. **XOR-MAPPED-ADDRESS** carries the reflexive address XORed with the cookie (and, for IPv6, the transaction ID), so
   "helpful" NAT ALGs that rewrite any 4 bytes looking like their own address cannot corrupt it.
4. **Integrity** is an HMAC of the message *as if it ended at the integrity attribute*: the header's length is
   rewritten before hashing. MESSAGE-INTEGRITY is HMAC-SHA-1 (20 bytes, what browsers' ICE still speaks);
   MESSAGE-INTEGRITY-SHA256 is HMAC-SHA-256 (16 to 32 bytes). Anything after the integrity attribute but these two and
   FINGERPRINT is ignored, so a man in the middle cannot add attributes after the tag.
5. **FINGERPRINT** is CRC-32 xor 0x5354554E ("STUN"), always last: it tells STUN from other protocols on a shared
   port, it does not authenticate anything.

## Credentials

- **Short-term** (ICE): the key is the password the peers traded in their offer and answer.
- **Long-term** (TURN): key = MD5 or SHA-256 of `username:realm:password`. The server challenges with 401 carrying a
  REALM and a NONCE; a nonce starting `obMatJos2` plus four base64 characters advertises security features (bit 0:
  the server offers PASSWORD-ALGORITHMS, so a stripped list is a detectable downgrade; bit 1: USERHASH, the username
  sent as SHA-256 of `username:realm`).

## Retransmission arithmetic (RFC 8489 section 6.2.1)

Over UDP a request is resent at RTO, 2 RTO, 4 RTO, ... up to Rc = 7 sends, then the client waits Rm = 16 RTOs. With
RTO = 500 ms: sends at 0, 0.5, 1.5, 3.5, 7.5, 15.5, 31.5 s and failure at 39.5 s. A measured RTO follows RFC 6298
(SRTT + 4 RTTVAR), taken only from transactions answered on their first send (Karn's rule), and is forgotten after ten
idle minutes.

## Pitfalls

- Verify the integrity of a *received* message over the rewritten header without copying it: Cerid hashes two parts
  (the 20 rewritten header bytes, then the body up to the attribute).
- RFC 8489 appendix B.1's SHA-256 tag was computed over a header stating 156 bytes while its printed attributes come to
  136; reproduce its USERHASH, not its tag.
- OpaqueString (RFC 8265) needs Unicode NFC for non-ASCII passwords; Cerid accepts printable ASCII, where the profile
  is the identity, and refuses the rest as unprepared until its PRECIS step lands.
- A socket shared with STUN must not grease the QUIC bit (RFC 9443): a greased first byte could read as STUN.

## One socket, two protocols (RFC 9443)

ICE's checks must travel the exact 5-tuple the media or QUIC will use, or the NAT mapping they open is the wrong
one, so the checks and the QUIC connection share one UDP socket. The receiver tells them apart by the first byte:
0 to 3 is STUN (its top two bits are zero), 64 to 127 and 192 to 255 is QUIC (the QUIC bit, 0x40, set), and
everything else (DTLS 20 to 63, RTP 128 to 191, TURN channel numbers 64 to 79 from a TURN server) belongs to other
stacks. Two consequences: the demultiplexing must run before QUIC's admission (a STUN datagram read as a short
header would draw a stateless reset), and QUIC must not grease the QUIC bit there (RFC 9287), or its packets would
fall into the ranges of other protocols. Cerid's I/O loop does the split for each shared socket and refuses a QUIC
host that greases; `IceHost` then routes STUN requests to their session by the username's first fragment and
responses by their 96-bit transaction ID. Contract: [S83](../design/network-foundation.md#ice-host).

## Pacing many sessions

Each ICE session starts at most one new STUN transaction per Ta (50 ms); a process running many sessions must also
keep all of them together under one transaction per 5 ms (RFC 8445 section 14.2). Cerid models both as one pacer per
session joined to one floor per host, and the host polls its sessions starting after the one that last spent the
floor, so twelve sessions each get their first transaction out within 60 ms rather than one session hogging the slots.

## Try it

`crd-net-tests "[stun]"` runs RFC 5769's vectors and a Binding transaction over loopback sockets;
`crd-net-tests "[ice-host]"` runs twelve sessions per host through a NAT and ICE then QUIC over loopback sockets;
`crd-fuzz-net-stun <corpus-stun>` replays the fuzz seeds.
