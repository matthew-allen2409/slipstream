# Allocation counting replaces global operator new/delete. It is an OBJECT library so the
# replacement is always linked into the test binary (and never into slipstream itself).
add_library(slipstream_alloc_guard OBJECT support/alloc_guard.cpp)
target_include_directories(slipstream_alloc_guard PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}")
slipstream_configure_target(slipstream_alloc_guard)

add_executable(slipstream_tests
    clients/csv_reader_test.cpp
    clients/client_args_test.cpp
    clients/pacer_test.cpp
    clients/qt_reader_test.cpp
    clients/replay_session_test.cpp
    clients/replay_rows_test.cpp
    clients/timespec_test.cpp
    codec/byte_io_test.cpp
    codec/codec_test.cpp
    codec/format_test.cpp
    codec/frame_parser_test.cpp
    codec/wire_test.cpp
    app/config_test.cpp
    app/new_order_test.cpp
    app/report_test.cpp
    app/staleness_timer_test.cpp
    core/fixed_point_test.cpp
    core/format_test.cpp
    core/int128_test.cpp
    core/notional_test.cpp
    core/parse_fixed_test.cpp
    core/ring_window_test.cpp
    core/symbol_test.cpp
    engine/decision_test.cpp
    engine/engine_test.cpp
    engine/l1_book_test.cpp
    engine/vwap_test.cpp
    net/connection_test.cpp
    net/fd_test.cpp
    net/format_test.cpp
    net/tcp_test.cpp
    perf/latency_recorder_test.cpp
    support/alloc_guard_test.cpp)

target_link_libraries(slipstream_tests PRIVATE
    slipstream_alloc_guard
    slipstream::cli
    slipstream::codec
    slipstream::engine
    slipstream::net
    slipstream::perf
    slipstream::replay
    GTest::gtest_main)
slipstream_configure_target(slipstream_tests)

target_compile_definitions(slipstream_tests PRIVATE
    SLIPSTREAM_SCENARIO_DIR="${CMAKE_CURRENT_SOURCE_DIR}/scenarios"
    SLIPSTREAM_DATA_DIR="${PROJECT_SOURCE_DIR}/data")

gtest_discover_tests(slipstream_tests DISCOVERY_MODE PRE_TEST)

# --- End-to-end client tests ---------------------------------------------------------------------
# test_sink plays slipstream's part: it sends OPEN, prints whatever a client sends, and can
# reply with NewOrders, send CLOSE or disconnect (see e2e/test_sink.cpp).
add_executable(test_sink e2e/test_sink.cpp)
target_link_libraries(test_sink PRIVATE slipstream::codec slipstream::net)
slipstream_configure_target(test_sink)

add_test(NAME e2e.md_client
    COMMAND "${CMAKE_CURRENT_SOURCE_DIR}/e2e/md_client_e2e.sh" "${PROJECT_BINARY_DIR}")
set_tests_properties(e2e.md_client PROPERTIES TIMEOUT 60)

add_test(NAME e2e.oe_client
    COMMAND "${CMAKE_CURRENT_SOURCE_DIR}/e2e/oe_client_e2e.sh" "${PROJECT_BINARY_DIR}")
set_tests_properties(e2e.oe_client PROPERTIES TIMEOUT 60)

# slipstream with both real clients; its VWAP trace is checked against e2e/vwap_reference.py.
add_test(NAME e2e.slipstream
    COMMAND "${CMAKE_CURRENT_SOURCE_DIR}/e2e/slipstream_e2e.sh" "${PROJECT_BINARY_DIR}")
set_tests_properties(e2e.slipstream PROPERTIES TIMEOUT 60)

# The staleness heartbeat: a 1 s OE gap with --heartbeat-ms 400 gives exactly two.
add_test(NAME e2e.heartbeat
    COMMAND "${CMAKE_CURRENT_SOURCE_DIR}/e2e/heartbeat_e2e.sh" "${PROJECT_BINARY_DIR}")
set_tests_properties(e2e.heartbeat PROPERTIES TIMEOUT 60)
