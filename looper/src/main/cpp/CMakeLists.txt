cmake_minimum_required(VERSION 3.22.1)
project(tusb_looper_jni LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

find_package(oboe REQUIRED CONFIG)

set(LOOPER_CORE_BUILD_TESTS OFF CACHE BOOL "" FORCE)
add_subdirectory(looper-core)

add_library(tusb_looper_jni SHARED
    OboeAudioDriver.cpp
    UsbfsIsoCapture.cpp
    UsbfsIsoDuplex.cpp
    LooperJni.cpp
)

target_link_options(tusb_looper_jni PRIVATE
    "-Wl,-z,max-page-size=16384"
)

target_link_libraries(tusb_looper_jni PRIVATE
    looper_core
    oboe::oboe
    log
    android
)
