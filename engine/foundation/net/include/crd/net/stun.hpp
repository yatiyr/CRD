#pragma once

// crd-net -- STUN (NET-REACH; contract: docs/design/network-foundation.md#stun; RFC 8489, its vectors RFC 5769). The
// messages every reachability protocol rides on: ICE's connectivity checks, TURN's allocations and a public server's
// reflexive address. Sans I/O and allocation-free: a message is read in place and written into caller storage, a
// transaction is a clock-driven state, and the Binding server answers from the datagram alone.
//
//   StunMessage      a received message, checked whole (header, attribute bounds, FINGERPRINT, the place of the
//                    integrity attributes) before any attribute is read; the attributes after MESSAGE-INTEGRITY or a
//                    lone MESSAGE-INTEGRITY-SHA256, which RFC 8489 section 9 has a receiver ignore, are never visible.
//   StunWriter       a message into caller storage: TLV padding, text limits, integrity and FINGERPRINT last.
//   keys             short-term (the password itself), long-term (MD5 or SHA-256 of username:realm:password), USERHASH
//                    and the nonce cookie's security features. Text is taken where OpaqueString (RFC 8265) is provably
//                    the identity, printable ASCII; anything else is refused as unprepared (decision S80.4).
//   StunTransaction  one request's retransmissions (section 6.2.1: RTO doubling, Rc sends, Rm times the last RTO;
//                    Ti on a reliable transport), Karn's rule and the integrity-violation outcome.
//   StunRto          the RTO a client keeps per server (section 6.2.1), RFC 6298 through QuicRtt.
//   stun_answer_binding  the stateless Binding server: 420 with UNKNOWN-ATTRIBUTES, short-term credentials (section
//                    9.1.3's 400 and 401), XOR-MAPPED-ADDRESS, SOFTWARE, the request's integrity and FINGERPRINT.
//   StunClient       what a client learns of one server: requests sealed with the credentials and integrity it
//                    expects, responses judged by section 9 (the algorithm match, the long-term challenges and their
//                    bid-down checks, the two kinds of discard) and section 6.3.4's error classes.

#include <crd/containers/span.hpp>
#include <crd/core/types.hpp>
#include <crd/net/endpoint.hpp>
#include <crd/net/quic_recovery.hpp>
#include <crd/net/register_ids.hpp>

namespace crd::net
{
inline constexpr u32 kStunMagicCookie = 0x2112A442U;
inline constexpr u32 kStunFingerprintXor = 0x5354554EU; // "STUN"
inline constexpr usize kStunHeaderBytes = 20U;
inline constexpr usize kStunIdBytes = 12U;
inline constexpr usize kStunMaxBytes = kStunHeaderBytes + 0xFFFCU; // the largest length a header can state
inline constexpr usize kStunSha1Bytes = 20U;
inline constexpr usize kStunSha256Bytes = 32U;
inline constexpr usize kStunMinSha256Bytes = 16U;
inline constexpr usize kStunUserhashBytes = 32U;
// Section 14: text a receiver reads (USERNAME, REALM, NONCE, SOFTWARE, a reason phrase) is at most 763 bytes; a sender
// writes a USERNAME under 509 bytes and the others under 128 characters.
inline constexpr usize kStunMaxReadText = 763U;
inline constexpr usize kStunMaxUsername = 508U;
inline constexpr usize kStunMaxCharacters = 127U;
// Section 9.2: "obMatJos2" and the four base64 characters of the 24 security feature bits, bit 0 the most significant.
inline constexpr usize kStunNonceCookieBytes = 13U;
inline constexpr u32 kStunFeaturePasswordAlgorithms = 1U << 23U;
inline constexpr u32 kStunFeatureUsernameAnonymity = 1U << 22U;

enum class StunClass : u8
{
    Request = 0U,
    Indication = 1U,
    Success = 2U,
    Error = 3U,
};

// The 14-bit message type of a 12-bit method and a class (section 5: M11..M7 C1 M6..M4 C0 M3..M0).
[[nodiscard]] constexpr u16 stun_type(u16 method, StunClass klass) noexcept
{
    const u32 c = static_cast<u32>(klass);
    return static_cast<u16>((method & 0x000FU) | ((method & 0x0070U) << 1U) | ((method & 0x0F80U) << 2U) |
                            ((c & 1U) << 4U) | ((c & 2U) << 7U));
}

[[nodiscard]] constexpr u16 stun_method(u16 type) noexcept
{
    return static_cast<u16>((type & 0x000FU) | ((type & 0x00E0U) >> 1U) | ((type & 0x3E00U) >> 2U));
}

[[nodiscard]] constexpr StunClass stun_class(u16 type) noexcept
{
    return static_cast<StunClass>(((type >> 4U) & 1U) | ((type >> 7U) & 2U));
}

// Section 14: types below 0x8000 must be understood for a message to be processed.
[[nodiscard]] constexpr bool stun_comprehension_required(u16 type) noexcept
{
    return type < 0x8000U;
}

struct StunId
{
    u8 bytes[kStunIdBytes] = {};

    friend bool operator==(const StunId&, const StunId&) noexcept = default;
};

// A fresh transaction ID from the provider's CSPRNG (section 5: uniform and cryptographically random); false, `out`
// unchanged, when the provider fails.
[[nodiscard]] bool stun_new_id(StunId& out) noexcept;

// The size of the STUN message `prefix` starts with (a stream's framing, RFC 8489 section 6.2.2), or 0 when its first
// bytes cannot begin one or it is shorter than a header.
[[nodiscard]] usize stun_message_size(cont::ConstSpan<u8> prefix) noexcept;

enum class StunRefusal : u8
{
    None,
    NotStun,        // shorter than a header, a top bit set, another cookie, a length not the datagram's or not 4k
    Malformed,      // an attribute past the end, an integrity attribute of the wrong length
    Misplaced,      // an attribute after FINGERPRINT
    BadFingerprint, // FINGERPRINT of the wrong length or value
};

struct StunAttribute
{
    u16 type = 0U;
    cont::ConstSpan<u8> value;
};

// Which integrity attributes a message carries (section 9's place rules applied: MESSAGE-INTEGRITY-SHA256 counts
// after MESSAGE-INTEGRITY, MESSAGE-INTEGRITY after a lone MESSAGE-INTEGRITY-SHA256 is ignored).
enum class StunIntegrity : u8
{
    None = 0U,
    Sha1 = 1U,
    Sha256 = 2U,
    Both = 3U,
};

enum class StunVerdict : u8
{
    Valid,
    Absent,  // the attribute asked for is not in the message
    Invalid, // present and wrong, or the provider failed
};

class StunMessage
{
public:
    // Checks `bytes` as one whole message (a UDP datagram's payload, or a stream's framed message).
    [[nodiscard]] StunRefusal parse(cont::ConstSpan<u8> bytes) noexcept;

    [[nodiscard]] u16 method() const noexcept { return stun_method(m_type); }
    [[nodiscard]] StunClass klass() const noexcept { return stun_class(m_type); }
    [[nodiscard]] const StunId& id() const noexcept { return m_id; }
    [[nodiscard]] cont::ConstSpan<u8> bytes() const noexcept { return m_bytes; }
    [[nodiscard]] bool fingerprinted() const noexcept { return m_fingerprint != 0U; }
    [[nodiscard]] StunIntegrity integrity() const noexcept;

    // The attributes a receiver processes, in order: those before the first integrity attribute. `at` starts at 0;
    // false at the end.
    [[nodiscard]] bool next(usize& at, StunAttribute& out) const noexcept;
    // The first such attribute of `type` (section 14: only the first occurrence needs processing).
    [[nodiscard]] bool find(u16 type, StunAttribute& out) const noexcept;
    // The comprehension-required types among them that neither RFC 8489 defines nor `understood` (the usage's own)
    // lists, each once, in message order: their count, of which the first out.size() are written. An RFC 8489
    // attribute a usage does not expect is known and ignored (section 6.3), never unknown.
    [[nodiscard]] usize unknown_required(cont::ConstSpan<u16> understood, cont::Span<u16> out) const noexcept;

    // Checks MESSAGE-INTEGRITY (Sha1) or MESSAGE-INTEGRITY-SHA256 (Sha256) under `key` (sections 14.5 and 14.6: the
    // HMAC of the message up to the attribute, its length rewritten to end there), in time independent of where the
    // tags differ. A MESSAGE-INTEGRITY-SHA256 shorter than `min_sha256` is Invalid: section 14.6 keeps the full 32
    // bytes unless the usage allows truncation (to as little as 16).
    [[nodiscard]] StunVerdict verify(StunIntegrity which, cont::ConstSpan<u8> key,
                                     usize min_sha256 = kStunSha256Bytes) const noexcept;

private:
    cont::ConstSpan<u8> m_bytes;
    StunId m_id;
    u16 m_type = 0U;
    usize m_counted = 0U;     // where the processed attributes end
    usize m_sha1 = 0U;        // offsets of the counted integrity attributes and FINGERPRINT; 0 when absent
    usize m_sha256 = 0U;
    usize m_fingerprint = 0U;
};

// Typed attribute values. Each is false when the value does not have the attribute's form.
// MAPPED-ADDRESS (xored false) or XOR-MAPPED-ADDRESS and its kin (xored true, against the message's cookie and
// transaction ID): an address family other than IPv4 (8 bytes) or IPv6 (20 bytes) is false, which section 6.3.3 has
// a client ignore.
[[nodiscard]] bool stun_read_address(const StunMessage& message, const StunAttribute& attribute, bool xored,
                                     Endpoint& out) noexcept;
// The same against `header`, a message's first kStunHeaderBytes bytes (a quoted message that does not parse whole).
[[nodiscard]] bool stun_read_address(cont::ConstSpan<u8> header, const StunAttribute& attribute, bool xored,
                                     Endpoint& out) noexcept;

struct StunErrorCode
{
    u16 code = 0U; // 300 to 699
    cont::ConstSpan<u8> reason;
};

[[nodiscard]] bool stun_read_error_code(const StunAttribute& attribute, StunErrorCode& out) noexcept;
// The reason phrase a server writes for `code` (the phrases RFC 8489 section 14.8 and the usages' RFCs suggest); empty
// for a code none of them defines.
[[nodiscard]] cont::ConstSpan<u8> stun_reason_phrase(u16 code) noexcept;
// A text attribute: well-formed UTF-8 of at most kStunMaxReadText bytes.
[[nodiscard]] bool stun_read_text(const StunAttribute& attribute, cont::ConstSpan<u8>& out) noexcept;
// UNKNOWN-ATTRIBUTES: the count of 16-bit types (written up to out.size()); false for an odd length.
[[nodiscard]] bool stun_read_types(const StunAttribute& attribute, cont::Span<u16> out, usize& count) noexcept;

struct StunPasswordAlgorithm
{
    u16 algorithm = 0U;
    cont::ConstSpan<u8> parameters;
};

// The next entry of PASSWORD-ALGORITHMS (or the one of PASSWORD-ALGORITHM) at `at`, which starts at 0 and moves past
// the entry's padded parameters; false at the end. `malformed` is set when the list does not end on an entry.
[[nodiscard]] bool stun_next_password_algorithm(cont::ConstSpan<u8> list, usize& at, StunPasswordAlgorithm& out,
                                                bool& malformed) noexcept;

// The security features of a NONCE that starts with the nonce cookie; false for one that does not.
[[nodiscard]] bool stun_nonce_features(cont::ConstSpan<u8> nonce, u32& features) noexcept;
// The 13-byte nonce cookie of `features` (24 bits).
void stun_write_nonce_cookie(u32 features, cont::Span<u8, kStunNonceCookieBytes> out) noexcept;

enum class StunTextError : u8
{
    None,
    Empty,
    Control,    // a control character (U+0000 to U+001F, U+007F), which OpaqueString disallows
    Unprepared, // a byte outside ASCII: OpaqueString's NFC and mapping are not applied here (decision S80.4)
    NotUtf8,    // a username that is not well-formed UTF-8
    TooLong,
    Unsupported, // a password algorithm other than MD5 and SHA-256
};

// Checks `text` as an OpaqueString-prepared string (RFC 8265 section 4.2) a key is made of.
[[nodiscard]] StunTextError stun_opaque_check(cont::ConstSpan<u8> text) noexcept;

struct StunKey
{
    u8 bytes[kStunSha256Bytes] = {};
    u8 size = 0U;

    [[nodiscard]] cont::ConstSpan<u8> span() const noexcept { return cont::ConstSpan<u8>(bytes, size); }
};

// The long-term key (section 9.2.2 and 18.5.1): H(username ":" realm ":" password) with H the password algorithm
// (kStunPasswordMd5, 16 bytes, or kStunPasswordSha256, 32). The username is taken as USERNAME carries it, prepared by
// its owner (well-formed UTF-8 is checked); realm and password must pass stun_opaque_check. Quotes around the
// username and realm and trailing NUL bytes of all three are removed.
[[nodiscard]] StunTextError stun_long_term_key(u16 algorithm, cont::ConstSpan<u8> username, cont::ConstSpan<u8> realm,
                                               cont::ConstSpan<u8> password, StunKey& out) noexcept;
// USERHASH (section 14.4): SHA-256(username ":" realm), the username as for the long-term key.
[[nodiscard]] StunTextError stun_userhash(cont::ConstSpan<u8> username, cont::ConstSpan<u8> realm,
                                          cont::Span<u8, kStunUserhashBytes> out) noexcept;

class StunWriter
{
public:
    // Starts a message of `method` and `klass` with `id` in `out`; ok() is false when `out` cannot hold a header.
    StunWriter(cont::Span<u8> out, u16 method, StunClass klass, const StunId& id) noexcept;

    // Each add is false, and the writer stays failed (ok() false), when the value does not fit, breaks the
    // attribute's form or comes after an integrity attribute or FINGERPRINT.
    bool add(u16 type, cont::ConstSpan<u8> value) noexcept;
    // USERNAME (under 509 bytes), or REALM, NONCE, SOFTWARE (under 128 characters): well-formed UTF-8.
    bool add_text(u16 type, cont::ConstSpan<u8> text) noexcept;
    bool add_address(u16 type, const Endpoint& endpoint, bool xored) noexcept;
    bool add_error_code(u16 code, cont::ConstSpan<u8> reason) noexcept;
    bool add_types(u16 type, cont::ConstSpan<u16> types) noexcept;
    // MESSAGE-INTEGRITY (HMAC-SHA-1), then optionally MESSAGE-INTEGRITY-SHA256 of `bytes` (16 to 32, a multiple of 4).
    bool add_integrity_sha1(cont::ConstSpan<u8> key) noexcept;
    bool add_integrity_sha256(cont::ConstSpan<u8> key, usize bytes = kStunSha256Bytes) noexcept;
    bool add_fingerprint() noexcept;

    [[nodiscard]] bool ok() const noexcept { return m_ok; }
    // The message so far (empty when not ok()).
    [[nodiscard]] cont::ConstSpan<u8> bytes() const noexcept;

private:
    [[nodiscard]] u8* reserve(u16 type, usize length) noexcept;
    bool fail() noexcept;

    cont::Span<u8> m_out;
    usize m_size = 0U;
    u8 m_stage = 0U; // 0 open, 1 after MESSAGE-INTEGRITY, 2 after MESSAGE-INTEGRITY-SHA256, 3 after FINGERPRINT
    bool m_ok = false;
};

// ---- Transactions (section 6.2) ----

struct StunTimers
{
    u64 initial_rto_ns = 500'000'000U; // the first RTO toward a server with no estimate (section 6.2.1: >= 500 ms)
    u64 min_rto_ns = 500'000'000U;     // the least RTO an estimate gives (decision S80.6)
    u32 requests = 7U;                 // Rc
    u32 last_wait = 16U;               // Rm: the wait after the last request, in RTOs
    u64 reliable_timeout_ns = 39'500'000'000U; // Ti
};

// The RTO a client keeps per server: RFC 6298 over its samples (QuicRtt with no acknowledgement delay), forgotten
// after ten minutes without a transaction (section 6.2.1).
class StunRto
{
public:
    static constexpr u64 kStaleNs = 600'000'000'000U;

    [[nodiscard]] u64 rto_ns(const StunTimers& timers, u64 now_ns) const noexcept;
    // A sample from a transaction answered without a retransmission (Karn's rule: StunTransaction gives none other).
    void on_sample(u64 rtt_ns, u64 now_ns) noexcept;
    // A transaction that ended without a sample (answered after a retransmission, or failed) still keeps the
    // estimate from going stale: staleness counts from the last transaction to the server, not the last sample.
    void on_transaction(u64 now_ns) noexcept { m_last_ns = now_ns; }

private:
    QuicRtt m_rtt;
    u64 m_last_ns = 0U;
};

enum class StunOutcome : u8
{
    Pending,
    Answered,
    TimedOut,
    IntegrityViolated, // every response was discarded for its integrity (section 9.1.4 and 9.2.5)
    Failed,            // the transport failed: a hard ICMP error, a reset connection
    Cancelled,         // cancelled, and its whole schedule passed unanswered: neither success nor failure
};

class StunTransaction
{
public:
    // The request of `method` goes out now; `rto_ns` is the server's StunRto. `reliable` is TCP or TLS: no
    // retransmission.
    void start(const StunId& id, u16 method, bool reliable, u64 rto_ns, const StunTimers& timers, u64 now_ns) noexcept;

    [[nodiscard]] const StunId& id() const noexcept { return m_id; }
    [[nodiscard]] StunOutcome outcome() const noexcept { return m_outcome; }
    [[nodiscard]] u32 sent() const noexcept { return m_sent; }
    // When on_timer must next run (kNeverNs once the transaction ended).
    [[nodiscard]] u64 deadline_ns() const noexcept { return m_deadline_ns; }

    // True when the request must be sent again now; past the last wait the transaction ends TimedOut, or
    // IntegrityViolated when a response came and every one was discarded.
    [[nodiscard]] bool on_timer(u64 now_ns) noexcept;
    // Whether `response` answers this transaction: a success or error response with its ID and method while pending.
    [[nodiscard]] bool matches(const StunMessage& response) const noexcept;
    // The matching response was accepted: the transaction is Answered. The RTT sample, or 0 when the request was
    // sent more than once (Karn's rule).
    [[nodiscard]] u64 on_answer(u64 now_ns) noexcept;
    // The matching response failed its integrity check: discarded, and on a reliable transport the end.
    void on_discarded() noexcept;
    void on_transport_failure() noexcept;
    // Cancels a pending transaction (RFC 8445 sections 7.3.1.4 and 8.1.2): the request is not sent again and silence is
    // not a failure, but a response is still taken until the schedule would have ended, then the outcome is Cancelled.
    void cancel() noexcept;
    [[nodiscard]] bool cancelled() const noexcept { return m_cancelled; }

private:
    StunId m_id;
    u16 m_method = 0U;
    StunTimers m_timers;
    u64 m_start_ns = 0U;
    u64 m_base_rto_ns = 0U;
    u64 m_rto_ns = 0U;
    u64 m_deadline_ns = kNeverNs;
    u32 m_sent = 0U;
    bool m_reliable = false;
    bool m_discarded = false;
    bool m_cancelled = false;
    StunOutcome m_outcome = StunOutcome::Pending;
};

// ---- The Binding method (section 6.3.1.1) ----

// Short-term credentials a server checks (section 9.1): the password of `username`, or false for one not valid now.
class StunCredentials
{
public:
    virtual ~StunCredentials() = default;
    [[nodiscard]] virtual bool password(cont::ConstSpan<u8> username, cont::ConstSpan<u8>& out) const noexcept = 0;
};

struct StunServerConfig
{
    cont::ConstSpan<u8> software;                 // SOFTWARE on every response (valid text); empty for none
    const StunCredentials* credentials = nullptr; // short-term credentials required (ICE); null for none
    cont::ConstSpan<u16> understood;              // the usage's comprehension-required attributes (ICE's PRIORITY)
    usize min_sha256 = kStunSha256Bytes;          // the shortest MESSAGE-INTEGRITY-SHA256 the usage allows
    bool fingerprint = false;                     // FINGERPRINT required on requests and written on responses
};

inline constexpr usize kStunListedUnknown = 32U; // UNKNOWN-ATTRIBUTES a 420 lists at most

// A Binding request as the server judged it before its usage's own rules (ICE's role conflict and nomination).
struct StunBindingRequest
{
    StunMessage message;
    cont::ConstSpan<u8> username;               // USERNAME, read when credentials are required
    cont::ConstSpan<u8> key;                    // the password the request verified under
    StunIntegrity answer = StunIntegrity::None; // what the response carries: the integrity the request authenticated by
    u16 error = 0U;                             // 400, 401 or 420 decided here; 0 when the usage judges the rest
    usize unknowns = 0U;                        // the 420's unknown comprehension-required types (all counted)
    u16 unknown[kStunListedUnknown] = {};
};

// Reads the Binding request in `datagram` and judges it by sections 6.3.1 and 9.1.3: false when nothing is sent (not
// a well-formed STUN message, not a Binding request: an indication refreshes the NAT binding and needs no answer, or
// FINGERPRINT required and absent), else the request with its verdict.
[[nodiscard]] bool stun_judge_binding(cont::ConstSpan<u8> datagram, const StunServerConfig& config,
                                      StunBindingRequest& out) noexcept;
// Writes the response to a judged request into `out`: the request's own error, else `usage_error` (0 for none), else
// a success with `source` as XOR-MAPPED-ADDRESS; then SOFTWARE, the integrity the request authenticated by (a usage's
// error too: its request authenticated) and FINGERPRINT where required. Empty when `out` is too small.
[[nodiscard]] cont::ConstSpan<u8> stun_write_binding_answer(const StunBindingRequest& request, const Endpoint& source,
                                                            u16 usage_error, const StunServerConfig& config,
                                                            cont::Span<u8> out) noexcept;
// Judges and answers the Binding request in `datagram` from `source` into `out` and returns the response, or an empty
// span when nothing is sent (stun_judge_binding refused it, or `out` is too small).
[[nodiscard]] cont::ConstSpan<u8> stun_answer_binding(cont::ConstSpan<u8> datagram, const Endpoint& source,
                                                      const StunServerConfig& config, cont::Span<u8> out) noexcept;

// A Binding success response's reflexive address (section 6.3.3: XOR-MAPPED-ADDRESS present; a comprehension-required
// attribute neither RFC 8489 nor `understood` defines fails the transaction).
[[nodiscard]] bool stun_binding_address(const StunMessage& response, cont::ConstSpan<u16> understood,
                                        Endpoint& out) noexcept;

// ---- The long-term credential mechanism's server (sections 9.2.1, 9.2.2 and 9.2.4) ----

// The long-term credentials a server holds: never a password, only the key made of it (RFC 8656 section 6), and an
// identity a usage keys its state by (TURN's allocations and quotas). The realm is the server's own.
class StunLongTermUsers
{
public:
    virtual ~StunLongTermUsers() = default;
    // The key for `algorithm` (kStunPasswordMd5 or kStunPasswordSha256) of the user `username` names, as USERNAME
    // carries it, and the user's identity; false for no such user now.
    [[nodiscard]] virtual bool key(cont::ConstSpan<u8> username, u16 algorithm, StunKey& key,
                                   u32& user) const noexcept = 0;
    // The same for a USERHASH (section 14.4), asked only of a server offering username anonymity.
    [[nodiscard]] virtual bool key_by_userhash(cont::ConstSpan<u8> userhash, u16 algorithm, StunKey& key,
                                               u32& user) const noexcept = 0;
};

inline constexpr u64 kStunMaxNonceLifetimeNs = 3'600'000'000'000U; // RFC 8656 section 5: a new nonce every hour
// A server's nonce: the cookie, then the base64 of its expiry (4 bytes) and a tag binding it to the source (14 bytes).
inline constexpr usize kStunServerNonceBytes = kStunNonceCookieBytes + 24U;

struct StunLongTermConfig
{
    cont::ConstSpan<u8> realm;                // OpaqueString-prepared (stun_opaque_check), under 128 characters
    const StunLongTermUsers* users = nullptr; // required
    // PASSWORD-ALGORITHMS offered, the preferred first (MD5 and SHA-256 only); empty offers SHA-256, then MD5.
    cont::ConstSpan<u16> algorithms;
    bool anonymity = false;                   // username anonymity offered: USERHASH accepted
    u64 nonce_lifetime_ns = 600'000'000'000U; // 1 s to kStunMaxNonceLifetimeNs
};

// What section 9.2.4's checks decided of a request.
struct StunLongTermVerdict
{
    u16 error = 0U; // 0, or 400, 401 or 438: answer with it (stun_long_term's challenge for 401 and 438)
    // The integrity a response carries: MESSAGE-INTEGRITY-SHA256, or MESSAGE-INTEGRITY for a request processed as
    // MD5 without PASSWORD-ALGORITHM; None while the request has not authenticated.
    StunIntegrity answer = StunIntegrity::None;
    StunKey key;   // the key the request authenticated under
    u32 user = 0U; // its user
};

// Section 9.2.4's server: a stateless nonce per source address and port (section 9.2.4: never the same one for two
// sources), the HMAC-SHA256 of its expiry and the source under a secret drawn at construction, so nothing is kept
// for a client before it authenticates. Sans I/O and allocation-free; time is the caller's monotonic clock.
class StunLongTermServer
{
public:
    // The spans of `config` must outlive the server; ready() is false for a configuration out of its bounds or a
    // provider that fails to draw the secret.
    explicit StunLongTermServer(const StunLongTermConfig& config) noexcept;
    ~StunLongTermServer();
    StunLongTermServer(const StunLongTermServer&) = delete;
    StunLongTermServer& operator=(const StunLongTermServer&) = delete;

    [[nodiscard]] bool ready() const noexcept { return m_ready; }

    // The checks of section 9.2.4, in order, on a parsed request from `source`: no integrity (401), USERNAME or
    // USERHASH, REALM or NONCE missing (400), the password algorithms against the nonce cookie (400), an unknown user
    // (401), the integrity under the user's key (401), then the nonce: this server's, for this source, not expired
    // (438).
    void judge(const StunMessage& request, const Endpoint& source, u64 now_ns, StunLongTermVerdict& out) const noexcept;
    // Adds what a 401 or 438 carries after its ERROR-CODE: REALM, a fresh NONCE for `source` and PASSWORD-ALGORITHMS.
    bool challenge(StunWriter& writer, const Endpoint& source, u64 now_ns) const noexcept;
    // Ends a response to a request that authenticated with the integrity `verdict` names.
    bool seal(StunWriter& writer, const StunLongTermVerdict& verdict) const noexcept;

private:
    void make_nonce(u32 expiry, const Endpoint& source, cont::Span<u8, kStunServerNonceBytes> out) const noexcept;
    [[nodiscard]] bool nonce_valid(cont::ConstSpan<u8> nonce, const Endpoint& source, u64 now_ns) const noexcept;

    StunLongTermConfig m_config;
    u8 m_secret[kStunSha256Bytes] = {};
    u8 m_algorithms[16] = {}; // PASSWORD-ALGORITHMS as sent: at most two entries of 4 bytes
    usize m_algorithms_size = 0U;
    u32 m_features = 0U;
    bool m_ready = false;
};

// ---- The client (sections 6.3.3, 6.3.4, 9.1.4, 9.1.5, 9.2.3 and 9.2.5) ----

enum class StunMechanism : u8
{
    None,      // no credentials: responses are taken as they come (a public server's Binding)
    ShortTerm, // section 9.1: USERNAME and the password itself as the key (ICE)
    LongTerm,  // section 9.2: a challenge, then REALM, NONCE and a key from username, realm and password (TURN)
};

struct StunClientConfig
{
    StunMechanism mechanism = StunMechanism::None;
    cont::ConstSpan<u8> username;    // as USERNAME carries it (short-term: ICE's "rfrag:lfrag")
    cont::ConstSpan<u8> password;    // short-term: the key itself; long-term: OpaqueString-prepared
    cont::ConstSpan<u16> understood; // the usage's comprehension-required attributes
    // Long-term: the password algorithms this client supports; the first of the server's list among them is used
    // (section 9.2.5). Empty means MD5 and SHA-256.
    cont::ConstSpan<u16> algorithms;
    // Long-term: SHA-256 whenever the server's list offers it beside MD5, whatever the list's order (a usage's rule:
    // RFC 8656 section 6 for TURN).
    bool sha256_first = false;
    // Short-term: what the first request carries (the usage's external indication, section 9.1.2); Both otherwise.
    StunIntegrity integrity = StunIntegrity::Both;
    usize min_sha256 = kStunSha256Bytes; // the shortest MESSAGE-INTEGRITY-SHA256 the usage allows in a response
    bool fingerprint = false;            // FINGERPRINT written on requests and required on responses
};

// One logical request across the transactions that carry it (a challenge's or a 5xx's retry), and what the current
// transaction's request carried.
struct StunAttempt
{
    // Section 6.3.4 limits 5xx resends to 4. RFC 8489 bounds no challenge (401, 438) retries; four guard a client
    // against a server that never stops challenging (decision S80.8).
    static constexpr u32 kMaxServerErrors = 4U;
    static constexpr u32 kMaxChallenges = 4U;

    StunIntegrity sent = StunIntegrity::None; // the integrity attributes the request carried
    u32 generation = 0U;                      // the client's credentials it carried (StunClient::seal)
    u32 server_errors = 0U;
    u32 challenges = 0U;
};

enum class StunReplyKind : u8
{
    Ignored,   // not this transaction's response (or no FINGERPRINT where required): nothing changed
    Discarded, // dropped as section 9 requires: the transaction continues, or ended IntegrityViolated
    Accepted,  // an authenticated success response that may be processed
    Retry,     // the transaction ended; seal and send the request again in a new transaction
    Failed,    // the transaction ended and the request failed
};

enum class StunFailure : u8
{
    None,
    Rejected,          // an error code the default rules fail (3xx, 4xx, 6xx): `error` holds it
    UnknownAttributes, // a comprehension-required attribute neither RFC 8489 nor the usage defines
    NoErrorCode,       // an error response without a well-formed ERROR-CODE
    BidDown,           // a challenge whose nonce cookie promises PASSWORD-ALGORITHMS that are absent
    NoAlgorithm,       // PASSWORD-ALGORITHMS without one this client supports
    Unusable,          // a challenge without REALM or NONCE, or whose text cannot make a key or be echoed
    Refused,           // a 401 to credentials this client cannot change (section 9.2.5)
    StaleNonce,        // a 438 repeating the nonce the request carried
    Challenges,        // kMaxChallenges challenge retries spent
    ServerErrors,      // kMaxServerErrors 5xx resends spent
};

struct StunReply
{
    StunReplyKind kind = StunReplyKind::Ignored;
    StunFailure failure = StunFailure::None;
    u16 error = 0U;  // the response's ERROR-CODE, 0 for none
    u64 rtt_ns = 0U; // the RTT sample for the server's StunRto, 0 for none (Karn's rule)
};

// What a client learns of one server (one IP address and port, section 9.1.5) from its responses: which integrity it
// answers with and, under long-term credentials, the realm, nonce, password algorithms and key it challenged with.
// Sans I/O like the transaction: a request is sealed into a StunWriter and each response judged.
class StunClient
{
public:
    // The spans of `config` must outlive the client.
    explicit StunClient(const StunClientConfig& config) noexcept;
    ~StunClient();
    StunClient(const StunClient&) = delete;
    StunClient& operator=(const StunClient&) = delete;

    // Targets the client at new credentials (an ICE agent's peer once known, or an ICE restart), forgetting everything
    // learnt; the spans of `config` must outlive the client.
    void reset(const StunClientConfig& config) noexcept;

    // Ends a request in `writer`: USERNAME or USERHASH, REALM, NONCE and the password algorithms where the
    // mechanism has them, the integrity this server is known to answer, and FINGERPRINT; records in `attempt` what the
    // request carried. The first long-term request carries no credentials (section 9.2.3.1). False when the writer
    // fails (a username too long for USERNAME, storage too small).
    bool seal(StunWriter& writer, StunAttempt& attempt) noexcept;

    // Judges `response` for `transaction`, whose request `attempt` describes, and moves the transaction: section 9's
    // challenges and integrity first, then the comprehension-required attributes and the error classes.
    [[nodiscard]] StunReply on_response(StunAttempt& attempt, StunTransaction& transaction, const StunMessage& response,
                                        u64 now_ns) noexcept;

    // The integrity the next request carries (section 9.1.5 and 9.2.3.2).
    [[nodiscard]] StunIntegrity integrity() const noexcept;
    [[nodiscard]] bool challenged() const noexcept { return m_realm_size != 0U; }

private:
    // A 401's or 438's verdict (section 9.2.5): None when the request may be sealed again and retried.
    [[nodiscard]] StunFailure challenge(StunAttempt& attempt, const StunMessage& response, bool stale) noexcept;
    // Takes a challenge's REALM, NONCE and PASSWORD-ALGORITHMS and makes the key: None, or why it cannot.
    [[nodiscard]] StunFailure learn(const StunMessage& challenge) noexcept;
    // The key the request `attempt` describes was sealed with: one learnt after it keeps the one before.
    [[nodiscard]] cont::ConstSpan<u8> key(const StunAttempt& attempt) const noexcept;

    StunClientConfig m_config;
    StunIntegrity m_integrity = StunIntegrity::Both;
    StunKey m_key;
    StunKey m_old_key;
    u32 m_generation = 0U;     // counts the challenges learnt
    u32 m_key_generation = 0U; // the generation m_key was made at
    u16 m_algorithm = 0U;      // PASSWORD-ALGORITHM, 0 when the server offered no list (MD5, section 9.2.2)
    bool m_userhash = false;   // the nonce cookie's username anonymity
    usize m_realm_size = 0U;
    usize m_nonce_size = 0U;
    usize m_algorithms_size = 0U; // PASSWORD-ALGORITHMS as received, 0 when absent
    u8 m_realm[kStunMaxReadText] = {};
    u8 m_nonce[kStunMaxReadText] = {};
    u8 m_algorithms[kStunMaxReadText] = {};
    u8 m_hash[kStunUserhashBytes] = {};
};

} // namespace crd::net
