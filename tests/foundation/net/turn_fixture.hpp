#pragma once

// What the TURN tests share (NET-REACH; docs/design/network-foundation.md#turn): text as bytes, and two long-term
// users of one realm, their keys made from their passwords at each lookup as a server would read stored keys.

#include "ingress_fixture.hpp"

#include <crd/net/register_ids.hpp>
#include <crd/net/stun.hpp>

#include <cstring>

namespace crd::net::testing
{

inline cont::ConstSpan<u8> text(const char* value)
{
    return cont::ConstSpan<u8>(reinterpret_cast<const u8*>(value), std::strlen(value));
}

inline constexpr const char* kRealm = "relay.example";

class Users final : public StunLongTermUsers
{
public:
    bool key(cont::ConstSpan<u8> username, u16 algorithm, StunKey& key, u32& user) const noexcept override
    {
        for (u32 index = 0U; index < 2U; ++index)
        {
            if (same(username, text(kNames[index])))
            {
                user = index + 1U;
                return stun_long_term_key(algorithm, username, text(kRealm), text(kPasswords[index]), key) ==
                       StunTextError::None;
            }
        }
        return false;
    }

    bool key_by_userhash(cont::ConstSpan<u8> userhash, u16 algorithm, StunKey& key, u32& user) const noexcept override
    {
        for (u32 index = 0U; index < 2U; ++index)
        {
            u8 hash[kStunUserhashBytes] = {};
            if (stun_userhash(text(kNames[index]), text(kRealm), hash) == StunTextError::None &&
                same(userhash, cont::ConstSpan<u8>(hash, kStunUserhashBytes)))
            {
                return this->key(text(kNames[index]), algorithm, key, user);
            }
        }
        return false;
    }

    static constexpr const char* kNames[2] = {"alice", "bob"};
    static constexpr const char* kPasswords[2] = {"wonderland", "builder"};
};

inline const Users kUsers;

inline StunLongTermConfig auth_config(bool anonymity = false, cont::ConstSpan<u16> algorithms = {})
{
    StunLongTermConfig config;
    config.realm = text(kRealm);
    config.users = &kUsers;
    config.algorithms = algorithms;
    config.anonymity = anonymity;
    return config;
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
