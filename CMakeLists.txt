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
