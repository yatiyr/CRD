#pragma once

// What the TURN tests share (NET-REACH; docs/design/network-foundation.md#turn): text as bytes, and two long-term
// users of one realm, their keys made from their passwords at each lookup as a server would read stored keys.

#include "ingress_fixture.hpp"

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

} // namespace crd::net::testing
