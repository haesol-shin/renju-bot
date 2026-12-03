cmake_minimum_required(VERSION 3.20)
project(omok_bot LANGUAGES CXX)

if(MSVC)
    set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
endif()

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

if(MSVC)
    add_link_options($<$<CONFIG:Release>:/OPT:REF> $<$<CONFIG:Release>:/OPT:ICF>)
endif()

function(apply_project_warnings target_name)
    if(MSVC)
        target_compile_options(${target_name} PRIVATE /W4 /utf-8 /permissive-)
    else()
        target_compile_options(${target_name} PRIVATE -Wall -Wextra -Wpedantic)
    endif()
endfunction()

# Core static library (zero external dependencies, portable C++20 core)
add_library(omok_core STATIC
    src/board.cpp
    src/win_checker.cpp
    src/renju_rule_checker.cpp
    src/pattern4.cpp
    src/move_features.cpp
    src/pattern_evaluator.cpp
    src/incremental_evaluator.cpp
    src/transposition_table.cpp
    src/move_generator.cpp
    src/time_manager.cpp
    src/greedy_strategy.cpp
    src/alphabeta_strategy.cpp
    src/id_tt_strategy.cpp
    src/vcf_search.cpp
    src/dfpn_search.cpp
    src/vcf_strategy.cpp
    src/strategy_factory.cpp
    src/opening_book.cpp
    src/cli_options.cpp
    src/game_io.cpp
    src/game_observer.cpp
    src/game_engine.cpp
    src/game_analyzer.cpp
)
target_include_directories(omok_core PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include)
apply_project_warnings(omok_core)

# Main bot executable
add_executable(omok_bot src/main.cpp)
target_link_libraries(omok_bot PRIVATE omok_core)
apply_project_warnings(omok_bot)

include(CheckIPOSupported)
check_ipo_supported(RESULT ipo_supported OUTPUT ipo_error)
if(ipo_supported)
    set_property(TARGET omok_core omok_bot PROPERTY INTERPROCEDURAL_OPTIMIZATION_RELEASE ON)
endif()

# Unit tests
enable_testing()

add_executable(test_renju tests/test_renju.cpp)
target_link_libraries(test_renju PRIVATE omok_core)
apply_project_warnings(test_renju)
add_test(NAME renju_rules COMMAND test_renju)

add_executable(test_protocol tests/test_protocol.cpp)
target_link_libraries(test_protocol PRIVATE omok_core)
apply_project_warnings(test_protocol)
add_test(NAME protocol_io COMMAND test_protocol)

add_executable(test_tactics_basic tests/test_tactics_basic.cpp)
target_link_libraries(test_tactics_basic PRIVATE omok_core)
apply_project_warnings(test_tactics_basic)
add_test(NAME tactics_basic COMMAND test_tactics_basic)

add_executable(test_search tests/test_search.cpp)
target_link_libraries(test_search PRIVATE omok_core)
apply_project_warnings(test_search)
add_test(NAME search_engine COMMAND test_search)

add_executable(test_tactics_advanced tests/test_tactics_advanced.cpp)
target_link_libraries(test_tactics_advanced PRIVATE omok_core)
apply_project_warnings(test_tactics_advanced)
add_test(NAME tactics_advanced COMMAND test_tactics_advanced)

add_executable(test_exp009 tests/test_exp009.cpp)
target_link_libraries(test_exp009 PRIVATE omok_core)
apply_project_warnings(test_exp009)
add_test(NAME exp009 COMMAND test_exp009)

add_executable(test_pattern4 tests/test_pattern4.cpp)
target_link_libraries(test_pattern4 PRIVATE omok_core)
apply_project_warnings(test_pattern4)
add_test(NAME pattern4 COMMAND test_pattern4)

add_executable(test_puzzles tests/test_puzzles.cpp)
target_link_libraries(test_puzzles PRIVATE omok_core)
target_compile_definitions(test_puzzles PRIVATE PUZZLE_DIR="${CMAKE_CURRENT_SOURCE_DIR}/tests/puzzles")
apply_project_warnings(test_puzzles)
add_test(NAME puzzles COMMAND test_puzzles --nodes 500000 --threads 1)

add_executable(test_analyzer tests/test_analyzer.cpp)
target_link_libraries(test_analyzer PRIVATE omok_core)
apply_project_warnings(test_analyzer)
add_test(NAME analyzer COMMAND test_analyzer)
