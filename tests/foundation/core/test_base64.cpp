// crd-core -- base64 (RFC 4648) and the UTF-8 well-formedness walk: RFC 4648 section 10's vectors, every byte's
// alphabet value, and utf8_valid over each class of ill-formed sequence.

#include <crd/core/base64.hpp>
#include <crd/core/utf8.hpp>

#include <catch2/catch_test_macros.hpp>
#include <cstring>

namespace
{
using crd::u32;
using crd::u8;
using crd::usize;

TEST_CASE("base64 writes RFC 4648's vectors and reads its own alphabet back", "[core][base64]")
{
    struct Case
    {
        const char* text;
        const char* base64;
    };
    for (const Case& c : {Case{"", ""}, Case{"f", "Zg=="}, Case{"fo", "Zm8="}, Case{"foo", "Zm9v"},
                          Case{"foob", "Zm9vYg=="}, Case{"fooba", "Zm9vYmE="}, Case{"foobar", "Zm9vYmFy"}})
    {
        const usize n = std::strlen(c.text);
        u8 out[16] = {};
        REQUIRE(crd::base64_encoded_size(n) == std::strlen(c.base64));
        CHECK(crd::base64_encode(reinterpret_cast<const u8*>(c.text), n, out) == std::strlen(c.base64));
        CHECK(std::memcmp(out, c.base64, std::strlen(c.base64)) == 0);
    }
    // Every byte: the 64 characters of the alphabet read as their index, everything else (padding included) as 64.
    const char alphabet[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    u32 members = 0U;
    for (u32 c = 0U; c < 256U; ++c)
    {
        const char* at = (c == 0U) ? nullptr : std::strchr(alphabet, static_cast<int>(c));
        const u32 value = crd::base64_value(static_cast<u8>(c));
        if (at != nullptr)
        {
            ++members;
            CHECK(value == static_cast<u32>(at - alphabet));
        }
        else
        {
            CHECK(value == 64U);
        }
    }
    CHECK(members == 64U);
    // The encoder writes into exactly base64_encoded_size bytes: nothing past it.
    u8 bytes[3] = {0xFBU, 0xFFU, 0xBFU};
    u8 out[5] = {0U, 0U, 0U, 0U, 0xEEU};
    CHECK(crd::base64_encode(bytes, 3U, out) == 4U);
    CHECK(std::memcmp(out, "+/+/", 4U) == 0);
    CHECK(out[4] == 0xEEU);
}

TEST_CASE("utf8_valid accepts well-formed text and refuses each ill-formed class", "[core][utf8]")
{
    struct Case
    {
        const char* bytes;
        bool valid;
    };
    for (const Case& c : {Case{"", true}, Case{"plain ASCII", true}, Case{"\xC3\xA7\xC4\x9F\xC4\xB1", true},
                          Case{"\xE3\x83\x9E\xF0\x9F\x98\x80", true}, Case{"\x80", false}, Case{"\xC0\xAF", false},
                          Case{"\xE0\x80\xAF", false}, Case{"\xED\xA0\x80", false}, Case{"\xF4\x90\x80\x80", false},
                          Case{"ok\xC3", false}, Case{"\xF0\x9F\x98", false}})
    {
        CHECK(crd::utf8_valid(reinterpret_cast<const u8*>(c.bytes), std::strlen(c.bytes)) == c.valid);
    }
}

} // namespace
