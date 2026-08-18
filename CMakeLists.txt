cmake_minimum_required(VERSION 3.21)
project(player_sample VERSION 2.0.0 LANGUAGES C CXX)

include(GNUInstallDirs)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

if(NOT MSVC)
    message(FATAL_ERROR
        "Project này chỉ build bằng MSVC. Plugin Qt phải khớp ABI với Qt trong "
        "PySide6 (bản MSVC). Dùng: cmake -G \"Visual Studio 17 2022\" -A x64")
endif()

# ============================================================================
# FFmpeg — dùng import lib .lib của MSVC
# ============================================================================

get_filename_component(PLAYER_THIRDPARTY_DIR
    "${CMAKE_CURRENT_SOURCE_DIR}/.." ABSOLUTE)
set(FFMPEG_ROOT "${PLAYER_THIRDPARTY_DIR}/ffmpeg/install" CACHE PATH
    "FFmpeg 7 install prefix (contains include/ and bin/*.lib)")
set(PLAYER_RUNTIME_ROOT "C:/msys64/mingw64/bin" CACHE PATH
    "Directory containing FFmpeg's non-system runtime dependencies")

# These values depend on FFMPEG_ROOT. Clear stale find_* cache entries so a
# moved submodule can never silently link against a system-wide FFmpeg.
unset(FFMPEG_INCLUDE_DIR CACHE)
unset(AVCODEC_LIB CACHE)
unset(AVFORMAT_LIB CACHE)
unset(AVFILTER_LIB CACHE)
unset(AVUTIL_LIB CACHE)
unset(SWSCALE_LIB CACHE)
unset(SWRESAMPLE_LIB CACHE)

find_path(FFMPEG_INCLUDE_DIR libavcodec/avcodec.h
    HINTS "${FFMPEG_ROOT}/include" NO_DEFAULT_PATH)
find_library(AVCODEC_LIB    avcodec    HINTS "${FFMPEG_ROOT}/bin" "${FFMPEG_ROOT}/lib" NO_DEFAULT_PATH)
find_library(AVFORMAT_LIB   avformat   HINTS "${FFMPEG_ROOT}/bin" "${FFMPEG_ROOT}/lib" NO_DEFAULT_PATH)
find_library(AVFILTER_LIB   avfilter   HINTS "${FFMPEG_ROOT}/bin" "${FFMPEG_ROOT}/lib" NO_DEFAULT_PATH)
find_library(AVUTIL_LIB     avutil     HINTS "${FFMPEG_ROOT}/bin" "${FFMPEG_ROOT}/lib" NO_DEFAULT_PATH)
find_library(SWSCALE_LIB    swscale    HINTS "${FFMPEG_ROOT}/bin" "${FFMPEG_ROOT}/lib" NO_DEFAULT_PATH)
find_library(SWRESAMPLE_LIB swresample HINTS "${FFMPEG_ROOT}/bin" "${FFMPEG_ROOT}/lib" NO_DEFAULT_PATH)

if(NOT FFMPEG_INCLUDE_DIR OR NOT AVCODEC_LIB OR NOT AVFORMAT_LIB
   OR NOT AVFILTER_LIB OR NOT AVUTIL_LIB OR NOT SWSCALE_LIB
   OR NOT SWRESAMPLE_LIB)
    message(FATAL_ERROR
        "Không tìm thấy FFmpeg. Truyền -DFFMPEG_ROOT=<path> trỏ tới thư mục có "
        "include/ và lib/ (cần các file .lib của MSVC, không phải .dll.a).\n"
        "  include:  ${FFMPEG_INCLUDE_DIR}\n"
        "  avcodec:  ${AVCODEC_LIB}\n"
        "  avformat: ${AVFORMAT_LIB}\n"
        "  avutil:   ${AVUTIL_LIB}\n"
        "  swscale:  ${SWSCALE_LIB}")
endif()

message(STATUS "FFmpeg include: ${FFMPEG_INCLUDE_DIR}")

add_library(ffmpeg INTERFACE)
target_include_directories(ffmpeg INTERFACE ${FFMPEG_INCLUDE_DIR})
target_link_libraries(ffmpeg INTERFACE
    ${AVCODEC_LIB} ${AVFORMAT_LIB} ${AVFILTER_LIB} ${AVUTIL_LIB}
    ${SWSCALE_LIB} ${SWRESAMPLE_LIB})

# ============================================================================
# Player core — the only production implementation
# ============================================================================

set(PLAYER_CORE_DIR ${CMAKE_CURRENT_SOURCE_DIR}/core/player)
set(PLAYER_CORE_SOURCES
    ${PLAYER_CORE_DIR}/src/player.c
    ${PLAYER_CORE_DIR}/src/player_threads.c
    ${PLAYER_CORE_DIR}/src/player_stream.c
    ${PLAYER_CORE_DIR}/src/player_stats.c
    ${PLAYER_CORE_DIR}/src/player_record.c
    ${PLAYER_CORE_DIR}/src/packet_queue.c
    ${PLAYER_CORE_DIR}/src/frame_queue.c
    ${PLAYER_CORE_DIR}/src/frame_slot.c
    ${PLAYER_CORE_DIR}/src/output_scaler.c
    ${PLAYER_CORE_DIR}/src/decoder.c
    ${PLAYER_CORE_DIR}/src/decode_scheduler.c
    ${PLAYER_CORE_DIR}/src/clock.c
    ${PLAYER_CORE_DIR}/src/hw_decoder.c
    ${PLAYER_CORE_DIR}/src/player_compat.c
    ${PLAYER_CORE_DIR}/src/describe_info.c
    ${PLAYER_CORE_DIR}/src/client.c
    ${PLAYER_CORE_DIR}/src/player_url.c
    ${PLAYER_CORE_DIR}/src/player_source_client.c
    ${PLAYER_CORE_DIR}/src/third_party/cJSON.c)

add_library(player SHARED ${PLAYER_CORE_SOURCES})
target_compile_definitions(player PRIVATE
    PLAYER_EXPORTS _CRT_SECURE_NO_WARNINGS)
target_include_directories(player
    PUBLIC ${PLAYER_CORE_DIR}/include
    PRIVATE ${PLAYER_CORE_DIR}/src)
target_link_libraries(player PRIVATE ffmpeg ws2_32 bcrypt dxguid)

# ============================================================================
# Tests
# ============================================================================

enable_testing()

add_executable(test_frame_slot
    tests/test_frame_slot.c
    core/player/src/frame_slot.c
    core/player/src/player_compat.c)
target_compile_definitions(test_frame_slot PRIVATE PLAYER_STATIC)
target_include_directories(test_frame_slot PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/core/player/include
    ${CMAKE_CURRENT_SOURCE_DIR}/core/player/src
    ${CMAKE_CURRENT_SOURCE_DIR}/tests)
target_link_libraries(test_frame_slot PRIVATE ffmpeg)
add_test(NAME test_frame_slot COMMAND test_frame_slot)

add_executable(test_output_scaler
    tests/test_output_scaler.c
    core/player/src/output_scaler.c
    core/player/src/player_compat.c)
target_compile_definitions(test_output_scaler PRIVATE PLAYER_STATIC)
target_include_directories(test_output_scaler PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/core/player/include
    ${CMAKE_CURRENT_SOURCE_DIR}/core/player/src
    ${CMAKE_CURRENT_SOURCE_DIR}/tests)
target_link_libraries(test_output_scaler PRIVATE ffmpeg)
add_test(NAME test_output_scaler COMMAND test_output_scaler)

add_executable(test_packet_queue
    tests/test_packet_queue.c
    core/player/src/packet_queue.c
    core/player/src/player_compat.c)
target_compile_definitions(test_packet_queue PRIVATE PLAYER_STATIC)
target_include_directories(test_packet_queue PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/core/player/include
    ${CMAKE_CURRENT_SOURCE_DIR}/core/player/src
    ${CMAKE_CURRENT_SOURCE_DIR}/tests)
target_link_libraries(test_packet_queue PRIVATE ffmpeg)
add_test(NAME test_packet_queue COMMAND test_packet_queue)

add_executable(test_hw_decoder
    tests/test_hw_decoder.c
    core/player/src/hw_decoder.c
    core/player/src/decode_scheduler.c
    core/player/src/player_compat.c)
target_compile_definitions(test_hw_decoder PRIVATE PLAYER_STATIC)
target_include_directories(test_hw_decoder PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/core/player/include
    ${CMAKE_CURRENT_SOURCE_DIR}/core/player/src
    ${CMAKE_CURRENT_SOURCE_DIR}/tests)
target_link_libraries(test_hw_decoder PRIVATE ffmpeg dxguid)
add_test(NAME test_hw_decoder COMMAND test_hw_decoder)

add_executable(test_player_lifecycle tests/test_player_lifecycle.c)
target_include_directories(test_player_lifecycle PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/tests)
target_link_libraries(test_player_lifecycle PRIVATE player)
add_test(NAME test_player_lifecycle
    COMMAND ${CMAKE_COMMAND} -E env
        "PATH=${CMAKE_BINARY_DIR}/qml/Player;${FFMPEG_ROOT}/bin;C:/msys64/mingw64/bin;$ENV{PATH}"
        $<TARGET_FILE:test_player_lifecycle>)

set_tests_properties(test_frame_slot test_packet_queue test_hw_decoder
    test_player_lifecycle test_output_scaler
    PROPERTIES TIMEOUT 30)

# ============================================================================
# tools
# ============================================================================

add_executable(probe_frame tools/probe_frame.c)
target_link_libraries(probe_frame PRIVATE player ffmpeg)

# ============================================================================
# plugin QML (Plan 2)
# ============================================================================

# Tắt được để ai chỉ cần core (ví dụ chạy probe_frame) không phải cài Qt.
option(BUILD_QML_PLUGIN "Build the Qt/QML VideoItem plugin" ON)
if(BUILD_QML_PLUGIN)
    add_subdirectory(plugin)
endif()

install(DIRECTORY python/player_plugin
    DESTINATION python
    FILES_MATCHING PATTERN "*.py"
    PATTERN "__pycache__" EXCLUDE)
install(DIRECTORY sdk/examples DESTINATION .
    PATTERN "__pycache__" EXCLUDE)
install(FILES sdk/README.md DESTINATION .)
