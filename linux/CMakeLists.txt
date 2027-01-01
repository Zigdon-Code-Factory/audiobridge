cmake_minimum_required(VERSION 3.20)
project(AudioBridgeServer VERSION 0.4.1 LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

find_package(Threads REQUIRED)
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
FetchContent_MakeAvailable(opus)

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

include(../common/openh264.cmake)

# Native Linux desktop, audio, X11 capture/input, and updater dependencies.
find_package(PkgConfig REQUIRED)
pkg_check_modules(PULSE REQUIRED IMPORTED_TARGET libpulse)
pkg_check_modules(GIO REQUIRED IMPORTED_TARGET gio-2.0)
pkg_check_modules(CURL REQUIRED IMPORTED_TARGET libcurl)
pkg_check_modules(ARCHIVE REQUIRED IMPORTED_TARGET libarchive)
pkg_check_modules(JSON REQUIRED IMPORTED_TARGET json-glib-1.0)
pkg_check_modules(X11_VIDEO REQUIRED IMPORTED_TARGET x11 xcomposite xrandr xfixes xext xtst)
find_package(Python3 COMPONENTS Interpreter REQUIRED)

# The identical cross-platform ONNX DSP used by Windows. By default the pinned
# CPU runtime is bundled; a CUDA/ROCm/MIGraphX-enabled 1.24-compatible runtime
# may be supplied explicitly for Linux GPU acceleration.
set(AUDIOBRIDGE_ORT_VARIANT "cpu" CACHE STRING "Bundled ONNX Runtime: cpu or cuda")
set_property(CACHE AUDIOBRIDGE_ORT_VARIANT PROPERTY STRINGS cpu cuda)
set(AUDIOBRIDGE_ORT_ROOT "" CACHE PATH "Optional GPU-enabled ONNX Runtime installation (include/ and lib/)")
if(AUDIOBRIDGE_ORT_ROOT)
    find_path(ORT_INCLUDE NAMES onnxruntime_cxx_api.h PATHS
        "${AUDIOBRIDGE_ORT_ROOT}/include" "${AUDIOBRIDGE_ORT_ROOT}/include/onnxruntime"
        "${AUDIOBRIDGE_ORT_ROOT}/include/onnxruntime/core/session" NO_DEFAULT_PATH)
    set(ORT_LIB_DIR "${AUDIOBRIDGE_ORT_ROOT}/lib")
    set(ORT_LICENSE_DIR "${AUDIOBRIDGE_ORT_ROOT}")
else()
    if(NOT CMAKE_SYSTEM_PROCESSOR MATCHES "^(x86_64|amd64|AMD64)$")
        message(FATAL_ERROR "The bundled ORT package targets x64; supply AUDIOBRIDGE_ORT_ROOT on another architecture.")
    endif()
    if(AUDIOBRIDGE_ORT_VARIANT STREQUAL "cuda")
        FetchContent_Declare(onnxruntime_cuda
            URL https://api.nuget.org/v3-flatcontainer/microsoft.ml.onnxruntime.gpu.linux/1.24.4/microsoft.ml.onnxruntime.gpu.linux.1.24.4.nupkg
            URL_HASH SHA256=06540847b4f83cc5fd92562263122659452cf62783e9a1477b6000b2d947b542
            DOWNLOAD_EXTRACT_TIMESTAMP TRUE)
        FetchContent_MakeAvailable(onnxruntime_cuda)
        set(ORT_INCLUDE "${onnxruntime_cuda_SOURCE_DIR}/buildTransitive/native/include")
        set(ORT_LIB_DIR "${onnxruntime_cuda_SOURCE_DIR}/runtimes/linux-x64/native")
        set(ORT_LICENSE_DIR "${onnxruntime_cuda_SOURCE_DIR}")
    elseif(AUDIOBRIDGE_ORT_VARIANT STREQUAL "cpu")
        FetchContent_Declare(onnxruntime
            URL https://api.nuget.org/v3-flatcontainer/microsoft.ml.onnxruntime/1.24.4/microsoft.ml.onnxruntime.1.24.4.nupkg
            URL_HASH SHA256=4b978d5065b85e7004b6c6f60ca494bd978fbe6836cbf0a0b52d82b61ab99638
            DOWNLOAD_EXTRACT_TIMESTAMP TRUE)
        FetchContent_MakeAvailable(onnxruntime)
        set(ORT_INCLUDE "${onnxruntime_SOURCE_DIR}/build/native/include")
        set(ORT_LIB_DIR "${onnxruntime_SOURCE_DIR}/runtimes/linux-x64/native")
        set(ORT_LICENSE_DIR "${onnxruntime_SOURCE_DIR}")
    else()
        message(FATAL_ERROR "AUDIOBRIDGE_ORT_VARIANT must be cpu or cuda")
    endif()
endif()
if(NOT EXISTS "${ORT_INCLUDE}/onnxruntime_cxx_api.h" OR NOT EXISTS "${ORT_LIB_DIR}/libonnxruntime.so")
    message(FATAL_ERROR "ONNX Runtime headers or library missing")
endif()
file(MAKE_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/lib")
# NuGet names the file libonnxruntime.so but its soname is libonnxruntime.so.1.
configure_file("${ORT_LIB_DIR}/libonnxruntime.so" "${CMAKE_CURRENT_BINARY_DIR}/lib/libonnxruntime.so.1" COPYONLY)
file(GLOB ORT_PROVIDERS "${ORT_LIB_DIR}/libonnxruntime_providers_*.so")
set(ORT_BUNDLED_LIBRARIES "${CMAKE_CURRENT_BINARY_DIR}/lib/libonnxruntime.so.1")
foreach(provider IN LISTS ORT_PROVIDERS)
    get_filename_component(name "${provider}" NAME)
    configure_file("${provider}" "${CMAKE_CURRENT_BINARY_DIR}/lib/${name}" COPYONLY)
    list(APPEND ORT_BUNDLED_LIBRARIES "${CMAKE_CURRENT_BINARY_DIR}/lib/${name}")
endforeach()

add_library(audiobridge_voice STATIC ../windows/src/voice_effects.cpp)
target_include_directories(audiobridge_voice PUBLIC ../windows/src PRIVATE "${ORT_INCLUDE}")
target_link_libraries(audiobridge_voice PUBLIC "${ORT_LIB_DIR}/libonnxruntime.so" Threads::Threads ${CMAKE_DL_LIBS})
# Reuse pinned models and their notices from the Windows build pipeline.
set(VOICE_MODEL_DIR "${CMAKE_CURRENT_BINARY_DIR}/voice-models")
set(AUDIOBRIDGE_INWORLD_MODEL "" CACHE FILEPATH "Optional exported Inworld FP16 ONNX model")
set(AUDIOBRIDGE_INWORLD_LICENSE "" CACHE FILEPATH "License accompanying exported Inworld model")
add_custom_target(voice_models
    COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/../windows/voice_models.py" "${VOICE_MODEL_DIR}"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
        "${CMAKE_CURRENT_SOURCE_DIR}/../windows/models/fastenhancer_zoom_ft_v5.onnx"
        "${CMAKE_CURRENT_SOURCE_DIR}/../windows/models/garble_v6_distilled_streaming.onnx"
        "${CMAKE_CURRENT_SOURCE_DIR}/../windows/models/fastenhancer_openal.onnx"
        "${CMAKE_CURRENT_SOURCE_DIR}/../windows/models/tiny_openal_first_pass.onnx"
        "${CMAKE_CURRENT_SOURCE_DIR}/../windows/models/tiny_openal_refined.onnx"
        "${VOICE_MODEL_DIR}"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CMAKE_CURRENT_SOURCE_DIR}/../windows/models/openal-tiny-notice.txt" "${VOICE_MODEL_DIR}/licenses"
    VERBATIM)
if(AUDIOBRIDGE_INWORLD_MODEL)
    if(NOT EXISTS "${AUDIOBRIDGE_INWORLD_MODEL}" OR NOT EXISTS "${AUDIOBRIDGE_INWORLD_LICENSE}")
        message(FATAL_ERROR "Inworld model and its license must both be supplied")
    endif()
    add_custom_command(TARGET voice_models POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "${AUDIOBRIDGE_INWORLD_MODEL}" "${VOICE_MODEL_DIR}/inworld_realtime_fp16.onnx"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "${AUDIOBRIDGE_INWORLD_LICENSE}" "${VOICE_MODEL_DIR}/licenses/inworld-voice-isolator.txt"
        VERBATIM)
endif()

add_library(audiobridge_linux_server_core STATIC
    src/audio_capture.cpp src/audio_render.cpp src/pulse_connection.cpp
    src/virtual_microphone.cpp src/linux_platform.cpp src/network.cpp
    src/opus_encoder.cpp src/opus_decoder.cpp src/app_updater.cpp
    src/h264_encoder.cpp src/window_stream.cpp src/remote_input.cpp
    ../common/dtls_session.cpp)
target_include_directories(audiobridge_linux_server_core PUBLIC src ../common)
target_compile_definitions(audiobridge_linux_server_core PRIVATE AUDIOBRIDGE_LINUX_SERVER=1)
target_link_libraries(audiobridge_linux_server_core PUBLIC
    opus mbedtls mbedcrypto mbedx509 openh264_enc PkgConfig::PULSE PkgConfig::GIO PkgConfig::CURL
    PkgConfig::ARCHIVE PkgConfig::JSON PkgConfig::X11_VIDEO Threads::Threads)
add_executable(audiobridge src/main.cpp src/gui.cpp)
set_target_properties(audiobridge PROPERTIES OUTPUT_NAME audiobridge-server
    BUILD_RPATH "$ORIGIN/lib" INSTALL_RPATH "$ORIGIN/lib")
target_link_libraries(audiobridge PRIVATE audiobridge_linux_server_core audiobridge_voice webview::core)
add_dependencies(audiobridge voice_models)

enable_testing()
add_executable(gui_tick_timer_test ../tests/gui_tick_timer_test.cpp)
target_include_directories(gui_tick_timer_test PRIVATE ../common)
target_compile_options(gui_tick_timer_test PRIVATE -UNDEBUG)
target_link_libraries(gui_tick_timer_test PRIVATE PkgConfig::GIO Threads::Threads)
add_test(NAME gui_tick_timer COMMAND gui_tick_timer_test)
set_tests_properties(gui_tick_timer PROPERTIES TIMEOUT 15)
add_test(NAME parity_contract COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/parity_audit.py" "${CMAKE_CURRENT_SOURCE_DIR}/..")
foreach(test server_security peer_control multistream)
    add_executable(${test}_test "../tests/${test}_test.cpp")
    target_link_libraries(${test}_test PRIVATE audiobridge_linux_server_core)
    target_compile_options(${test}_test PRIVATE -UNDEBUG)
    add_test(NAME ${test} COMMAND ${test}_test)
    set_tests_properties(${test} PROPERTIES TIMEOUT 45)
endforeach()
foreach(test video_protocol input_protocol)
    add_executable(${test}_test "../tests/${test}_test.cpp")
    target_include_directories(${test}_test PRIVATE ../common)
    target_compile_options(${test}_test PRIVATE -UNDEBUG)
    add_test(NAME ${test} COMMAND ${test}_test)
    set_tests_properties(${test} PROPERTIES TIMEOUT 30)
endforeach()
add_executable(linux_window_stream_test tests/window_stream_test.cpp)
target_link_libraries(linux_window_stream_test PRIVATE audiobridge_linux_server_core openh264_dec)
target_compile_options(linux_window_stream_test PRIVATE -UNDEBUG)
add_executable(linux_remote_input_test tests/remote_input_test.cpp)
target_link_libraries(linux_remote_input_test PRIVATE audiobridge_linux_server_core)
target_compile_options(linux_remote_input_test PRIVATE -UNDEBUG)
find_program(XVFB_RUN xvfb-run)
if(XVFB_RUN)
    # Without -noreset the server restarts whenever its last client leaves, and may refuse the next.
    set(XVFB_ARGS "-screen 0 1280x1024x24 -noreset")
    add_test(NAME linux_window_stream COMMAND "${XVFB_RUN}" -a -s "${XVFB_ARGS}" "$<TARGET_FILE:linux_window_stream_test>")
    add_test(NAME linux_remote_input COMMAND "${XVFB_RUN}" -a -s "${XVFB_ARGS}" "$<TARGET_FILE:linux_remote_input_test>")
else()
    add_test(NAME linux_window_stream COMMAND linux_window_stream_test)
    add_test(NAME linux_remote_input COMMAND linux_remote_input_test)
endif()
set_tests_properties(linux_window_stream PROPERTIES TIMEOUT 30)
set_tests_properties(linux_remote_input PROPERTIES TIMEOUT 30)
add_executable(linux_audio_routing_test tests/audio_routing_test.cpp)
target_link_libraries(linux_audio_routing_test PRIVATE audiobridge_linux_server_core)
target_compile_options(linux_audio_routing_test PRIVATE -UNDEBUG)
# Real server-to-Flutter receiver test uses the same native engine as the app.
add_executable(linux_server_receiver_test tests/server_receiver_test.cpp
    ../flutter_app/linux/native/audiobridge_linux.cpp)
target_include_directories(linux_server_receiver_test PRIVATE ../flutter_app/linux/native)
target_link_libraries(linux_server_receiver_test PRIVATE audiobridge_linux_server_core openh264_dec)
target_compile_options(linux_server_receiver_test PRIVATE -UNDEBUG)
add_executable(linux_mpris_test tests/mpris_test.cpp)
target_link_libraries(linux_mpris_test PRIVATE audiobridge_linux_server_core)
target_compile_options(linux_mpris_test PRIVATE -UNDEBUG)
find_program(DBUS_RUN_SESSION dbus-run-session)
if(DBUS_RUN_SESSION)
    add_test(NAME linux_mpris COMMAND "${DBUS_RUN_SESSION}" -- "$<TARGET_FILE:linux_mpris_test>")
    set_tests_properties(linux_mpris PROPERTIES TIMEOUT 15)
endif()
add_executable(linux_update_test tests/update_test.cpp)
target_link_libraries(linux_update_test PRIVATE audiobridge_linux_server_core)
target_compile_options(linux_update_test PRIVATE -UNDEBUG)
add_test(NAME linux_update COMMAND linux_update_test)
add_executable(voice_effects_test ../tests/voice_effects_test.cpp)
target_link_libraries(voice_effects_test PRIVATE audiobridge_voice)
target_compile_options(voice_effects_test PRIVATE -UNDEBUG)
set_target_properties(voice_effects_test PROPERTIES BUILD_RPATH "$ORIGIN/lib")
add_dependencies(voice_effects_test voice_models)
add_test(NAME voice_effects COMMAND voice_effects_test "${VOICE_MODEL_DIR}")
set_tests_properties(voice_effects PROPERTIES TIMEOUT 150)
find_program(NODE_EXECUTABLE node)
if(NODE_EXECUTABLE)
    add_executable(linux_ui_dump tests/ui_dump.cpp)
    target_include_directories(linux_ui_dump PRIVATE src)
    add_test(NAME voice_ui COMMAND "${CMAKE_COMMAND}" -E env
        "AUDIOBRIDGE_LINUX_UI_BIN=$<TARGET_FILE:linux_ui_dump>"
        "${NODE_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/../tests/voice_ui_test.cjs")
endif()

# Portable release directory; do not overwrite system-managed installations.
file(MAKE_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/packaging")
file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/packaging/.audiobridge-portable" "audiobridge-server-linux-v1\n")
install(TARGETS audiobridge RUNTIME DESTINATION . COMPONENT AudioBridgeRuntime)
if(NOT AUDIOBRIDGE_ORT_ROOT AND AUDIOBRIDGE_ORT_VARIANT STREQUAL "cpu")
    install(FILES "${CMAKE_CURRENT_BINARY_DIR}/packaging/.audiobridge-portable" DESTINATION . COMPONENT AudioBridgeRuntime)
endif()
install(FILES ${ORT_BUNDLED_LIBRARIES} DESTINATION lib COMPONENT AudioBridgeRuntime)
install(FILES
    "${VOICE_MODEL_DIR}/silero_vad.onnx"
    "${VOICE_MODEL_DIR}/deepfilternet3_streaming.onnx"
    "${VOICE_MODEL_DIR}/fastenhancer_l.onnx"
    "${VOICE_MODEL_DIR}/dpdfnet8_48khz_hr.onnx"
    "${VOICE_MODEL_DIR}/fastenhancer_zoom_ft_v5.onnx"
    "${VOICE_MODEL_DIR}/garble_v6_distilled_streaming.onnx"
    "${VOICE_MODEL_DIR}/fastenhancer_openal.onnx"
    "${VOICE_MODEL_DIR}/tiny_openal_first_pass.onnx"
    "${VOICE_MODEL_DIR}/tiny_openal_refined.onnx"
    DESTINATION voice-models COMPONENT AudioBridgeRuntime)
if(AUDIOBRIDGE_INWORLD_MODEL)
    install(FILES "${VOICE_MODEL_DIR}/inworld_realtime_fp16.onnx" DESTINATION voice-models COMPONENT AudioBridgeRuntime)
endif()
install(DIRECTORY "${VOICE_MODEL_DIR}/licenses/" DESTINATION voice-models/licenses COMPONENT AudioBridgeRuntime
    FILES_MATCHING PATTERN "*.txt")
install(FILES "${opus_SOURCE_DIR}/COPYING" DESTINATION licenses RENAME opus-COPYING COMPONENT AudioBridgeRuntime)
install(FILES "${mbedtls_SOURCE_DIR}/LICENSE" DESTINATION licenses RENAME mbedtls-LICENSE COMPONENT AudioBridgeRuntime)
install(FILES "${webview_SOURCE_DIR}/LICENSE" DESTINATION licenses RENAME webview-LICENSE COMPONENT AudioBridgeRuntime)
install(FILES "${openh264_SOURCE_DIR}/LICENSE" DESTINATION licenses RENAME openh264-LICENSE COMPONENT AudioBridgeRuntime)
install(FILES "${CMAKE_CURRENT_SOURCE_DIR}/README.md" DESTINATION . COMPONENT AudioBridgeRuntime)
foreach(notice LICENSE ThirdPartyNotices.txt)
    if(EXISTS "${ORT_LICENSE_DIR}/${notice}")
        install(FILES "${ORT_LICENSE_DIR}/${notice}" DESTINATION licenses/onnxruntime COMPONENT AudioBridgeRuntime)
    endif()
endforeach()
