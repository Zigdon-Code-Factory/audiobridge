cmake_minimum_required(VERSION 3.20)
project(AudioBridgeLinuxClient LANGUAGES C CXX)

include(FetchContent)
find_package(PkgConfig REQUIRED)
pkg_check_modules(PULSE REQUIRED IMPORTED_TARGET libpulse)
find_package(Threads REQUIRED)

# Match the mobile client/server's versions and crypto configuration.
# Opus/mbedTLS are built into the runner, avoiding distro-specific ABI versions.
set(OPUS_BUILD_TESTING OFF CACHE BOOL "" FORCE)
set(OPUS_BUILD_PROGRAMS OFF CACHE BOOL "" FORCE)
set(OPUS_INSTALL OFF CACHE BOOL "" FORCE)
FetchContent_Declare(opus
  GIT_REPOSITORY https://github.com/xiph/opus.git
  GIT_TAG v1.5.2
  GIT_SHALLOW TRUE
)
set(ENABLE_TESTING OFF CACHE BOOL "" FORCE)
set(ENABLE_PROGRAMS OFF CACHE BOOL "" FORCE)
set(MBEDTLS_FATAL_WARNINGS OFF CACHE BOOL "" FORCE)
set(USE_SHARED_MBEDTLS_LIBRARY OFF CACHE BOOL "" FORCE)
set(USE_STATIC_MBEDTLS_LIBRARY ON CACHE BOOL "" FORCE)
FetchContent_Declare(mbedtls
  GIT_REPOSITORY https://github.com/Mbed-TLS/mbedtls.git
  GIT_TAG v3.6.2
  GIT_SHALLOW TRUE
)
FetchContent_MakeAvailable(opus mbedtls)
include(../../../common/openh264.cmake)

# Pass the dependency notices to the runner bundle install (after its clean).
if(NOT CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
  set(AB_OPUS_LICENSE "${opus_SOURCE_DIR}/COPYING" PARENT_SCOPE)
  set(AB_MBEDTLS_LICENSE "${mbedtls_SOURCE_DIR}/LICENSE" PARENT_SCOPE)
  set(AB_OPENH264_LICENSE "${openh264_SOURCE_DIR}/LICENSE" PARENT_SCOPE)
endif()

set(COMMON_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../../../common")
add_library(audiobridge_linux_engine STATIC audiobridge_linux.cpp
  "${COMMON_DIR}/dtls_session.cpp")
target_compile_features(audiobridge_linux_engine PUBLIC cxx_std_17)
target_compile_options(audiobridge_linux_engine PRIVATE -Wall -Wextra)
target_include_directories(audiobridge_linux_engine PUBLIC
  "${CMAKE_CURRENT_SOURCE_DIR}" PRIVATE "${COMMON_DIR}")
target_link_libraries(audiobridge_linux_engine PRIVATE
  PkgConfig::PULSE Threads::Threads opus mbedtls mbedx509 mbedcrypto openh264_dec)

# Standalone native tests do not require Flutter/GTK.
option(AB_LINUX_TESTS "Build Linux client transport tests" OFF)
if(AB_LINUX_TESTS)
  enable_testing()
  add_executable(linux_client_test tests/linux_client_test.cpp)
  target_compile_features(linux_client_test PRIVATE cxx_std_17)
  target_compile_options(linux_client_test PRIVATE -UNDEBUG)
  target_include_directories(linux_client_test PRIVATE "${COMMON_DIR}")
  target_link_libraries(linux_client_test PRIVATE audiobridge_linux_engine
    opus mbedtls mbedx509 mbedcrypto Threads::Threads)
  add_test(NAME linux_client_transport COMMAND linux_client_test)
  set_tests_properties(linux_client_transport PROPERTIES TIMEOUT 30)

  add_executable(video_client_test tests/video_client_test.cpp)
  target_compile_features(video_client_test PRIVATE cxx_std_17)
  target_compile_options(video_client_test PRIVATE -Wall -UNDEBUG)
  target_include_directories(video_client_test PRIVATE "${COMMON_DIR}")
  target_link_libraries(video_client_test PRIVATE audiobridge_linux_engine
    opus mbedtls mbedx509 mbedcrypto Threads::Threads)
  add_test(NAME linux_client_video_input COMMAND video_client_test)
  set_tests_properties(linux_client_video_input PROPERTIES TIMEOUT 30)
endif()
