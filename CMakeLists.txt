cmake_minimum_required(VERSION 3.20)
project(fastchess LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# GUI integration branch: minimal Windows/CMake build alongside the GNU Makefile.
set(FC_SOURCES
    app/src/cli/cli.cpp
    app/src/cli/sanitize.cpp
    app/src/core/events/events.cpp
    app/src/core/globals/globals.cpp
    app/src/core/logger/logger.cpp
    app/src/core/printing/printing.cpp
    app/src/core/time/time.cpp
    app/src/engine/uci_engine.cpp
    app/src/game/book/epd_reader.cpp
    app/src/game/book/opening_book.cpp
    app/src/game/book/pgn_reader.cpp
    app/src/game/pgn/pgn_builder.cpp
    app/src/game/pgn/openings_data.cpp
    app/src/game/timecontrol/timecontrol.cpp
    app/src/gui/gui_server.cpp
    app/src/main.cpp
    app/src/matchmaking/syzygy.cpp
    app/src/matchmaking/elo/elo_pentanomial.cpp
    app/src/matchmaking/elo/elo_wdl.cpp
    app/src/matchmaking/match/match.cpp
    app/src/matchmaking/sprt/sprt.cpp
    app/src/matchmaking/tournament/base/tournament.cpp
    app/src/matchmaking/tournament/roundrobin/roundrobin.cpp
    app/src/matchmaking/tournament/tournament_manager.cpp
    app/third_party/pyrrhic/tbprobe.cpp
    app/third_party/fmt/src/format.cc
)

add_executable(fastchess ${FC_SOURCES})
target_include_directories(fastchess PRIVATE
    app/src
    app/third_party
    app/third_party/fmt/include
)
target_compile_definitions(fastchess PRIVATE
    NDEBUG
    GIT_SHA="gui-integration"
    GIT_DATE="20261215"
)
if (MSVC)
    target_compile_options(fastchess PRIVATE /W3 /utf-8 /EHsc)
    target_compile_definitions(fastchess PRIVATE _CRT_SECURE_NO_WARNINGS NOMINMAX)
endif()

# Unit tests target (mirrors app/Makefile `tests` source list; GNU make still
# builds the mock engines used by the full suite).
set(FC_TEST_SOURCES
    app/tests/cli_test.cpp
    app/tests/config_test.cpp
    app/tests/elo_test.cpp
    app/tests/epd_builder_test.cpp
    app/tests/epd_reader_test.cpp
    app/tests/fd_limit_test.cpp
    app/tests/functions_test.cpp
    app/tests/line_buffer_test.cpp
    app/tests/main.cpp
    app/tests/match_test.cpp
    app/tests/opening_test.cpp
    app/tests/option_test.cpp
    app/tests/output_factory_test.cpp
    app/tests/pgn_builder_test.cpp
    app/tests/pgn_reader_test.cpp
    app/tests/player.cpp
    app/tests/process_test.cpp
    app/tests/scoreboard_test.cpp
    app/tests/sprt_test.cpp
    app/tests/syzygy_test.cpp
    app/tests/timecontrol_test.cpp
    app/tests/tournament_manager_test.cpp
    app/tests/uci_engine_test.cpp
    app/tests/crc32.cpp
)

set(FC_SOURCES_WITHOUT_MAIN ${FC_SOURCES})
list(FILTER FC_SOURCES_WITHOUT_MAIN EXCLUDE REGEX "app/src/main\\.cpp$")
add_executable(fastchess-tests ${FC_SOURCES_WITHOUT_MAIN} ${FC_TEST_SOURCES})
target_include_directories(fastchess-tests PRIVATE
    app/src
    app/third_party
    app/third_party/fmt/include
    app/tests
)
target_compile_definitions(fastchess-tests PRIVATE
    NDEBUG
    GIT_SHA="gui-integration"
    GIT_DATE="20261215"
)
if (MSVC)
    target_compile_options(fastchess-tests PRIVATE /W3 /utf-8 /EHsc)
    target_compile_definitions(fastchess-tests PRIVATE _CRT_SECURE_NO_WARNINGS NOMINMAX)
endif()
