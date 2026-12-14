#pragma once

// What the TURN tests share (NET-REACH; docs/design/network-foundation.md#turn): turn_users.hpp's text as bytes and
// long-term users, forged answers, and a real server's and its client's configurations.

#include "ingress_fixture.hpp"
#include "turn_users.hpp"

#include <crd/net/register_ids.hpp>
#include <crd/net/stun.hpp>
#include <crd/net/turn.hpp>
#include <crd/net/turn_host.hpp>

namespace crd::net::testing
{

// S85's server host answering on `listener`, relaying from `relay` (its one relayed family) to `peers`, kUsers its
// users. The configuration names `listener` and `peers`, which outlive it.
inline TurnHostConfig relaying_server(const Endpoint& listener, const IpAddress& relay, const IpPrefix& peers)
{
    TurnHostConfig config;
    config.server.auth = auth_config();
    config.server.peers.allow = cont::ConstSpan<IpPrefix>(&peers, 1U);
    config.listeners = cont::ConstSpan<Endpoint>(&listener, 1U);
    (relay.family == AddressFamily::V6 ? config.relay_v6 : config.relay_v4) = relay;
    config.slot_bytes = 1500U;
    return config;
}

// A client of `server` as kUsers' first user, asking for a relayed address of `family` and, with `dont_fragment`,
// DONT-FRAGMENT.
inline TurnClientConfig first_user_entry(const Endpoint& server, AddressFamily family = AddressFamily::V4,
                                         bool dont_fragment = false)
{
    TurnClientConfig entry;
    entry.server = server;
    entry.families = (family == AddressFamily::V6) ? TurnFamilies::V6 : TurnFamilies::Default;
    entry.stun.mechanism = StunMechanism::LongTerm;
    entry.stun.username = text(Users::kNames[0]);
    entry.stun.password = text(Users::kPasswords[0]);
    entry.dont_fragment = dont_fragment;
    return entry;
}

// A server's answers forged under the user's SHA-256 key: the next `count` requests of `method` answered with `code`,
// either in place of the server's success (rewrite: the server acted, as section 12.3's out-of-sync server's 400) or
// before the server sees them (refuse: it did nothing, as a 508 or a 5xx).
class AnswerForge
{
public:
    // Arms it for `user` of kUsers; false for an unknown one.
    [[nodiscard]] bool arm(u16 method_, u16 code_, u32 count_, u32 user = 0U) noexcept
    {
        method = method_;
        code = code_;
        count = count_;
        return user < 2U && stun_long_term_key(iana::kStunPasswordSha256, text(Users::kNames[user]), text(kRealm),
                                               text(Users::kPasswords[user]), m_key) == StunTextError::None;
    }

    // The answer to send in place of `bytes`: forged for a success to `method`, else `bytes` as they are.
    [[nodiscard]] cont::ConstSpan<u8> rewrite(cont::ConstSpan<u8> bytes, u32& faults) noexcept
    {
        StunMessage message;
        if (count == 0U || message.parse(bytes) != StunRefusal::None || message.method() != method ||
            message.klass() != StunClass::Success)
        {
            return bytes;
        }
        return forge(message.id(), faults);
    }

    // The answer to a request of `method`, which the server then never sees; empty for any other.
    [[nodiscard]] cont::ConstSpan<u8> refuse(cont::ConstSpan<u8> request, u32& faults) noexcept
    {
        StunMessage message;
        if (count == 0U || message.parse(request) != StunRefusal::None || message.method() != method ||
            message.klass() != StunClass::Request)
        {
            return {};
        }
        return forge(message.id(), faults);
    }

    u16 method = 0U;
    u16 code = 0U;
    u32 count = 0U;  // answers still to forge
    u32 forged = 0U; // forged so far
private:
    // A forge that does not fit counts in `faults`.
    cont::ConstSpan<u8> forge(const StunId& id, u32& faults) noexcept
    {
        --count;
        ++forged;
        StunWriter writer(m_bytes, method, StunClass::Error, id);
        static_cast<void>(writer.add_error_code(code, stun_reason_phrase(code)));
        static_cast<void>(writer.add_integrity_sha256(m_key.span()));
        faults += writer.ok() ? 0U : 1U;
        return writer.bytes();
    }

    StunKey m_key;
    u8 m_bytes[256] = {};
};

} // namespace crd::net::testing
