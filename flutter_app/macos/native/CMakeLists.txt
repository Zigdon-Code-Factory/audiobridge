# Builds the macOS client audio engine (audiobridge_macos.cpp + shared client code in common/)
# with Opus and mbedTLS into a single static library, libaudiobridge_macos.a, linked by Runner.
cmake_minimum_required(VERSION 3.21)
project(audiobridge_macos LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_POSITION_INDEPENDENT_CODE ON)

include(FetchContent)

# Same versions as Android and iOS clients.
FetchContent_Declare(
    opus
    GIT_REPOSITORY https://github.com/xiph/opus.git
    GIT_TAG        v1.5.2
)
set(OPUS_BUILD_TESTING OFF CACHE BOOL "" FORCE)
set(OPUS_BUILD_PROGRAMS OFF CACHE BOOL "" FORCE)
set(OPUS_INSTALL_PKG_CONFIG_MODULE OFF CACHE BOOL "" FORCE)
set(OPUS_INSTALL_CMAKE_CONFIG_MODULE OFF CACHE BOOL "" FORCE)
# Opus 1.5.2 has no macOS runtime CPU detection; presume NEON on single-arch arm64 builds.
set(OPUS_MAY_HAVE_NEON OFF CACHE BOOL "" FORCE)
if(NOT OPUS_DISABLE_INTRINSICS AND CMAKE_SYSTEM_PROCESSOR MATCHES "arm64|aarch64")
    set(OPUS_PRESUME_NEON ON CACHE BOOL "" FORCE)
endif()
FetchContent_MakeAvailable(opus)
if(NOT OPUS_DISABLE_INTRINSICS AND CMAKE_SYSTEM_PROCESSOR MATCHES "arm64|aarch64")
    target_compile_definitions(opus PRIVATE OPUS_ARM_MAY_HAVE_NEON OPUS_ARM_MAY_HAVE_NEON_INTR)
endif()

FetchContent_Declare(
    mbedtls
    GIT_REPOSITORY https://github.com/Mbed-TLS/mbedtls.git
    GIT_TAG        v3.6.2
)
set(ENABLE_TESTING OFF CACHE BOOL "" FORCE)
set(ENABLE_PROGRAMS OFF CACHE BOOL "" FORCE)
set(MBEDTLS_FATAL_WARNINGS OFF CACHE BOOL "" FORCE)
FetchContent_MakeAvailable(mbedtls)

set(COMMON_DIR ${CMAKE_CURRENT_SOURCE_DIR}/../../../common)

add_library(audiobridge_macos_engine STATIC
    audiobridge_macos.cpp
    ${COMMON_DIR}/client_connection.cpp
    ${COMMON_DIR}/dtls_session.cpp
)
target_include_directories(audiobridge_macos_engine PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}
    ${COMMON_DIR}
    ${opus_SOURCE_DIR}/include
    ${mbedtls_SOURCE_DIR}/include
)
target_link_libraries(audiobridge_macos_engine PRIVATE opus mbedtls mbedx509 mbedcrypto)

if(NOT AB_OUTPUT_DIR)
    set(AB_OUTPUT_DIR ${CMAKE_BINARY_DIR})
endif()
set(AB_OUTPUT_LIB ${AB_OUTPUT_DIR}/libaudiobridge_macos.a)
add_custom_command(
    OUTPUT ${AB_OUTPUT_LIB}
    COMMAND ${CMAKE_COMMAND} -E make_directory ${AB_OUTPUT_DIR}
    COMMAND xcrun libtool -static -no_warning_for_no_symbols -o ${AB_OUTPUT_LIB}
            $<TARGET_FILE:audiobridge_macos_engine>
            $<TARGET_FILE:opus>
            $<TARGET_FILE:mbedtls>
            $<TARGET_FILE:mbedx509>
            $<TARGET_FILE:mbedcrypto>
    DEPENDS audiobridge_macos_engine opus mbedtls mbedx509 mbedcrypto
    COMMENT "Merging libaudiobridge_macos.a"
    VERBATIM
)
add_custom_target(audiobridge_macos ALL DEPENDS ${AB_OUTPUT_LIB})
