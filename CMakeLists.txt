cmake_minimum_required(VERSION 3.21)
project(player_sample VERSION 2.0.0 LANGUAGES C CXX)

include(GNUInstallDirs)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

if(NOT WIN32)
    find_package(Threads REQUIRED)
endif()

# Single source of truth for native diagnostics. Change only OFF <-> ON here,
# then run scripts/build_window.sh. FORCE intentionally replaces an old CMake
# cache value so a normal rebuild always follows this file.
set(PLAYER_ENABLE_DIAGNOSTIC_LOG ON CACHE BOOL
    "Enable native player/FFmpeg diagnostic logging" FORCE)
message(STATUS "Player diagnostic log: ${PLAYER_ENABLE_DIAGNOSTIC_LOG}")

if(WIN32 AND NOT MSVC)
    message(FATAL_ERROR
        "Trên Windows project này chỉ build bằng MSVC. Plugin Qt phải khớp ABI "
        "với Qt trong PySide6 (bản MSVC). Dùng: cmake -G \"Visual Studio 17 2022\" -A x64")
endif()
# Trên Linux, PySide6 wheel (manylinux) build bằng GCC — nguyên tắc "compiler
# phải khớp ABI với Qt của PySide6" ở đây lại đòi hỏi GCC/Clang, không phải MSVC.
# Không ràng buộc compiler cụ thể ngoài Windows: dùng toolchain mặc định của hệ thống.

# ============================================================================
# FFmpeg — .lib (MSVC) trên Windows, .so trên Linux
# ============================================================================

set(FFMPEG_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/3rdparty/FFmpeg/install" CACHE PATH
    "FFmpeg 7 install prefix (contains include/ and bin/*.lib or lib/*.so)")
set(PLAYER_RUNTIME_ROOT "C:/msys64/mingw64/bin" CACHE PATH
    "Windows-only: directory containing FFmpeg's non-system runtime DLLs")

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

# Resolve the complete FFmpeg runtime once. Tests, tools and the QML package
# all use the same set, so a clean build can run ctest without manual copies.
if(WIN32)
    file(GLOB FFMPEG_RUNTIME_DLLS "${FFMPEG_ROOT}/bin/*.dll")
    set(PLAYER_SUPPORT_DLL_NAMES
        libcrypto-3-x64.dll
        libssl-3-x64.dll
        libxml2-2.dll
        libwinpthread-1.dll
        libiconv-2.dll
        liblzma-5.dll
        zlib1.dll)
    set(PLAYER_SUPPORT_DLLS)
    foreach(_name IN LISTS PLAYER_SUPPORT_DLL_NAMES)
        find_file(_runtime_dll NAMES ${_name}
            HINTS "${FFMPEG_ROOT}/bin" "${PLAYER_RUNTIME_ROOT}"
            NO_DEFAULT_PATH NO_CACHE)
        if(NOT _runtime_dll)
            message(FATAL_ERROR
                "Missing runtime dependency ${_name}. Set PLAYER_RUNTIME_ROOT to "
                "the directory containing FFmpeg's support DLLs.")
        endif()
        list(APPEND PLAYER_SUPPORT_DLLS ${_runtime_dll})
        unset(_runtime_dll)
    endforeach()
    set(PLAYER_RUNTIME_FILES ${FFMPEG_RUNTIME_DLLS} ${PLAYER_SUPPORT_DLLS})
else()
    # Portable deploy: bundle FFmpeg's .so files next to each target (mirrors
    # the Windows DLL-next-to-exe convention above) and point RPATH at $ORIGIN
    # first. The installed qml/Player/ output is meant to be copied to OTHER
    # machines, where the build machine's ${FFMPEG_ROOT}/lib doesn't exist.
    # $ORIGIN is resolved relative to the loading .so's own directory, so once
    # FFmpeg's .so files sit alongside libplayer.so/libplayerqml.so the bundle
    # is self-contained. The absolute path stays as a same-machine fallback.
    file(GLOB FFMPEG_RUNTIME_SO "${FFMPEG_ROOT}/lib/*.so*")
    if(NOT FFMPEG_RUNTIME_SO)
        message(FATAL_ERROR "No FFmpeg .so files found under ${FFMPEG_ROOT}/lib")
    endif()

    set(CMAKE_INSTALL_RPATH "$ORIGIN:${FFMPEG_ROOT}/lib")
    # DT_RUNPATH (the linker's modern default) only resolves an object's own
    # direct NEEDED entries, not the transitive needs of ITS dependencies —
    # e.g. libavcodec.so needing libswresample.so.5 at its own load time.
    # These plain `./configure && make install` FFmpeg .so files carry no
    # RPATH/RUNPATH of their own, so the classic DT_RPATH tag (searched for
    # every subsequent load in the chain, per ld.so(8)) is required instead.
    add_link_options(-Wl,--disable-new-dtags)
    set(PLAYER_RUNTIME_FILES ${FFMPEG_RUNTIME_SO})
endif()

function(player_copy_runtime target)
    get_target_property(runtime_libs ${target} LINK_LIBRARIES)
    if("player" IN_LIST runtime_libs)
      add_custom_command(TARGET ${target} POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
        $<TARGET_FILE:player> $<TARGET_FILE_DIR:${target}>)
    endif()

    add_custom_command(TARGET ${target} POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
                ${PLAYER_RUNTIME_FILES}
                $<TARGET_FILE_DIR:${target}>
        COMMENT "Copying FFmpeg runtime next to ${target}")
endfunction()

# Tests that compile core sources directly need the platform's thread library
# and, on Windows, the D3D11/PDH import libraries hw_decoder.c/gpu_probe.c use.
if(WIN32)
    set(PLAYER_TEST_PLATFORM_LIBS)
    set(PLAYER_TEST_HW_LIBS dxguid pdh)
else()
    set(PLAYER_TEST_PLATFORM_LIBS Threads::Threads m)
    set(PLAYER_TEST_HW_LIBS)
endif()

# test_player_lifecycle/test_player_log find player.dll and FFmpeg through PATH
# on Windows; elsewhere RPATH already resolves libplayer.so and FFmpeg's .so.
function(player_add_runtime_test name)
    if(WIN32)
        add_test(NAME ${name}
            COMMAND ${CMAKE_COMMAND} -E env
                "PATH=${CMAKE_BINARY_DIR}/qml/Player;${FFMPEG_ROOT}/bin;C:/msys64/mingw64/bin;$ENV{PATH}"
                $<TARGET_FILE:${name}>)
    else()
        add_test(NAME ${name} COMMAND ${name})
    endif()
endfunction()

add_subdirectory(core/player)

# ============================================================================
# Tests
# ============================================================================

enable_testing()

add_executable(test_frame_slot
    tests/test_frame_slot.c
    core/player/src/output/frame_slot.c
    core/player/src/platform/player_compat.c)
target_compile_definitions(test_frame_slot PRIVATE PLAYER_STATIC)
target_include_directories(test_frame_slot PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/core/player/include
    ${PLAYER_CORE_PRIVATE_INCLUDE_DIRS}
    ${CMAKE_CURRENT_SOURCE_DIR}/tests)
target_link_libraries(test_frame_slot PRIVATE ffmpeg ${PLAYER_TEST_PLATFORM_LIBS})
add_test(NAME test_frame_slot COMMAND test_frame_slot)
player_copy_runtime(test_frame_slot)

add_executable(test_output_scaler
    tests/test_output_scaler.c
    core/player/src/output/output_scaler.c
    core/player/src/output/view_rect.c
    core/player/src/platform/player_compat.c)
target_compile_definitions(test_output_scaler PRIVATE PLAYER_STATIC)
target_include_directories(test_output_scaler PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/core/player/include
    ${PLAYER_CORE_PRIVATE_INCLUDE_DIRS}
    ${CMAKE_CURRENT_SOURCE_DIR}/tests)
target_link_libraries(test_output_scaler PRIVATE ffmpeg ${PLAYER_TEST_PLATFORM_LIBS})
add_test(NAME test_output_scaler COMMAND test_output_scaler)
player_copy_runtime(test_output_scaler)

# Pure math: no FFmpeg, no player library.
add_executable(test_view_rect
    tests/test_view_rect.c
    core/player/src/output/view_rect.c)
target_compile_definitions(test_view_rect PRIVATE PLAYER_STATIC)
target_include_directories(test_view_rect PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/core/player/include
    ${CMAKE_CURRENT_SOURCE_DIR}/tests)
target_link_libraries(test_view_rect PRIVATE ${PLAYER_TEST_PLATFORM_LIBS})
add_test(NAME test_view_rect COMMAND test_view_rect)

add_executable(test_packet_queue
    tests/test_packet_queue.c
    core/player/src/queue/packet_queue.c
    core/player/src/platform/player_compat.c)
target_compile_definitions(test_packet_queue PRIVATE PLAYER_STATIC)
target_include_directories(test_packet_queue PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/core/player/include
    ${PLAYER_CORE_PRIVATE_INCLUDE_DIRS}
    ${CMAKE_CURRENT_SOURCE_DIR}/tests)
target_link_libraries(test_packet_queue PRIVATE ffmpeg ${PLAYER_TEST_PLATFORM_LIBS})
add_test(NAME test_packet_queue COMMAND test_packet_queue)
player_copy_runtime(test_packet_queue)

add_executable(test_hw_decoder
    tests/test_hw_decoder.c
    ${PLAYER_GPU_PROBE_SRC}
    ${PLAYER_HW_DECODER_SRC}
    core/player/src/decode/decode_scheduler.c
    core/player/src/platform/player_compat.c)
target_compile_definitions(test_hw_decoder PRIVATE PLAYER_STATIC)
target_include_directories(test_hw_decoder PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/core/player/include
    ${PLAYER_CORE_PRIVATE_INCLUDE_DIRS}
    ${CMAKE_CURRENT_SOURCE_DIR}/tests)
target_link_libraries(test_hw_decoder PRIVATE ffmpeg
    ${PLAYER_TEST_HW_LIBS} ${PLAYER_TEST_PLATFORM_LIBS})
add_test(NAME test_hw_decoder COMMAND test_hw_decoder)
player_copy_runtime(test_hw_decoder)

add_executable(test_player_lifecycle tests/test_player_lifecycle.c)
target_include_directories(test_player_lifecycle PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/tests)
target_link_libraries(test_player_lifecycle PRIVATE player)
player_add_runtime_test(test_player_lifecycle)
player_copy_runtime(test_player_lifecycle)

add_executable(test_player_log tests/test_player_log.c)
target_include_directories(test_player_log PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/tests)
target_link_libraries(test_player_log PRIVATE player ffmpeg)
player_add_runtime_test(test_player_log)
player_copy_runtime(test_player_log)

add_executable(test_player_source
    tests/test_player_source.c
    core/player/src/source/player_url.c)
target_compile_definitions(test_player_source PRIVATE PLAYER_STATIC)
target_include_directories(test_player_source PRIVATE
    ${PLAYER_CORE_DIR}/include
    ${PLAYER_CORE_DIR}/src/source
    ${CMAKE_CURRENT_SOURCE_DIR}/tests)
add_test(NAME test_player_source COMMAND test_player_source)

set_tests_properties(test_frame_slot test_packet_queue test_hw_decoder
    test_player_lifecycle test_player_log test_player_source test_output_scaler
    PROPERTIES TIMEOUT 30)

# ============================================================================
# tools
# ============================================================================

add_executable(probe_frame tools/probe_frame.c)
target_link_libraries(probe_frame PRIVATE player ffmpeg)
player_copy_runtime(probe_frame)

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

add_executable(test_cpu_gate tests/test_cpu_gate.c core/player/src/decode/decode_scheduler.c)
target_include_directories(test_cpu_gate PRIVATE
    core/player/src/decode core/player/src/platform tests)
target_link_libraries(test_cpu_gate PRIVATE ${PLAYER_TEST_PLATFORM_LIBS})
add_test(NAME test_cpu_gate COMMAND test_cpu_gate)
set_tests_properties(test_cpu_gate PROPERTIES TIMEOUT 30)
add_executable(test_load_runtime tests/test_load_runtime.c)
target_include_directories(test_load_runtime PRIVATE core/player/src/platform)
target_link_libraries(test_load_runtime PRIVATE player)
player_copy_runtime(test_load_runtime)

add_executable(test_load_monitor_wait tests/test_load_monitor_wait.c
    core/player/src/decode/cpu_probe.c
    core/player/src/platform/player_compat.c)
target_compile_definitions(test_load_monitor_wait PRIVATE PLAYER_STATIC)
target_include_directories(test_load_monitor_wait PRIVATE
    core/player/include ${PLAYER_CORE_PRIVATE_INCLUDE_DIRS})
target_link_libraries(test_load_monitor_wait PRIVATE ffmpeg ${PLAYER_TEST_PLATFORM_LIBS})
player_copy_runtime(test_load_monitor_wait)
add_test(NAME test_load_monitor_wait COMMAND test_load_monitor_wait)
set_tests_properties(test_load_monitor_wait PROPERTIES TIMEOUT 15)

add_executable(test_runtime_backend tests/test_runtime_backend.c)
target_include_directories(test_runtime_backend PRIVATE core/player/src/platform)
target_link_libraries(test_runtime_backend PRIVATE player)
player_copy_runtime(test_runtime_backend)

add_executable(test_backend_governor tests/test_backend_governor.c
    core/player/src/decode/backend_governor.c core/player/src/decode/decode_scheduler.c)
target_include_directories(test_backend_governor PRIVATE
    core/player/src/decode core/player/src/platform tests)
target_link_libraries(test_backend_governor PRIVATE ${PLAYER_TEST_PLATFORM_LIBS})
add_test(NAME test_backend_governor COMMAND test_backend_governor)
set_tests_properties(test_backend_governor PROPERTIES TIMEOUT 15)

add_executable(test_cpu_probe tests/test_cpu_probe.c core/player/src/decode/cpu_probe.c)
target_include_directories(test_cpu_probe PRIVATE
    core/player/src/decode core/player/src/platform)
target_link_libraries(test_cpu_probe PRIVATE ${PLAYER_TEST_PLATFORM_LIBS})
add_test(NAME test_cpu_probe COMMAND test_cpu_probe)
set_tests_properties(test_cpu_probe PROPERTIES TIMEOUT 15)
