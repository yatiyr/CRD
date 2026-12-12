#pragma once

// Shell commands for crd-net's real-kernel cases ([.netns]: interfaces and addresses in a private network namespace,
// test_host_watch.cpp and test_ice_host.cpp). Linux only.

#include <catch2/catch_test_macros.hpp>
#include <cstdlib>

namespace crd::net::testing
{

inline void sh(const char* command)
{
    INFO(command);
    REQUIRE(std::system(command) == 0);
}

// Runs `command`, whose failure is no error: it removes what an earlier run may have left.
inline void sh_cleanup(const char* command)
{
    const int status = std::system(command); // glibc's system() warns when its result is discarded, cast or not
    static_cast<void>(status);
}

} // namespace crd::net::testing
