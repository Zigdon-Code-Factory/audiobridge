# Cisco OpenH264 (BSD-2-Clause), built from source as openh264_enc and openh264_dec.
# With nasm installed the x86 assembly is used, which makes encoding several times faster.
include(FetchContent)
FetchContent_Declare(openh264
  GIT_REPOSITORY https://github.com/cisco/openh264.git
  GIT_TAG 1bca62311e447fd9c39fc93de2c4b96cd5ce971c # v2.7.0
)
FetchContent_MakeAvailable(openh264)
set(OPENH264_CODEC "${openh264_SOURCE_DIR}/codec")

include(CheckLanguage)
check_language(ASM_NASM)
set(OPENH264_ASM OFF)
if(CMAKE_ASM_NASM_COMPILER AND CMAKE_SYSTEM_PROCESSOR MATCHES "^(x86_64|amd64|AMD64)$")
  enable_language(ASM_NASM)
  set(OPENH264_ASM ON)
else()
  message(STATUS "OpenH264: nasm not found; building the slower portable code")
endif()

# openh264_part(<target> <source dirs>...): every C++ and x86 file directly in <dir>/src, <dir>/x86.
function(openh264_part target)
  set(sources)
  foreach(dir IN LISTS ARGN)
    file(GLOB found "${OPENH264_CODEC}/${dir}/src/*.cpp")
    if(dir STREQUAL "processing")
      file(GLOB_RECURSE found "${OPENH264_CODEC}/${dir}/src/*.cpp")
    endif()
    list(APPEND sources ${found})
    if(OPENH264_ASM)
      file(GLOB found "${OPENH264_CODEC}/${dir}/x86/*.asm" "${OPENH264_CODEC}/${dir}/src/x86/*.asm")
      list(APPEND sources ${found})
    endif()
  endforeach()
  list(FILTER sources EXCLUDE REGEX "DllEntry\\.cpp$|asm_inc\\.asm$")
  add_library(${target} STATIC ${sources})
  set_target_properties(${target} PROPERTIES POSITION_INDEPENDENT_CODE ON)
  target_compile_options(${target} PRIVATE $<$<COMPILE_LANGUAGE:CXX>:-O2 -w>)
  target_include_directories(${target}
    PUBLIC "${OPENH264_CODEC}/api/wels"
    PRIVATE "${OPENH264_CODEC}/common/inc")
  if(OPENH264_ASM)
    target_compile_definitions(${target} PRIVATE HAVE_AVX2
      $<$<COMPILE_LANGUAGE:CXX>:X86_ASM> $<$<COMPILE_LANGUAGE:ASM_NASM>:UNIX64>)
    target_include_directories(${target} PRIVATE "${OPENH264_CODEC}/common/x86")
  endif()
endfunction()

find_package(Threads REQUIRED)
openh264_part(openh264_common common)
target_link_libraries(openh264_common PUBLIC Threads::Threads)

openh264_part(openh264_dec decoder/core decoder/plus)
target_include_directories(openh264_dec PRIVATE
  "${OPENH264_CODEC}/decoder/core/inc" "${OPENH264_CODEC}/decoder/plus/inc")
target_link_libraries(openh264_dec PUBLIC openh264_common)

openh264_part(openh264_enc encoder/core encoder/plus processing)
target_include_directories(openh264_enc PRIVATE
  "${OPENH264_CODEC}/encoder/core/inc" "${OPENH264_CODEC}/encoder/plus/inc"
  "${OPENH264_CODEC}/processing/interface" "${OPENH264_CODEC}/processing/src/common"
  "${OPENH264_CODEC}/processing/src/adaptivequantization" "${OPENH264_CODEC}/processing/src/downsample"
  "${OPENH264_CODEC}/processing/src/scrolldetection" "${OPENH264_CODEC}/processing/src/vaacalc")
target_link_libraries(openh264_enc PUBLIC openh264_common)
