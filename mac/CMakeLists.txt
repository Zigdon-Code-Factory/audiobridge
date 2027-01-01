cmake_minimum_required(VERSION 3.20)
project(AudioBridgeServer VERSION 0.4.1 LANGUAGES C CXX OBJCXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_OBJCXX_STANDARD 17)
set(CMAKE_OBJCXX_STANDARD_REQUIRED ON)

option(AUDIOBRIDGE_BUILD_TESTS "Build macOS server unit tests" OFF)

include(FetchContent)

# Fetch libopus
FetchContent_Declare(
    opus
    GIT_REPOSITORY https://github.com/xiph/opus.git
    GIT_TAG        v1.5.2
)
set(OPUS_BUILD_TESTING OFF CACHE BOOL "" FORCE)
set(OPUS_BUILD_PROGRAMS OFF CACHE BOOL "" FORCE)
set(OPUS_INSTALL OFF CACHE BOOL "" FORCE)
if(APPLE AND CMAKE_SYSTEM_PROCESSOR MATCHES "arm64|aarch64")
    # Opus 1.5.2 has no macOS RTCD; every Apple Silicon CPU has NEON.
    set(OPUS_MAY_HAVE_NEON OFF CACHE BOOL "" FORCE)
    set(OPUS_PRESUME_NEON ON CACHE BOOL "" FORCE)
endif()
FetchContent_MakeAvailable(opus)
if(APPLE AND CMAKE_SYSTEM_PROCESSOR MATCHES "arm64|aarch64")
    target_compile_definitions(opus PRIVATE OPUS_ARM_MAY_HAVE_NEON OPUS_ARM_MAY_HAVE_NEON_INTR)
endif()

# Fetch mbedTLS
FetchContent_Declare(
    mbedtls
    GIT_REPOSITORY https://github.com/Mbed-TLS/mbedtls.git
    GIT_TAG        v3.6.2
)
set(ENABLE_TESTING OFF CACHE BOOL "" FORCE)
set(ENABLE_PROGRAMS OFF CACHE BOOL "" FORCE)
set(MBEDTLS_FATAL_WARNINGS OFF CACHE BOOL "" FORCE)
FetchContent_MakeAvailable(mbedtls)

# Fetch webview
FetchContent_Declare(
    webview
    GIT_REPOSITORY https://github.com/webview/webview.git
    GIT_TAG        0.12.0
)
set(WEBVIEW_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
set(WEBVIEW_BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(WEBVIEW_BUILD_DOCS OFF CACHE BOOL "" FORCE)
FetchContent_MakeAvailable(webview)

set(MAC_OBJCXX_SOURCES
    src/h264_encoder.mm
    src/window_stream.mm
    src/remote_input.mm
)
set_source_files_properties(${MAC_OBJCXX_SOURCES} PROPERTIES
    COMPILE_OPTIONS "-fobjc-arc"
)

add_executable(audiobridge-server
    src/main.cpp
    src/audio_capture.cpp
    src/audio_render.cpp
    src/opus_encoder.cpp
    src/opus_decoder.cpp
    src/network.cpp
    src/gui.cpp
    ${MAC_OBJCXX_SOURCES}
    ../common/dtls_session.cpp
)

target_include_directories(audiobridge-server PRIVATE
    ${opus_SOURCE_DIR}/include
    ${mbedtls_SOURCE_DIR}/include
    ../common
    src
)

target_link_libraries(audiobridge-server PRIVATE
    opus
    webview::core
    mbedtls
    mbedcrypto
    mbedx509
    "-framework CoreAudio"
    "-framework AudioToolbox"
    "-framework CoreFoundation"
    "-weak_framework ScreenCaptureKit"
    "-framework VideoToolbox"
    "-framework CoreMedia"
    "-framework CoreVideo"
    "-framework CoreGraphics"
    "-framework ApplicationServices"
    "-framework AppKit"
    "-framework Foundation"
)

target_compile_definitions(audiobridge-server PRIVATE
    NOMINMAX
)

if(AUDIOBRIDGE_BUILD_TESTS)
    enable_testing()

    add_executable(video_protocol_test ../tests/video_protocol_test.cpp)
    target_include_directories(video_protocol_test PRIVATE ../common)
    target_compile_options(video_protocol_test PRIVATE -UNDEBUG)
    add_test(NAME video_protocol_test COMMAND video_protocol_test)

    add_executable(input_protocol_test ../tests/input_protocol_test.cpp)
    target_include_directories(input_protocol_test PRIVATE ../common)
    target_compile_options(input_protocol_test PRIVATE -UNDEBUG)
    add_test(NAME input_protocol_test COMMAND input_protocol_test)

    set_source_files_properties(tests/h264_encoder_test.mm PROPERTIES COMPILE_OPTIONS "-fobjc-arc")
    add_executable(h264_encoder_test
        tests/h264_encoder_test.mm
        src/h264_encoder.mm
        src/window_stream.mm
        src/remote_input.mm
    )
    target_include_directories(h264_encoder_test PRIVATE ../common src)
    target_compile_options(h264_encoder_test PRIVATE -UNDEBUG)
    target_link_libraries(h264_encoder_test PRIVATE
        "-weak_framework ScreenCaptureKit"
        "-framework VideoToolbox"
        "-framework CoreMedia"
        "-framework CoreVideo"
        "-framework CoreGraphics"
        "-framework ApplicationServices"
        "-framework AppKit"
        "-framework Foundation"
    )
    add_test(NAME h264_encoder_test COMMAND h264_encoder_test)
endif()
