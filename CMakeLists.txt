cmake_minimum_required(VERSION 3.20)
project(event_driven_backtester VERSION 1.0.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

option(QBT_BUILD_TESTS "Build unit tests" ON)
option(QBT_ENABLE_SANITIZERS "Enable AddressSanitizer and UndefinedBehaviorSanitizer" OFF)

add_library(qbt_warnings INTERFACE)
if(MSVC)
    target_compile_options(qbt_warnings INTERFACE /W4 /permissive-)
else()
    target_compile_options(qbt_warnings INTERFACE -Wall -Wextra -Wpedantic -Wshadow)
endif()

if(QBT_ENABLE_SANITIZERS)
    if(MSVC)
        target_compile_options(qbt_warnings INTERFACE /fsanitize=address)
    else()
        target_compile_options(qbt_warnings INTERFACE
            -fsanitize=address,undefined
            -fno-omit-frame-pointer)
        target_link_options(qbt_warnings INTERFACE
            -fsanitize=address,undefined)
    endif()
endif()

add_library(qbt_core STATIC
    src/types.cpp
    src/data_feed.cpp
    src/broker.cpp
    src/portfolio.cpp
    src/engine.cpp
    src/strategies.cpp
    src/metrics.cpp
)
target_include_directories(qbt_core PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include
)
target_link_libraries(qbt_core PUBLIC qbt_warnings)

find_package(Threads REQUIRED)

add_executable(qbt apps/qbt_main.cpp)
target_link_libraries(qbt PRIVATE qbt_core Threads::Threads)

add_executable(gen_data tools/gen_data.cpp)
target_link_libraries(gen_data PRIVATE qbt_core)

if(QBT_BUILD_TESTS)
    enable_testing()

    find_package(GTest CONFIG QUIET)
    if(NOT GTest_FOUND)
        find_package(GTest QUIET)
    endif()

    if(NOT GTest_FOUND)
        include(FetchContent)
        set(gtest_force_shared_crt ON CACHE BOOL "" FORCE)
        FetchContent_Declare(
            googletest
            GIT_REPOSITORY https://github.com/google/googletest.git
            GIT_TAG v1.14.0
        )
        FetchContent_MakeAvailable(googletest)
    endif()

    function(qbt_add_test target_name source_file)
        add_executable(${target_name} ${source_file})
        target_link_libraries(${target_name} PRIVATE qbt_core GTest::gtest_main)
        add_test(NAME ${target_name} COMMAND ${target_name})
    endfunction()

    qbt_add_test(test_types_and_feed tests/test_types_and_feed.cpp)
    qbt_add_test(test_indicators tests/test_indicators.cpp)
    qbt_add_test(test_broker_portfolio tests/test_broker_portfolio.cpp)
    qbt_add_test(test_engine tests/test_engine.cpp)
    qbt_add_test(test_strategies tests/test_strategies.cpp)
    qbt_add_test(test_metrics tests/test_metrics.cpp)
endif()

