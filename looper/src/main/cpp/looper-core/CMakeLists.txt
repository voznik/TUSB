cmake_minimum_required(VERSION 3.18)
project(looper_core LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(CMAKE_SOURCE_DIR STREQUAL PROJECT_SOURCE_DIR)
    set(LOOPER_CORE_IS_TOP_LEVEL ON)
else()
    set(LOOPER_CORE_IS_TOP_LEVEL OFF)
endif()

option(LOOPER_CORE_BUILD_TESTS "Build looper_core unit tests" ${LOOPER_CORE_IS_TOP_LEVEL})

add_library(looper_core STATIC
    src/DriftCompensator.cpp
    src/Metronome.cpp
    src/WavExporter.cpp
    src/LooperEngine.cpp
)

target_include_directories(looper_core
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/src
)

target_include_directories(looper_core SYSTEM PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/third_party
)

target_compile_options(looper_core PRIVATE
    $<$<CXX_COMPILER_ID:GNU,Clang,AppleClang>:-Wall -Wextra -Wpedantic>
)

find_package(Threads REQUIRED)
target_link_libraries(looper_core PUBLIC Threads::Threads)

if(LOOPER_CORE_BUILD_TESTS)
    enable_testing()
    find_package(GTest QUIET)
    if(NOT GTest_FOUND)
        include(FetchContent)
        FetchContent_Declare(
            googletest
            GIT_REPOSITORY https://github.com/google/googletest.git
            GIT_TAG v1.14.0
        )
        set(gtest_force_shared_crt ON CACHE BOOL "" FORCE)
        FetchContent_MakeAvailable(googletest)
    endif()

    include(GoogleTest)

    add_executable(looper_core_tests
        tests/test_spsc_and_drift.cpp
        tests/test_metronome.cpp
        tests/test_looper_engine.cpp
        tests/test_wav_exporter.cpp
    )

    target_include_directories(looper_core_tests SYSTEM PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/third_party
    )

    target_compile_options(looper_core_tests PRIVATE
        $<$<CXX_COMPILER_ID:GNU,Clang,AppleClang>:-Wall -Wextra -Wpedantic>
    )

    target_link_libraries(looper_core_tests PRIVATE
        looper_core
        GTest::gtest_main
    )

    gtest_discover_tests(looper_core_tests)
endif()
