cmake_minimum_required(VERSION 3.22)
project(ShengLanAsio VERSION 2.6.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

set(ASIO_HEADER_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../third_party/juce/JUCE/modules/juce_audio_devices/native/asio")

add_library(ShengLanAsio SHARED
    src/ShengLanAsio.cpp
    ShengLanAsio.def
)

target_include_directories(ShengLanAsio PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/src"
    "${ASIO_HEADER_DIR}"
)

target_compile_definitions(ShengLanAsio PRIVATE
    UNICODE
    _UNICODE
    NOMINMAX
    _CRT_SECURE_NO_WARNINGS
    SHENGLAN_ASIO_VERSION="2.6.0"
    WIN32_LEAN_AND_MEAN
    NOMINMAX
)

if(MSVC)
    target_compile_options(ShengLanAsio PRIVATE /utf-8 /MP /W3 /EHsc /wd4996)
endif()

target_link_libraries(ShengLanAsio PRIVATE
    ole32
    oleaut32
    uuid
    propsys
    winmm
    avrt
    user32
    gdi32
    advapi32
)

set_target_properties(ShengLanAsio PROPERTIES
    OUTPUT_NAME "ShengLanAsio"
    PREFIX ""
    DEBUG_POSTFIX ""
)