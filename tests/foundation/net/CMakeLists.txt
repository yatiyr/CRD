# crd-net tests (NET-STD, NET.3, 4.2a): the negotiation codec, the identifiers generated from the standards register, the
# generated wire formats, whose test schema holds quantised fields (crd-net-quantized) and fills the S18 artefact
# (crd-crypto), frames, admission, quotas and reassembly, integrity hashes and padding, state hashes and baseline deltas;
# 4.2a's addresses and UDP sockets on the host's loopback, QUIC headers, admission stages S1 to S3 and the I/O loop,
# QUIC frames and transport parameters, QUIC packets per level, acknowledgements and loss recovery, byte streams and
# flow control, the connection's stream set and datagrams, the connection carrying them, the server behind the
# ingress and the client's host, byte-stream sockets on the loopback and QMux over them, also as WebSocket tunnels over
# HTTP/2 and HTTP/3; NET-PATH's congestion control (BBRv3 with its delivery rate samples, Prague and SCReAM v2 over a
# simulated bottleneck), pacing and ECN, alone and in the connection, and the scheduled handovers of LEO links.
add_executable(crd-net-tests
    test_admission.cpp
    test_bbr.cpp
    test_channel_link.cpp
    test_coded_frames.cpp
    test_congestion.cpp
    test_delivery_rate.cpp
    test_delta.cpp
    test_endpoint.cpp
    test_frame_integrity.cpp
    test_handover.cpp
    test_hpack.cpp
    test_http2.cpp
    test_http3.cpp
    test_http3_webtransport.cpp
    test_webtransport.cpp
    test_websocket.cpp
    test_websocket_tunnel.cpp
    test_http_fields.cpp
    test_http_message.cpp
    test_ingress.cpp
    test_io_loop.cpp
    test_negotiation.cpp
    test_prague.cpp
    test_coupled_congestion.cpp
    test_scream.cpp
    test_gcc.cpp
    test_gcc_probe.cpp
    test_qmux.cpp
    test_qmux_host.cpp
    test_qmux_http2.cpp
    test_qpack.cpp
    test_quic_client.cpp
    test_quic_congestion.cpp
    test_quic_connection.cpp
    test_quic_connection_ids.cpp
    test_quic_datagram.cpp
    test_quic_ecn.cpp
    test_quic_frame.cpp
    test_quic_keyed.cpp
    test_ice.cpp
    test_ice_gather.cpp
    test_ice_host.cpp
    test_ice_sdp.cpp
    test_host_watch.cpp
    test_quic_packet.cpp
    test_quic_path.cpp
    test_quic_path_control.cpp
    test_quic_pmtu.cpp
    test_quic_recovery.cpp
    test_quic_server.cpp
    test_quic_stream.cpp
    test_quic_stream_set.cpp
    test_quic_transport_parameters.cpp
    test_register_ids.cpp
    test_state_hash.cpp
    test_stun.cpp
    test_turn.cpp
    test_turn_host.cpp
    test_turn_stream.cpp
    test_stream_poller.cpp
    test_stream_socket.cpp
    test_ticket_cache.cpp
    test_udp.cpp
    test_socket_poller.cpp
    test_udp_ring.cpp
    test_udp_rio.cpp
    test_udp_zero_copy.cpp
    test_wire.cpp
)

# RFC 9001's sample packets (quic_vectors.hpp) are shared with crd-crypto's packet protection tests.
target_include_directories(crd-net-tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}" "${CMAKE_CURRENT_SOURCE_DIR}/../crypto")

target_link_libraries(crd-net-tests PRIVATE
    crd-core
    crd-compression
    crd-containers
    crd-crypto
    crd-net
    crd-net-quantized
    # WallClock::pin: the QUIC and QMux fixtures' tickets on a pinned clock (quic_connection_fixture.hpp); TickClock,
    # which the finer waits time themselves on (test_udp.cpp)
    crd-time
    Catch2::Catch2WithMain
)

crd_enable_default_pch(crd-net-tests)
crd_discover_tests(crd-net-tests)

# The real-kernel path cases ([.netns], router_namespace_fixture.hpp): a router between private network namespaces
# sends Packet Too Big to crd-net's sockets and QUIC hosts (CRD_BUILD_NET_NAMESPACE_TESTS, the root CMakeLists).
if(CRD_BUILD_NET_NAMESPACE_TESTS)
    if(NOT CMAKE_SYSTEM_NAME STREQUAL "Linux")
        message(FATAL_ERROR "[net-namespaces] network namespaces are Linux's")
    endif()
    add_test(NAME crd-net-router-namespace COMMAND unshare -Urn $<TARGET_FILE:crd-net-tests> "[.netns]")
    set_tests_properties(crd-net-router-namespace PROPERTIES TIMEOUT 600 LABELS "net")
endif()

# Linux's sockets receive and send zero-copy through io_uring where the host runs it; every real-socket case runs
# again on recvmmsg and sendmmsg (CRD_NET_UDP_RING=0), the router's namespaces too where this tree builds them.
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    add_test(NAME crd-net-udp-recvmmsg
             COMMAND crd-net-tests --filenames-as-tags
                     "[#test_udp]~[.netns],[#test_udp_ring]~[.netns],[#test_udp_zero_copy]~[.netns]"
                     "[#test_io_loop],[#test_quic_client]~[.netns]")
    set_tests_properties(crd-net-udp-recvmmsg PROPERTIES TIMEOUT 600 LABELS "net" ENVIRONMENT "CRD_NET_UDP_RING=0")
    if(CRD_BUILD_NET_NAMESPACE_TESTS)
        add_test(NAME crd-net-router-namespace-recvmmsg COMMAND unshare -Urn $<TARGET_FILE:crd-net-tests> "[.netns]")
        set_tests_properties(crd-net-router-namespace-recvmmsg PROPERTIES TIMEOUT 600 LABELS "net"
                             ENVIRONMENT "CRD_NET_UDP_RING=0")
    endif()
endif()

# Windows keeps a host's ready set (stream hosts, datagram pollers) on a completion port: socket notifications where
# the host has them, AFD's poll before build 20348. AFD's poll (CRD_NET_STREAM_QUEUE=afd) and the poll set a refused
# port falls back to (CRD_NET_STREAM_QUEUE=0) run every stream and datagram poller case again; the poll set's arm also
# keeps one socket's wait in WSAPoll(), so it runs the socket cases too.
if(WIN32)
    add_test(NAME crd-net-stream-afd-poll
             COMMAND crd-net-tests --filenames-as-tags "[#test_stream_poller],[#test_qmux_host]"
                     "[#test_socket_poller],[#test_turn_host],[#test_turn_stream]")
    set_tests_properties(crd-net-stream-afd-poll PROPERTIES TIMEOUT 600 LABELS "net"
                         ENVIRONMENT "CRD_NET_STREAM_QUEUE=afd")
    add_test(NAME crd-net-stream-poll-set
             COMMAND crd-net-tests --filenames-as-tags
                     "[#test_stream_poller],[#test_qmux_host],[#test_stream_socket],[#test_socket_poller]"
                     "[#test_turn_host],[#test_turn_stream]")
    set_tests_properties(crd-net-stream-poll-set PROPERTIES TIMEOUT 600 LABELS "net"
                         ENVIRONMENT "CRD_NET_STREAM_QUEUE=0")
endif()

# The register identifiers header is scripts/gen-register-ids.py's output for cmake/standards-register.json.
find_package(Python3 COMPONENTS Interpreter)
if(Python3_FOUND)
    add_test(NAME crd-net-register-ids-drift
             COMMAND Python3::Interpreter "${CMAKE_SOURCE_DIR}/scripts/gen-register-ids.py" --check
                     --root "${CMAKE_SOURCE_DIR}")
    set_tests_properties(crd-net-register-ids-drift PROPERTIES TIMEOUT 120 ENVIRONMENT "PYTHONUTF8=1")
    # The wire formats are scripts/gen-wire-schemas.py's output for their authored schemas, and the generator's own
    # refusals (recursion, a changed revision, a bound that does not fit, ...) hold it.
    add_test(NAME crd-net-wire-schemas-drift
             COMMAND Python3::Interpreter "${CMAKE_SOURCE_DIR}/scripts/gen-wire-schemas.py" --check
                     --root "${CMAKE_SOURCE_DIR}")
    set_tests_properties(crd-net-wire-schemas-drift PROPERTIES TIMEOUT 120 ENVIRONMENT "PYTHONUTF8=1")
    add_test(NAME crd-net-wire-schemas-tool
             COMMAND Python3::Interpreter "${CMAKE_SOURCE_DIR}/scripts/test-wire-schemas.py")
    set_tests_properties(crd-net-wire-schemas-tool PROPERTIES TIMEOUT 120 ENVIRONMENT "PYTHONUTF8=1")
    # The board's --netem link: the spec it refuses, the setup it installs and proves, and the counter check that fails
    # a run whose trains reached netem whole or whose drops were its queue's (quic_board.py's Link; no build, no
    # namespace).
    add_test(NAME crd-net-quic-board-link
             COMMAND Python3::Interpreter "${CMAKE_CURRENT_SOURCE_DIR}/interop/test_quic_board.py")
    set_tests_properties(crd-net-quic-board-link PROPERTIES TIMEOUT 120 ENVIRONMENT "PYTHONUTF8=1")
endif()

# The negotiation decoder and handshake under the bounded fuzz harness, with its committed corpus.
add_subdirectory(fuzz)

# The stream host board (NET-REACH, S87): TcpPoller and QmuxHost connections echoing small messages on the loopback, in
# one process whose CPU is both ends'; scripts/ab-board.py interleaves builds of it. The check runs each host short.
add_executable(crd-stream-board interop/cerid_stream_board.cpp)
target_link_libraries(crd-stream-board PRIVATE crd-core crd-containers crd-crypto crd-memory crd-net)
foreach(_crd_host poller qmux)
    add_test(NAME crd-net-stream-board-${_crd_host}
             COMMAND crd-stream-board --host ${_crd_host} --connections 16 --exchanges 50 --bytes 512)
    set_tests_properties(crd-net-stream-board-${_crd_host} PROPERTIES TIMEOUT 120 LABELS "net")
endforeach()

# crd-net's end of the QUIC and HTTP/3 interoperability tests, whichever peers this configuration builds.
if(CRD_BUILD_QUIC_VS_NGTCP2 OR CRD_BUILD_QUIC_VS_PICOQUIC OR CRD_BUILD_QUIC_VS_MSQUIC OR CRD_BUILD_HTTP3_VS_QUICHE OR
   CRD_BUILD_WEBTRANSPORT_VS_QUINN OR CRD_BUILD_QMUX_VS_CRATE)
    add_executable(crd-quic-peer interop/cerid_quic_peer.cpp)
    target_link_libraries(crd-quic-peer PRIVATE crd-core crd-containers crd-crypto crd-memory crd-net)
    # crd-net's end of the transport budget board (quic_board.py), beside the peers it is measured against.
    add_executable(crd-quic-board interop/cerid_quic_board.cpp)
    target_link_libraries(crd-quic-board PRIVATE crd-core crd-containers crd-crypto crd-memory crd-net)
endif()

# The QUIC and HTTP/3 interoperability tests against ngtcp2 and nghttp3 (CRD_BUILD_QUIC_VS_NGTCP2): crd-ngtcp2-quic-peer
# links ngtcp2, nghttp3 and the peers' OpenSSL alone, and quic_interop.py and http3_interop.py run it against
# crd-quic-peer over the loopback.
if(CRD_BUILD_QUIC_VS_NGTCP2)
    include(ExternalProject)
    find_package(Python3 COMPONENTS Interpreter REQUIRED)
    find_package(Threads REQUIRED)
    find_package(ZLIB REQUIRED)
    cmake_host_system_information(RESULT interop_jobs QUERY NUMBER_OF_LOGICAL_CORES)
    crd_pin(ngtcp2_version packages ngtcp2 version)
    # The two HAVE_ values answer the probes ngtcp2's configure would link: this OpenSSL is static and needs zstd and
    # zlib, which that probe does not name.
    set(ngtcp2_prefix "${CMAKE_BINARY_DIR}/_deps/ngtcp2-peer-${ngtcp2_version}")
    set(ngtcp2_libraries "${ngtcp2_prefix}/install/lib/libngtcp2_crypto_ossl.a" "${ngtcp2_prefix}/install/lib/libngtcp2.a")
    ExternalProject_Add(crd-ngtcp2-build
        SOURCE_DIR "${ngtcp2_SOURCE_DIR}"
        PREFIX "${ngtcp2_prefix}"
        BINARY_DIR "${ngtcp2_prefix}/build"
        INSTALL_DIR "${ngtcp2_prefix}/install"
        CMAKE_ARGS "-DCMAKE_C_COMPILER=${CMAKE_C_COMPILER}" -DCMAKE_BUILD_TYPE=Release
                   "-DCMAKE_INSTALL_PREFIX=<INSTALL_DIR>" -DCMAKE_INSTALL_LIBDIR=lib -DENABLE_LIB_ONLY=ON
                   -DENABLE_SHARED_LIB=OFF -DENABLE_STATIC_LIB=ON -DENABLE_OPENSSL=ON -DBUILD_TESTING=OFF
                   "-DOPENSSL_ROOT_DIR=${CRD_OPENSSL_PEER_ROOT}" -DOPENSSL_USE_STATIC_LIBS=ON
                   -DHAVE_SSL_PROVIDE_QUIC_DATA=0 -DHAVE_SSL_SET_QUIC_TLS_CBS=1
        BUILD_COMMAND "${CMAKE_COMMAND}" --build <BINARY_DIR> --parallel ${interop_jobs}
        DEPENDS crd-openssl-peer-build
        BUILD_BYPRODUCTS ${ngtcp2_libraries})
    crd_pin(nghttp3_version packages nghttp3 version)
    set(nghttp3_prefix "${CMAKE_BINARY_DIR}/_deps/nghttp3-peer-${nghttp3_version}")
    set(nghttp3_library "${nghttp3_prefix}/install/lib/libnghttp3.a")
    ExternalProject_Add(crd-nghttp3-build
        SOURCE_DIR "${nghttp3_SOURCE_DIR}"
        PREFIX "${nghttp3_prefix}"
        BINARY_DIR "${nghttp3_prefix}/build"
        INSTALL_DIR "${nghttp3_prefix}/install"
        CMAKE_ARGS "-DCMAKE_C_COMPILER=${CMAKE_C_COMPILER}" "-DCMAKE_CXX_COMPILER=${CMAKE_CXX_COMPILER}"
                   -DCMAKE_BUILD_TYPE=Release "-DCMAKE_INSTALL_PREFIX=<INSTALL_DIR>" -DCMAKE_INSTALL_LIBDIR=lib
                   -DENABLE_LIB_ONLY=ON -DENABLE_SHARED_LIB=OFF -DENABLE_STATIC_LIB=ON -DBUILD_TESTING=OFF
        BUILD_COMMAND "${CMAKE_COMMAND}" --build <BINARY_DIR> --parallel ${interop_jobs}
        BUILD_BYPRODUCTS ${nghttp3_library})
    add_executable(crd-ngtcp2-quic-peer interop/ngtcp2_quic_peer.c interop/ngtcp2_http3.c)
    add_dependencies(crd-ngtcp2-quic-peer crd-ngtcp2-build crd-nghttp3-build crd-openssl-peer-build)
    target_include_directories(crd-ngtcp2-quic-peer PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/../crypto/interop")
    target_include_directories(crd-ngtcp2-quic-peer SYSTEM PRIVATE "${ngtcp2_prefix}/install/include"
                                                                    "${nghttp3_prefix}/install/include"
                                                                    "${CRD_OPENSSL_PEER_ROOT}/include")
    target_link_libraries(crd-ngtcp2-quic-peer PRIVATE ${ngtcp2_libraries} "${nghttp3_library}" ${CRD_OPENSSL_PEER_LINK})
    set_target_properties(crd-ngtcp2-quic-peer PROPERTIES INTERPROCEDURAL_OPTIMIZATION OFF)

    add_test(NAME crd-net-quic-interop-ngtcp2
             COMMAND Python3::Interpreter "${CMAKE_CURRENT_SOURCE_DIR}/interop/quic_interop.py"
                     --cerid "$<TARGET_FILE:crd-quic-peer>" --ngtcp2 "$<TARGET_FILE:crd-ngtcp2-quic-peer>")
    set_tests_properties(crd-net-quic-interop-ngtcp2 PROPERTIES TIMEOUT 1500 LABELS "net;quic-interop")
    add_test(NAME crd-net-http3-interop-nghttp3
             COMMAND Python3::Interpreter "${CMAKE_CURRENT_SOURCE_DIR}/interop/http3_interop.py"
                     --cerid "$<TARGET_FILE:crd-quic-peer>" --nghttp3 "$<TARGET_FILE:crd-ngtcp2-quic-peer>")
    set_tests_properties(crd-net-http3-interop-nghttp3 PROPERTIES TIMEOUT 1500 LABELS "net;http3-interop")
    message(STATUS "[quic-vs-ngtcp2] QUIC and HTTP/3 interoperability against ngtcp2 ${ngtcp2_version} and nghttp3 ${nghttp3_version}")
endif()

# Congestion control against picoquic (CRD_BUILD_QUIC_VS_PICOQUIC): crd-picoquic-quic-peer links picoquic, picotls
# and the peers' OpenSSL alone, and picoquic_interop.py runs it against crd-quic-peer through an L4S relay. picotls
# builds by its own CMake from a copy of its pinned source with the pinned picotest in deps/picotest, the submodule its
# commit archive leaves empty; picoquic by its own CMake over that picotls. Library targets only, so neither builds a
# test program against the static OpenSSL.
if(CRD_BUILD_QUIC_VS_PICOQUIC)
    include(ExternalProject)
    find_package(Python3 COMPONENTS Interpreter REQUIRED)
    find_package(Threads REQUIRED)
    find_package(ZLIB REQUIRED)
    cmake_host_system_information(RESULT picoquic_jobs QUERY NUMBER_OF_LOGICAL_CORES)
    crd_pin(picotls_version packages picotls version)
    crd_pin(picoquic_version packages picoquic version)
    set(picotls_prefix "${CMAKE_BINARY_DIR}/_deps/picotls-peer-${picotls_version}")
    set(picotls_source "${picotls_prefix}/src/picotls")
    set(picotls_libraries "${picotls_prefix}/build/libpicotls-openssl.a"
                          "${picotls_prefix}/build/libpicotls-minicrypto.a" "${picotls_prefix}/build/libpicotls-core.a")
    ExternalProject_Add(crd-picotls-build
        PREFIX "${picotls_prefix}"
        SOURCE_DIR "${picotls_source}"
        BINARY_DIR "${picotls_prefix}/build"
        DOWNLOAD_COMMAND "${CMAKE_COMMAND}" -E copy_directory "${picotls_SOURCE_DIR}" <SOURCE_DIR>
                 COMMAND "${CMAKE_COMMAND}" -E copy_directory "${picotest_SOURCE_DIR}" <SOURCE_DIR>/deps/picotest
        CMAKE_ARGS "-DCMAKE_C_COMPILER=${CMAKE_C_COMPILER}" -DCMAKE_BUILD_TYPE=Release -DWITH_BROTLI=OFF
                   -DWITH_FUSION=OFF -DWITH_DTRACE=OFF -DWITH_AEGIS=OFF -DWITH_MBEDTLS=OFF
                   "-DOPENSSL_ROOT_DIR=${CRD_OPENSSL_PEER_ROOT}" -DOPENSSL_USE_STATIC_LIBS=ON
        BUILD_COMMAND "${CMAKE_COMMAND}" --build <BINARY_DIR> --parallel ${picoquic_jobs}
                      --target picotls-core picotls-minicrypto picotls-openssl
        INSTALL_COMMAND ""
        DEPENDS crd-openssl-peer-build
        BUILD_BYPRODUCTS ${picotls_libraries})
    set(picoquic_prefix "${CMAKE_BINARY_DIR}/_deps/picoquic-peer-${picoquic_version}")
    set(picoquic_library "${picoquic_prefix}/build/libpicoquic-core.a")
    list(GET picotls_libraries 0 picotls_openssl)
    list(GET picotls_libraries 1 picotls_minicrypto)
    list(GET picotls_libraries 2 picotls_core)
    ExternalProject_Add(crd-picoquic-build
        SOURCE_DIR "${picoquic_SOURCE_DIR}"
        PREFIX "${picoquic_prefix}"
        BINARY_DIR "${picoquic_prefix}/build"
        CMAKE_ARGS "-DCMAKE_C_COMPILER=${CMAKE_C_COMPILER}" "-DCMAKE_CXX_COMPILER=${CMAKE_CXX_COMPILER}"
                   -DCMAKE_BUILD_TYPE=Release -DPICOQUIC_FETCH_PTLS=OFF -Dpicoquic_BUILD_TESTS=OFF -DBUILD_TESTING=OFF
                   -DBUILD_PICO_SIM=OFF -DBUILD_DEMO=OFF -DBUILD_HTTP=OFF -DBUILD_PQBENCH=OFF -DBUILD_LOGLIB=OFF
                   -DBUILD_LOGREADER=OFF -DWITH_OPENSSL=ON "-DOPENSSL_ROOT_DIR=${CRD_OPENSSL_PEER_ROOT}"
                   -DOPENSSL_USE_STATIC_LIBS=ON "-DPTLS_INCLUDE_DIR=${picotls_source}/include"
                   "-DPTLS_CORE_LIBRARY=${picotls_core}" "-DPTLS_OPENSSL_LIBRARY=${picotls_openssl}"
                   "-DPTLS_MINICRYPTO_LIBRARY=${picotls_minicrypto}"
        BUILD_COMMAND "${CMAKE_COMMAND}" --build <BINARY_DIR> --parallel ${picoquic_jobs} --target picoquic-core
        INSTALL_COMMAND ""
        DEPENDS crd-picotls-build crd-openssl-peer-build
        BUILD_BYPRODUCTS "${picoquic_library}")
    add_executable(crd-picoquic-quic-peer interop/picoquic_quic_peer.c)
    add_dependencies(crd-picoquic-quic-peer crd-picoquic-build crd-picotls-build crd-openssl-peer-build)
    target_include_directories(crd-picoquic-quic-peer PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/../crypto/interop")
    target_include_directories(crd-picoquic-quic-peer SYSTEM PRIVATE "${picoquic_SOURCE_DIR}/picoquic"
                                                                     "${picotls_source}/include"
                                                                     "${CRD_OPENSSL_PEER_ROOT}/include")
    target_link_libraries(crd-picoquic-quic-peer PRIVATE "${picoquic_library}" ${picotls_libraries}
                                                         ${CRD_OPENSSL_PEER_LINK})
    set_target_properties(crd-picoquic-quic-peer PROPERTIES INTERPROCEDURAL_OPTIMIZATION OFF)

    add_test(NAME crd-net-quic-interop-picoquic
             COMMAND Python3::Interpreter "${CMAKE_CURRENT_SOURCE_DIR}/interop/picoquic_interop.py"
                     --cerid "$<TARGET_FILE:crd-quic-peer>" --picoquic "$<TARGET_FILE:crd-picoquic-quic-peer>")
    set_tests_properties(crd-net-quic-interop-picoquic PROPERTIES TIMEOUT 1200 LABELS "net;quic-interop")
    message(STATUS "[quic-vs-picoquic] congestion control against picoquic ${picoquic_version} over picotls "
                   "${picotls_version}")
endif()

# QUIC against msquic (CRD_BUILD_QUIC_VS_MSQUIC): crd-msquic-quic-peer links msquic's static library, which carries
# the peers' OpenSSL it was built over (QUIC_TLS_LIB openssl, an external OpenSSL 3.5 or later), and
# msquic_interop.py runs it against crd-quic-peer. msquic builds by its own CMake from its commit archive, which leaves
# its submodules empty: none is needed with an external OpenSSL and no logging. msquic compiles its own code with
# -Werror, and OpenSSL 4 returns a certificate's names const where its self-signing helper keeps them non-const
# (third-party-defects.md TP-16), so that one diagnostic stays a warning.
if(CRD_BUILD_QUIC_VS_MSQUIC)
    include(ExternalProject)
    find_package(Python3 COMPONENTS Interpreter REQUIRED)
    # What CRD_OPENSSL_PEER_LINK names: a tree with this option alone has no other block that finds them.
    find_package(Threads REQUIRED)
    find_package(ZLIB REQUIRED)
    cmake_host_system_information(RESULT msquic_jobs QUERY NUMBER_OF_LOGICAL_CORES)
    crd_pin(msquic_version packages msquic version)
    set(msquic_prefix "${CMAKE_BINARY_DIR}/_deps/msquic-peer-${msquic_version}")
    set(msquic_library "${msquic_prefix}/build/bin/Release/libmsquic.a")
    if(CMAKE_C_COMPILER_ID STREQUAL "GNU")
        set(msquic_const_names "-Wno-error=discarded-qualifiers")
    else()
        set(msquic_const_names "-Wno-error=incompatible-pointer-types-discards-qualifiers")
    endif()
    ExternalProject_Add(crd-msquic-build
        SOURCE_DIR "${msquic_SOURCE_DIR}"
        PREFIX "${msquic_prefix}"
        BINARY_DIR "${msquic_prefix}/build"
        CMAKE_ARGS "-DCMAKE_C_COMPILER=${CMAKE_C_COMPILER}" "-DCMAKE_CXX_COMPILER=${CMAKE_CXX_COMPILER}"
                   -DCMAKE_BUILD_TYPE=Release "-DCMAKE_C_FLAGS=${msquic_const_names}" -DQUIC_TLS_LIB=openssl
                   -DQUIC_USE_EXTERNAL_OPENSSL=ON "-DQUIC_OPENSSL_ROOT_DIR=${CRD_OPENSSL_PEER_ROOT}"
                   -DQUIC_BUILD_SHARED=OFF -DQUIC_ENABLE_LOGGING=OFF -DQUIC_EMBED_GIT_HASH=OFF -DQUIC_BUILD_TOOLS=OFF
                   -DQUIC_BUILD_TEST=OFF -DQUIC_BUILD_PERF=OFF
        BUILD_COMMAND "${CMAKE_COMMAND}" --build <BINARY_DIR> --parallel ${msquic_jobs} --target msquic_lib
        INSTALL_COMMAND ""
        DEPENDS crd-openssl-peer-build
        BUILD_BYPRODUCTS "${msquic_library}")
    # msquic is NUMA-aware where libnuma and its header are found (its own CMake looks for both), and needs libatomic.
    find_library(CRD_MSQUIC_NUMA NAMES numa libnuma.so.1)
    find_library(CRD_MSQUIC_ATOMIC NAMES atomic libatomic.so.1 REQUIRED)
    # And msquic's end of the transport budget board (quic_board.py).
    foreach(msquic_program IN ITEMS crd-msquic-quic-peer crd-msquic-quic-board)
        string(REPLACE "crd-" "" msquic_source "${msquic_program}")
        string(REPLACE "-" "_" msquic_source "${msquic_source}")
        add_executable(${msquic_program} "interop/${msquic_source}.c")
        add_dependencies(${msquic_program} crd-msquic-build crd-openssl-peer-build)
        target_include_directories(${msquic_program} PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/../crypto/interop")
        target_include_directories(${msquic_program} SYSTEM PRIVATE "${msquic_SOURCE_DIR}/src/inc"
                                                                     "${CRD_OPENSSL_PEER_ROOT}/include")
        target_link_libraries(${msquic_program} PRIVATE "${msquic_library}" ${CRD_OPENSSL_PEER_LINK}
                                                        "${CRD_MSQUIC_ATOMIC}"
                                                        "$<$<BOOL:${CRD_MSQUIC_NUMA}>:${CRD_MSQUIC_NUMA}>")
        set_target_properties(${msquic_program} PROPERTIES INTERPROCEDURAL_OPTIMIZATION OFF)
    endforeach()

    add_test(NAME crd-net-quic-interop-msquic
             COMMAND Python3::Interpreter "${CMAKE_CURRENT_SOURCE_DIR}/interop/msquic_interop.py"
                     --cerid "$<TARGET_FILE:crd-quic-peer>" --msquic "$<TARGET_FILE:crd-msquic-quic-peer>")
    set_tests_properties(crd-net-quic-interop-msquic PROPERTIES TIMEOUT 600 LABELS "net;quic-interop")
    # The board's short round: every arm completes with equal parameters, the crossed pairs too (each server with the
    # other's client), and the timestamped arm's ends refuse none of each other's receive timestamp reports (section
    # 7.3's bound on a real host's clock); the numbers are a release tree's (docs/bench).
    add_test(NAME crd-net-quic-board-check
             COMMAND Python3::Interpreter "${CMAKE_CURRENT_SOURCE_DIR}/interop/quic_board.py" --check --cross
                     --receive-timestamps
                     --cerid "$<TARGET_FILE:crd-quic-board>" --msquic "$<TARGET_FILE:crd-msquic-quic-board>")
    set_tests_properties(crd-net-quic-board-check PROPERTIES TIMEOUT 300 LABELS "net;quic-interop")
    # And the guarded arm's: each end shares its socket with STUN, runs ICE over two sessions first, and its connection
    # is guarded by RFC 7675 consent, each end proven guarded with nothing refused; and the TURN arms', a client
    # relaying through a TURN server of the program's own, relay-only and beside an allocation on the direct pair, or a
    # relay-only server told its direct client's candidate, each run proven on the path its arm names; and the guarded
    # arm again with a host address watch, its handle proven in every wait (NET-REACH).
    add_test(NAME crd-net-quic-board-guarded-check
             COMMAND Python3::Interpreter "${CMAKE_CURRENT_SOURCE_DIR}/interop/quic_board.py" --check --workload bytes
                     --guarded 2 --turn --watch --cerid "$<TARGET_FILE:crd-quic-board>")
    set_tests_properties(crd-net-quic-board-guarded-check PROPERTIES TIMEOUT 300 LABELS "net;quic-interop")
    message(STATUS "[quic-vs-msquic] QUIC interoperability against msquic ${msquic_version}")
endif()

# The HTTP/3 interoperability test against quiche (CRD_BUILD_HTTP3_VS_QUICHE): crd-quiche-peer is a Cargo package over
# the crate and BoringSSL, and http3_interop.py runs it against crd-quic-peer over the loopback.
if(CRD_BUILD_HTTP3_VS_QUICHE)
    crd_add_cargo_peer(crd-quiche-peer "${CMAKE_CURRENT_SOURCE_DIR}/interop/quiche_peer/Cargo.toml"
                       quiche-peer crd-quiche-peer http3-vs-quiche)
    add_dependencies(crd-quic-peer crd-quiche-peer)
    add_test(NAME crd-net-http3-interop-quiche
             COMMAND Python3::Interpreter "${CMAKE_CURRENT_SOURCE_DIR}/interop/http3_interop.py"
                     --cerid "$<TARGET_FILE:crd-quic-peer>" --quiche "${crd-quiche-peer_OUTPUT}")
    set_tests_properties(crd-net-http3-interop-quiche PROPERTIES TIMEOUT 1200 LABELS "net;http3-interop")
endif()

# The WebTransport interoperability test against web-transport-quinn (CRD_BUILD_WEBTRANSPORT_VS_QUINN):
# crd-webtransport-quinn-peer is a Cargo package over the crate and rustls, and webtransport_interop.py runs it against
# crd-quic-peer over the loopback, and crd-quic-peer against itself in both revisions.
if(CRD_BUILD_WEBTRANSPORT_VS_QUINN)
    crd_add_cargo_peer(crd-webtransport-quinn-peer "${CMAKE_CURRENT_SOURCE_DIR}/interop/webtransport_peer/Cargo.toml"
                       webtransport-quinn-peer crd-webtransport-quinn-peer webtransport-vs-quinn)
    add_dependencies(crd-quic-peer crd-webtransport-quinn-peer)
    add_test(NAME crd-net-webtransport-interop-quinn
             COMMAND Python3::Interpreter "${CMAKE_CURRENT_SOURCE_DIR}/interop/webtransport_interop.py"
                     --cerid "$<TARGET_FILE:crd-quic-peer>" --quinn "${crd-webtransport-quinn-peer_OUTPUT}")
    set_tests_properties(crd-net-webtransport-interop-quinn PROPERTIES TIMEOUT 1500 LABELS "net;webtransport-interop")
endif()

# The same against webtransport-go (CRD_BUILD_WEBTRANSPORT_VS_GO): crd-webtransport-go-peer is a Go module over
# webtransport-go and quic-go, and the driver runs only its cases here: the `webtransport-h3` spelling and flow control.
if(CRD_BUILD_WEBTRANSPORT_VS_GO)
    crd_add_go_peer(crd-webtransport-go-peer "${CMAKE_CURRENT_SOURCE_DIR}/interop/webtransport_go_peer"
                    webtransport-go-peer crd-webtransport-go-peer webtransport-vs-go)
    add_dependencies(crd-quic-peer crd-webtransport-go-peer)
    add_test(NAME crd-net-webtransport-interop-go
             COMMAND Python3::Interpreter "${CMAKE_CURRENT_SOURCE_DIR}/interop/webtransport_interop.py"
                     --cerid "$<TARGET_FILE:crd-quic-peer>" --go "${crd-webtransport-go-peer_OUTPUT}" --only "with go")
    set_tests_properties(crd-net-webtransport-interop-go PROPERTIES TIMEOUT 1200 LABELS "net;webtransport-interop")
endif()

# The QMux interoperability test against the `qmux` crate (CRD_BUILD_QMUX_VS_CRATE): crd-qmux-crate-peer is a Cargo
# package over the crate and rustls (and the `h2` and `h3` crates for the WebSocket tunnels), and qmux_interop.py runs
# it against crd-qmux-peer over the loopback, and against crd-quic-peer for the tunnels over HTTP/3.
if(CRD_BUILD_QMUX_VS_CRATE)
    crd_add_cargo_peer(crd-qmux-crate-peer "${CMAKE_CURRENT_SOURCE_DIR}/interop/qmux_crate_peer/Cargo.toml"
                       qmux-crate-peer crd-qmux-crate-peer qmux-vs-crate
                       PATCH h3 "${h3-crates_SOURCE_DIR}/h3" h3-quinn "${h3-crates_SOURCE_DIR}/h3-quinn")
    add_executable(crd-qmux-peer interop/cerid_qmux_peer.cpp)
    target_link_libraries(crd-qmux-peer PRIVATE crd-net)
    add_dependencies(crd-qmux-peer crd-qmux-crate-peer)
    add_dependencies(crd-quic-peer crd-qmux-crate-peer)
    add_test(NAME crd-net-qmux-interop-crate
             COMMAND Python3::Interpreter "${CMAKE_CURRENT_SOURCE_DIR}/interop/qmux_interop.py"
                     --cerid "$<TARGET_FILE:crd-qmux-peer>" --quic "$<TARGET_FILE:crd-quic-peer>"
                     --crate "${crd-qmux-crate-peer_OUTPUT}")
    set_tests_properties(crd-net-qmux-interop-crate PROPERTIES TIMEOUT 2400 LABELS "net;qmux-interop")
endif()

# QPACK against the offline interop corpus (CRD_BUILD_QPACK_VS_QIFS): crd-qpack-replay decodes what other encoders wrote
# and qpack_interop.py compares it with the QIF text and sets crd-net's encoder beside them.
if(CRD_BUILD_QPACK_VS_QIFS)
    find_package(Python3 COMPONENTS Interpreter REQUIRED)
    add_executable(crd-qpack-replay interop/cerid_qpack_replay.cpp)
    target_link_libraries(crd-qpack-replay PRIVATE crd-memory crd-net)
    add_test(NAME crd-net-qpack-interop-qifs
             COMMAND Python3::Interpreter "${CMAKE_CURRENT_SOURCE_DIR}/interop/qpack_interop.py"
                     --replay "$<TARGET_FILE:crd-qpack-replay>" --corpus "${qifs_SOURCE_DIR}")
    set_tests_properties(crd-net-qpack-interop-qifs PROPERTIES TIMEOUT 900 LABELS "net;qpack-interop")
endif()

# HTTP/2 against nghttp2 and h2spec (CRD_BUILD_HTTP2_VS_PEERS): crd-nghttp2-peer links nghttp2 alone, and
# http2_interop.py runs it, and h2spec, against crd-http2-peer over the loopback.
if(CRD_BUILD_HTTP2_VS_PEERS)
    include(ExternalProject)
    find_package(Python3 COMPONENTS Interpreter REQUIRED)
    cmake_host_system_information(RESULT http2_interop_jobs QUERY NUMBER_OF_LOGICAL_CORES)
    crd_pin(nghttp2_version packages nghttp2 version)
    set(nghttp2_prefix "${CMAKE_BINARY_DIR}/_deps/nghttp2-peer-${nghttp2_version}")
    set(nghttp2_library "${nghttp2_prefix}/install/lib/libnghttp2.a")
    ExternalProject_Add(crd-nghttp2-build
        SOURCE_DIR "${nghttp2_SOURCE_DIR}"
        PREFIX "${nghttp2_prefix}"
        BINARY_DIR "${nghttp2_prefix}/build"
        INSTALL_DIR "${nghttp2_prefix}/install"
        CMAKE_ARGS "-DCMAKE_C_COMPILER=${CMAKE_C_COMPILER}" "-DCMAKE_CXX_COMPILER=${CMAKE_CXX_COMPILER}"
                   -DCMAKE_BUILD_TYPE=Release "-DCMAKE_INSTALL_PREFIX=<INSTALL_DIR>" -DCMAKE_INSTALL_LIBDIR=lib
                   -DENABLE_LIB_ONLY=ON -DBUILD_SHARED_LIBS=OFF -DBUILD_STATIC_LIBS=ON -DENABLE_DOC=OFF
                   -DBUILD_TESTING=OFF
        BUILD_COMMAND "${CMAKE_COMMAND}" --build <BINARY_DIR> --parallel ${http2_interop_jobs}
        BUILD_BYPRODUCTS "${nghttp2_library}")
    add_executable(crd-nghttp2-peer interop/nghttp2_http2_peer.c)
    add_dependencies(crd-nghttp2-peer crd-nghttp2-build)
    target_include_directories(crd-nghttp2-peer SYSTEM PRIVATE "${nghttp2_prefix}/install/include")
    target_compile_definitions(crd-nghttp2-peer PRIVATE NGHTTP2_STATICLIB)
    target_link_libraries(crd-nghttp2-peer PRIVATE "${nghttp2_library}")
    set_target_properties(crd-nghttp2-peer PROPERTIES INTERPROCEDURAL_OPTIMIZATION OFF)
    add_executable(crd-http2-peer interop/cerid_http2_peer.cpp)
    target_link_libraries(crd-http2-peer PRIVATE crd-memory crd-net)
    add_test(NAME crd-net-http2-interop
             COMMAND Python3::Interpreter "${CMAKE_CURRENT_SOURCE_DIR}/interop/http2_interop.py"
                     --cerid "$<TARGET_FILE:crd-http2-peer>" --nghttp2 "$<TARGET_FILE:crd-nghttp2-peer>"
                     --h2spec "${h2spec_SOURCE_DIR}/h2spec")
    set_tests_properties(crd-net-http2-interop PROPERTIES TIMEOUT 1500 LABELS "net;http2-interop")
    message(STATUS "[http2-vs-peers] HTTP/2 interoperability against nghttp2 ${nghttp2_version} and h2spec")
endif()

# HPACK against the hpack-test-case corpus (CRD_BUILD_HPACK_VS_CORPUS): crd-hpack-replay decodes what other encoders wrote
# and hpack_interop.py compares it with each story and sets crd-net's encoder beside them.
if(CRD_BUILD_HPACK_VS_CORPUS)
    find_package(Python3 COMPONENTS Interpreter REQUIRED)
    add_executable(crd-hpack-replay interop/cerid_hpack_replay.cpp)
    target_link_libraries(crd-hpack-replay PRIVATE crd-memory crd-net)
    add_test(NAME crd-net-hpack-interop-corpus
             COMMAND Python3::Interpreter "${CMAKE_CURRENT_SOURCE_DIR}/interop/hpack_interop.py"
                     --replay "$<TARGET_FILE:crd-hpack-replay>" --corpus "${hpack_test_case_SOURCE_DIR}")
    set_tests_properties(crd-net-hpack-interop-corpus PROPERTIES TIMEOUT 900 LABELS "net;hpack-interop")
endif()

# NET.3's serializer budget board against its pinned peers (CRD_BUILD_SERIALIZE_VS_PEERS, the root CMakeLists).
if(CRD_BUILD_SERIALIZE_VS_PEERS)
    add_subdirectory(board)
endif()
