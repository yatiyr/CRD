#pragma once

// crd-core -- base64 (RFC 4648 section 4, the standard alphabet with padding). The one owner of the alphabet: the
// WebSocket opening handshake's keys and accept values (RFC 6455) and STUN's nonce cookie (RFC 8489 section 9.2)
// read and write it here. Header-only, constexpr, no allocation.

#include <crd/core/types.hpp>

namespace crd
{

// The characters base64 writes for `n` bytes: 4 for every 3, the last group padded.
[[nodiscard]] constexpr usize base64_encoded_size(usize n) noexcept
{
    return ((n + 2U) / 3U) * 4U;
}

// The value (0 to 63) of a character of the alphabet, or 64 for any other byte, the padding '=' included.
[[nodiscard]] constexpr u32 base64_value(u8 c) noexcept
{
    if (c >= 'A' && c <= 'Z')
    {
        return static_cast<u32>(c - 'A');
    }
    if (c >= 'a' && c <= 'z')
    {
        return static_cast<u32>(c - 'a') + 26U;
    }
    if (c >= '0' && c <= '9')
    {
        return static_cast<u32>(c - '0') + 52U;
    }
    if (c == '+')
    {
        return 62U;
    }
    return (c == '/') ? 63U : 64U;
}

// Writes the base64 of `bytes` (`n` long) into `out`, which holds base64_encoded_size(n) bytes, and returns that size.
constexpr usize base64_encode(const u8* bytes, usize n, u8* out) noexcept
{
    constexpr char alphabet[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/"; // NOLINT
    usize to = 0U;
    usize at = 0U;
    for (; at + 3U <= n; at += 3U)
    {
        const u32 group = (u32{bytes[at]} << 16U) | (u32{bytes[at + 1U]} << 8U) | u32{bytes[at + 2U]};
        out[to++] = static_cast<u8>(alphabet[(group >> 18U) & 0x3FU]);
        out[to++] = static_cast<u8>(alphabet[(group >> 12U) & 0x3FU]);
        out[to++] = static_cast<u8>(alphabet[(group >> 6U) & 0x3FU]);
        out[to++] = static_cast<u8>(alphabet[group & 0x3FU]);
    }
    const usize left = n - at;
    if (left != 0U)
    {
        u32 group = u32{bytes[at]} << 16U;
        group |= (left == 2U) ? u32{bytes[at + 1U]} << 8U : 0U;
        out[to++] = static_cast<u8>(alphabet[(group >> 18U) & 0x3FU]);
        out[to++] = static_cast<u8>(alphabet[(group >> 12U) & 0x3FU]);
        out[to++] = (left == 2U) ? static_cast<u8>(alphabet[(group >> 6U) & 0x3FU]) : static_cast<u8>('=');
        out[to++] = static_cast<u8>('=');
    }
    return to;
}

} // namespace crd
