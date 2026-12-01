# Builds the iOS audio engine (audiobridge_ios.cpp + common/dtls_session.cpp) together with
# Opus and mbedTLS into a single static library, libaudiobridge_ios.a, which the Runner
# target links. Invoked by build_native.sh from an Xcode build phase; see that script.
cmake_minimum_required(VERSION 3.21)
project(audiobridge_ios LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_POSITION_INDEPENDENT_CODE ON)

include(FetchContent)

# Same versions as the Android client (android/app/src/main/cpp/CMakeLists.txt).
FetchContent_Declare(
    opus
    GIT_REPOSITORY https://github.com/xiph/opus.git
    GIT_TAG        v1.5.2
)
set(OPUS_BUILD_TESTING OFF CACHE BOOL "" FORCE)
set(OPUS_BUILD_PROGRAMS OFF CACHE BOOL "" FORCE)
set(OPUS_INSTALL_PKG_CONFIG_MODULE OFF CACHE BOOL "" FORCE)
set(OPUS_INSTALL_CMAKE_CONFIG_MODULE OFF CACHE BOOL "" FORCE)
# Opus only has runtime CPU detection for Linux/Android/Windows; every iOS arm64 CPU has
# NEON, so Opus presumes it on iOS. Turn off the runtime-check path that would be unbuildable.
set(OPUS_MAY_HAVE_NEON OFF CACHE BOOL "" FORCE)
FetchContent_MakeAvailable(opus)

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

add_library(audiobridge_engine STATIC
    audiobridge_ios.cpp
    ${COMMON_DIR}/dtls_session.cpp
)
target_include_directories(audiobridge_engine PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}
    ${COMMON_DIR}
    ${opus_SOURCE_DIR}/include
    ${mbedtls_SOURCE_DIR}/include
)
target_link_libraries(audiobridge_engine PRIVATE opus mbedtls mbedx509 mbedcrypto)

# Merge everything into one archive so Xcode only needs -laudiobridge_ios.
if(NOT AB_OUTPUT_DIR)
    set(AB_OUTPUT_DIR ${CMAKE_BINARY_DIR})
endif()
set(AB_OUTPUT_LIB ${AB_OUTPUT_DIR}/libaudiobridge_ios.a)
add_custom_command(
    OUTPUT ${AB_OUTPUT_LIB}
    COMMAND ${CMAKE_COMMAND} -E make_directory ${AB_OUTPUT_DIR}
    COMMAND xcrun libtool -static -no_warning_for_no_symbols -o ${AB_OUTPUT_LIB}
            $<TARGET_FILE:audiobridge_engine>
            $<TARGET_FILE:opus>
            $<TARGET_FILE:mbedtls>
            $<TARGET_FILE:mbedx509>
            $<TARGET_FILE:mbedcrypto>
    DEPENDS audiobridge_engine opus mbedtls mbedx509 mbedcrypto
    COMMENT "Merging libaudiobridge_ios.a"
    VERBATIM
)
add_custom_target(audiobridge_ios ALL DEPENDS ${AB_OUTPUT_LIB})
