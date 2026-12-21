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
# and, on Windows, the D3D11/DXGI import libraries hw_decoder.c/gpu_probe.c use.
if(WIN32)
    set(PLAYER_TEST_PLATFORM_LIBS)
    set(PLAYER_TEST_HW_LIBS dxguid d3d11 dxgi gdi32)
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
    core/player/src/output/frame_slot.c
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
    core/player/src/decode/gpu_allocator.c
    core/player/src/decode/gpu_capacity.c
    core/player/src/output/output_scaler.c
    core/player/src/output/view_rect.c
    core/player/src/platform/player_compat.c)
target_compile_definitions(test_hw_decoder PRIVATE PLAYER_STATIC)
target_include_directories(test_hw_decoder PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/core/player/include
    ${PLAYER_CORE_PRIVATE_INCLUDE_DIRS}
    ${CMAKE_CURRENT_SOURCE_DIR}/tests)
target_link_libraries(test_hw_decoder PRIVATE ffmpeg
    ${PLAYER_TEST_HW_LIBS} ${PLAYER_TEST_PLATFORM_LIBS})
set(PLAYER_HW_DECODER_CLIP "" CACHE FILEPATH
    "4K clip for test_hw_decoder's allocator settle test (missing: that part skips)")
add_test(NAME test_hw_decoder COMMAND test_hw_decoder "${PLAYER_HW_DECODER_CLIP}")
set_tests_properties(test_hw_decoder PROPERTIES TIMEOUT 120 SKIP_RETURN_CODE 77)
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

add_executable(test_describe_rate
    tests/test_describe_rate.c
    core/player/src/source/client/describe_info.c
    core/player/src/third_party/cjson/cJSON.c)
target_include_directories(test_describe_rate PRIVATE
    ${PLAYER_CORE_DIR}/src/source/client
    ${PLAYER_CORE_DIR}/src/third_party/cjson
    ${PLAYER_CORE_DIR}/src/third_party
    ${CMAKE_CURRENT_SOURCE_DIR}/tests)
add_test(NAME test_describe_rate COMMAND test_describe_rate)
set_tests_properties(test_describe_rate PROPERTIES TIMEOUT 15)

set_tests_properties(test_frame_slot test_packet_queue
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

# NV12 present shader: plugin/shaders/nv12_present.hlsl compiled by fxc into
# C headers (g_nv12_present_vs / g_nv12_present_ps), so nothing loads
# d3dcompiler_47.dll at run time. /WX: a shader warning (X3xxx) fails the
# build. player_nv12_shader_headers(target) adds the generated headers of the
# calling directory to `target` and its include path; one fxc rule per
# directory. PLAYER_FXC empty = no fxc: callers decide (plugin: fatal; tools: skip).
if(WIN32)
    find_program(PLAYER_FXC fxc
        HINTS "$ENV{WindowsSdkVerBinPath}/x64"
              "C:/Program Files (x86)/Windows Kits/10/bin/${CMAKE_VS_WINDOWS_TARGET_PLATFORM_VERSION}/x64")
endif()
set(PLAYER_NV12_HLSL ${CMAKE_CURRENT_SOURCE_DIR}/plugin/shaders/nv12_present.hlsl)
function(player_nv12_shader_headers target)
    set(gen ${CMAKE_CURRENT_BINARY_DIR}/generated)
    get_directory_property(done PLAYER_NV12_SHADER_RULES)
    if(NOT done)
        file(MAKE_DIRECTORY ${gen})
        add_custom_command(
            OUTPUT ${gen}/nv12_present_vs.h
            COMMAND ${PLAYER_FXC} /nologo /WX /T vs_4_0 /E vs /O3 /Vn g_nv12_present_vs
                    /Fh ${gen}/nv12_present_vs.h ${PLAYER_NV12_HLSL}
            DEPENDS ${PLAYER_NV12_HLSL}
            COMMENT "fxc: nv12_present.hlsl (vs_4_0)"
            VERBATIM)
        add_custom_command(
            OUTPUT ${gen}/nv12_present_ps.h
            COMMAND ${PLAYER_FXC} /nologo /WX /T ps_4_0 /E ps /O3 /Vn g_nv12_present_ps
                    /Fh ${gen}/nv12_present_ps.h ${PLAYER_NV12_HLSL}
            DEPENDS ${PLAYER_NV12_HLSL}
            COMMENT "fxc: nv12_present.hlsl (ps_4_0)"
            VERBATIM)
        set_directory_properties(PROPERTIES PLAYER_NV12_SHADER_RULES TRUE)
    endif()
    target_sources(${target} PRIVATE
        ${gen}/nv12_present_vs.h ${gen}/nv12_present_ps.h ${PLAYER_NV12_HLSL})
    set_source_files_properties(${PLAYER_NV12_HLSL} PROPERTIES HEADER_FILE_ONLY TRUE)
    target_include_directories(${target} PRIVATE ${gen})
endfunction()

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

add_executable(test_cpu_gate tests/test_cpu_gate.c
    core/player/src/decode/decode_scheduler.c
    core/player/src/decode/cpu_sampler.c
    core/player/src/decode/cpu_probe.c
    core/player/src/platform/cpu_qos.c
    core/player/src/platform/player_compat.c)
target_include_directories(test_cpu_gate PRIVATE
    core/player/src/decode core/player/src/platform tests)
target_link_libraries(test_cpu_gate PRIVATE ${PLAYER_TEST_PLATFORM_LIBS})
add_test(NAME test_cpu_gate COMMAND test_cpu_gate)
set_tests_properties(test_cpu_gate PROPERTIES TIMEOUT 30)

# Lost-GPU fallback and saturated guard end to end: the whole engine is
# compiled in (PLAYER_STATIC) to reach the hw_decoder / video_thread hooks.
# Needs a D3D11 video adapter and a clip: exits 77 otherwise.
if(WIN32)
    add_executable(test_device_error tests/test_device_error.c ${PLAYER_CORE_SOURCES})
    target_compile_definitions(test_device_error PRIVATE PLAYER_STATIC _CRT_SECURE_NO_WARNINGS
        PLAYER_ENABLE_DIAGNOSTIC_LOG=$<BOOL:${PLAYER_ENABLE_DIAGNOSTIC_LOG}>)
    target_include_directories(test_device_error PRIVATE
        core/player/include ${PLAYER_CORE_PRIVATE_INCLUDE_DIRS} tests)
    target_link_libraries(test_device_error PRIVATE ffmpeg ws2_32 bcrypt
        ${PLAYER_TEST_HW_LIBS} ${PLAYER_TEST_PLATFORM_LIBS})
    player_copy_runtime(test_device_error)
    # A long clip: the stream must stay PLAYING through the whole test (the
    # short bars clip reached EOF while the broken session dropped frames).
    set(PLAYER_DEVICE_ERROR_LONG_CLIP "" CACHE FILEPATH
        "Clip of a few minutes for test_device_error (missing file: the test skips)")
    add_test(NAME test_device_error
        COMMAND test_device_error "${PLAYER_DEVICE_ERROR_LONG_CLIP}" transfer)
    add_test(NAME test_device_error_decode
        COMMAND test_device_error "${PLAYER_DEVICE_ERROR_LONG_CLIP}" decode)
    add_test(NAME test_device_error_saturated
        COMMAND test_device_error "${PLAYER_DEVICE_ERROR_LONG_CLIP}" saturated)
    set_tests_properties(test_device_error test_device_error_decode
        test_device_error_saturated
        PROPERTIES TIMEOUT 60 SKIP_RETURN_CODE 77 RUN_SERIAL TRUE)
endif()

add_executable(test_cpu_probe tests/test_cpu_probe.c core/player/src/decode/cpu_probe.c)
target_include_directories(test_cpu_probe PRIVATE
    core/player/src/decode core/player/src/platform)
target_link_libraries(test_cpu_probe PRIVATE ${PLAYER_TEST_PLATFORM_LIBS})
add_test(NAME test_cpu_probe COMMAND test_cpu_probe)
set_tests_properties(test_cpu_probe PROPERTIES TIMEOUT 15)

add_executable(test_cpu_qos tests/test_cpu_qos.c core/player/src/platform/cpu_qos.c)
target_include_directories(test_cpu_qos PRIVATE core/player/src/platform)
target_link_libraries(test_cpu_qos PRIVATE ${PLAYER_TEST_PLATFORM_LIBS})
add_test(NAME test_cpu_qos COMMAND test_cpu_qos)
set_tests_properties(test_cpu_qos PROPERTIES TIMEOUT 15)

add_executable(test_gpu_counters tests/test_gpu_counters.c
    core/player/src/decode/gpu_counters.c)
target_include_directories(test_gpu_counters PRIVATE core/player/src/decode)
target_link_libraries(test_gpu_counters PRIVATE ${PLAYER_TEST_PLATFORM_LIBS})
add_test(NAME test_gpu_counters COMMAND test_gpu_counters)
set_tests_properties(test_gpu_counters PROPERTIES TIMEOUT 15)

if(WIN32)
    add_executable(test_gpu_probe tests/test_gpu_probe.c ${PLAYER_GPU_PROBE_SRC})
    target_compile_definitions(test_gpu_probe PRIVATE PLAYER_STATIC)
    target_include_directories(test_gpu_probe PRIVATE
        core/player/include ${PLAYER_CORE_PRIVATE_INCLUDE_DIRS})
    target_link_libraries(test_gpu_probe PRIVATE ffmpeg
        ${PLAYER_TEST_HW_LIBS} ${PLAYER_TEST_PLATFORM_LIBS})
    add_test(NAME test_gpu_probe COMMAND test_gpu_probe)
    set_tests_properties(test_gpu_probe PROPERTIES TIMEOUT 30 SKIP_RETURN_CODE 77)
    player_copy_runtime(test_gpu_probe)

    add_executable(test_gpu_device_pool tests/test_gpu_device_pool.c
        ${PLAYER_GPU_PROBE_SRC})
    target_compile_definitions(test_gpu_device_pool PRIVATE PLAYER_STATIC)
    target_include_directories(test_gpu_device_pool PRIVATE
        core/player/include ${PLAYER_CORE_PRIVATE_INCLUDE_DIRS})
    target_link_libraries(test_gpu_device_pool PRIVATE ffmpeg
        ${PLAYER_TEST_HW_LIBS} ${PLAYER_TEST_PLATFORM_LIBS})
    add_test(NAME test_gpu_device_pool COMMAND test_gpu_device_pool)
    set_tests_properties(test_gpu_device_pool PROPERTIES TIMEOUT 30 SKIP_RETURN_CODE 77)
    player_copy_runtime(test_gpu_device_pool)
endif()

# Render adapter module: pure policy + once-per-process apply with an injected
# adapter source (no GPU needed). The real probe is linked for the default source.
add_executable(test_render_adapter tests/test_render_adapter.c
    core/player/src/engine/render_adapter.c ${PLAYER_GPU_PROBE_SRC})
target_compile_definitions(test_render_adapter PRIVATE PLAYER_STATIC)
target_include_directories(test_render_adapter PRIVATE
    core/player/include ${PLAYER_CORE_PRIVATE_INCLUDE_DIRS} tests)
target_link_libraries(test_render_adapter PRIVATE ffmpeg
    ${PLAYER_TEST_HW_LIBS} ${PLAYER_TEST_PLATFORM_LIBS})
add_test(NAME test_render_adapter COMMAND test_render_adapter)
set_tests_properties(test_render_adapter PROPERTIES TIMEOUT 30)
player_copy_runtime(test_render_adapter)

add_executable(test_gpu_allocator tests/test_gpu_allocator.c
    core/player/src/decode/gpu_allocator.c)
target_include_directories(test_gpu_allocator PRIVATE
    core/player/src/decode core/player/src/platform)
target_link_libraries(test_gpu_allocator PRIVATE ${PLAYER_TEST_PLATFORM_LIBS})
add_test(NAME test_gpu_allocator COMMAND test_gpu_allocator)
set_tests_properties(test_gpu_allocator PROPERTIES TIMEOUT 15)

add_executable(test_gpu_capacity tests/test_gpu_capacity.c
    core/player/src/decode/gpu_capacity.c)
target_include_directories(test_gpu_capacity PRIVATE
    core/player/src/decode core/player/src/platform)
target_compile_definitions(test_gpu_capacity PRIVATE
    GPU_CAPACITY_TEST_DATA="${CMAKE_CURRENT_SOURCE_DIR}/tests/data"
    GPU_CAPACITY_TEST_TMP="${CMAKE_CURRENT_BINARY_DIR}")
target_link_libraries(test_gpu_capacity PRIVATE ${PLAYER_TEST_PLATFORM_LIBS})
add_test(NAME test_gpu_capacity COMMAND test_gpu_capacity)
set_tests_properties(test_gpu_capacity PROPERTIES TIMEOUT 15)

# gpu_calibrate's JSON writer round-trips through the plugin's reader.
add_executable(test_gpu_calibrate_json tests/test_gpu_calibrate_json.c
    core/player/src/decode/gpu_capacity.c)
target_include_directories(test_gpu_calibrate_json PRIVATE
    core/player/src/decode core/player/src/platform)
target_compile_definitions(test_gpu_calibrate_json PRIVATE
    GPU_CAPACITY_TEST_TMP="${CMAKE_CURRENT_BINARY_DIR}")
target_link_libraries(test_gpu_calibrate_json PRIVATE ${PLAYER_TEST_PLATFORM_LIBS})
add_test(NAME test_gpu_calibrate_json COMMAND test_gpu_calibrate_json)
set_tests_properties(test_gpu_calibrate_json PROPERTIES TIMEOUT 15)
add_executable(test_gpu_calibrate_render tests/test_gpu_calibrate_render.c
    core/player/src/decode/gpu_capacity.c)
target_include_directories(test_gpu_calibrate_render PRIVATE
    core/player/src/decode core/player/src/platform)
target_link_libraries(test_gpu_calibrate_render PRIVATE ${PLAYER_TEST_PLATFORM_LIBS})
add_test(NAME test_gpu_calibrate_render COMMAND test_gpu_calibrate_render)
set_tests_properties(test_gpu_calibrate_render PROPERTIES TIMEOUT 15)
add_executable(test_gpu_calibrate_report tests/test_gpu_calibrate_report.cpp
    tools/gpu_calibrate/report.cpp core/player/src/decode/gpu_capacity.c)
target_include_directories(test_gpu_calibrate_report PRIVATE
    tools/gpu_calibrate core/player/src/decode core/player/src/platform)
target_compile_options(test_gpu_calibrate_report PRIVATE $<$<CXX_COMPILER_ID:MSVC>:/utf-8>)
target_link_libraries(test_gpu_calibrate_report PRIVATE ${PLAYER_TEST_PLATFORM_LIBS})
add_test(NAME test_gpu_calibrate_report COMMAND test_gpu_calibrate_report)
set_tests_properties(test_gpu_calibrate_report PROPERTIES TIMEOUT 15)
add_executable(test_gpu_calibrate_install tests/test_gpu_calibrate_install.cpp
    tools/gpu_calibrate/install.cpp core/player/src/decode/gpu_capacity.c)
target_include_directories(test_gpu_calibrate_install PRIVATE
    tools/gpu_calibrate core/player/src/decode core/player/src/platform)
target_compile_options(test_gpu_calibrate_install PRIVATE $<$<CXX_COMPILER_ID:MSVC>:/utf-8>)
target_compile_definitions(test_gpu_calibrate_install PRIVATE
    GPU_CAPACITY_TEST_TMP="${CMAKE_CURRENT_BINARY_DIR}")
target_link_libraries(test_gpu_calibrate_install PRIVATE ${PLAYER_TEST_PLATFORM_LIBS})
add_test(NAME test_gpu_calibrate_install COMMAND test_gpu_calibrate_install)
set_tests_properties(test_gpu_calibrate_install PROPERTIES TIMEOUT 15)
add_executable(test_gpu_calibrate_budget_plan tests/test_gpu_calibrate_budget_plan.cpp
    tools/gpu_calibrate/budget_plan.cpp)
target_include_directories(test_gpu_calibrate_budget_plan PRIVATE tools/gpu_calibrate)
add_test(NAME test_gpu_calibrate_budget_plan COMMAND test_gpu_calibrate_budget_plan)
set_tests_properties(test_gpu_calibrate_budget_plan PROPERTIES TIMEOUT 15)

# gpu_calibrate (tools/gpu_calibrate/README.md): measures decode and render
# capacity per GPU and writes gpu_capacity.json. Whole engine compiled in
# (PLAYER_STATIC: pooled devices, probe) + Nv12Shader. Optional: skipped
# without fxc so the core build never depends on it.
option(PLAYER_BUILD_GPU_CALIBRATE "Build the gpu_calibrate tool (Windows, needs fxc)" ON)
if(WIN32 AND PLAYER_BUILD_GPU_CALIBRATE)
    if(PLAYER_FXC)
        add_executable(gpu_calibrate tools/gpu_calibrate/main.cpp
            tools/gpu_calibrate/report.cpp tools/gpu_calibrate/install.cpp
            tools/gpu_calibrate/video_budget.cpp tools/gpu_calibrate/budget_plan.cpp
            plugin/render/nv12shader.cpp ${PLAYER_CORE_SOURCES})
        player_nv12_shader_headers(gpu_calibrate)
        target_compile_definitions(gpu_calibrate PRIVATE PLAYER_STATIC _CRT_SECURE_NO_WARNINGS
            PLAYER_ENABLE_DIAGNOSTIC_LOG=$<BOOL:${PLAYER_ENABLE_DIAGNOSTIC_LOG}>
            GPU_CALIBRATE_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}/tools/gpu_calibrate"
            GPU_CALIBRATE_VERSION="${PROJECT_VERSION}")
        target_include_directories(gpu_calibrate PRIVATE
            plugin core/player/include ${PLAYER_CORE_PRIVATE_INCLUDE_DIRS})
        target_link_libraries(gpu_calibrate PRIVATE ffmpeg ws2_32 bcrypt shell32
            ${PLAYER_TEST_HW_LIBS} ${PLAYER_TEST_PLATFORM_LIBS})
        # Portable: static CRT, no VC++ redistributable needed.
        set_property(TARGET gpu_calibrate PROPERTY
            MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
        # consumed by package_gpu_calibrate: calibrate.cmd checks these before launching
        # (MinGW import libs cannot be delay-loaded, LNK4199)
        set(GPU_CALIBRATE_FFMPEG_DLLS "")
        foreach(_lib avcodec avformat avfilter avutil swscale swresample)
            file(GLOB _d "${FFMPEG_ROOT}/bin/${_lib}-*.dll")
            list(LENGTH _d _n)
            if(NOT _n EQUAL 1)
                message(FATAL_ERROR "gpu_calibrate: expected exactly one ${_lib}-*.dll in ${FFMPEG_ROOT}/bin, found ${_n}")
            endif()
            get_filename_component(_name "${_d}" NAME)
            list(APPEND GPU_CALIBRATE_FFMPEG_DLLS "${_name}")
        endforeach()
        player_copy_runtime(gpu_calibrate)

        # calibrate.cmd: checks that every FFmpeg DLL sits next to the exe
        set(GPU_CALIBRATE_DLL_CHECKS "")
        foreach(_dll ${GPU_CALIBRATE_FFMPEG_DLLS})
            string(APPEND GPU_CALIBRATE_DLL_CHECKS
                "if not exist \"%~dp0${_dll}\" (echo gpu_calibrate: fatal: ${_dll} not found next to gpu_calibrate.exe; copy the whole folder& pause& exit /b 1)\n")
        endforeach()
        string(REGEX REPLACE "\n$" "" GPU_CALIBRATE_DLL_CHECKS "${GPU_CALIBRATE_DLL_CHECKS}")
        configure_file(tools/gpu_calibrate/calibrate.cmd.in
            ${CMAKE_BINARY_DIR}/gpu_calibrate_pkg/calibrate.cmd @ONLY NEWLINE_STYLE CRLF)

        # Test clips + zip (target package_gpu_calibrate, not in ALL). ffmpeg is
        # external: the bundled 3rdparty/FFmpeg has no libx264/libx265.
        set(PLAYER_CLIP_FFMPEG "" CACHE FILEPATH
            "ffmpeg with libx264/libx265, used only to generate gpu_calibrate clips")
        set(_clip_ffmpeg "${PLAYER_CLIP_FFMPEG}")
        if(NOT _clip_ffmpeg)
            find_program(_clip_ffmpeg_found NAMES ffmpeg)
            if(_clip_ffmpeg_found)
                set(_clip_ffmpeg "${_clip_ffmpeg_found}")
            elseif(EXISTS "C:/ffmpeg/bin/ffmpeg.exe")
                set(_clip_ffmpeg "C:/ffmpeg/bin/ffmpeg.exe")
            else()
                message(STATUS "gpu_calibrate: no ffmpeg for clips; package_gpu_calibrate will fail (set PLAYER_CLIP_FFMPEG)")
            endif()
        endif()
        set(_clip_dir ${CMAKE_BINARY_DIR}/gpu_calibrate_clips)
        # stamp holding the ffmpeg path: rewritten only when the path changes, so the clips
        # regenerate exactly then (a DEPENDS on the exe itself would break on a bad path)
        file(GENERATE OUTPUT ${CMAKE_BINARY_DIR}/gpu_calibrate_pkg/clip_ffmpeg.stamp
            CONTENT "${_clip_ffmpeg}
")
        add_custom_command(
            OUTPUT ${_clip_dir}/hevc_4k30.mp4 ${_clip_dir}/h264_4k30.mp4
            COMMAND ${CMAKE_COMMAND} "-DFFMPEG=${_clip_ffmpeg}" "-DOUT=${_clip_dir}"
                -P ${CMAKE_CURRENT_SOURCE_DIR}/tools/gpu_calibrate/make_clips.cmake
            DEPENDS tools/gpu_calibrate/make_clips.cmake ${CMAKE_BINARY_DIR}/gpu_calibrate_pkg/clip_ffmpeg.stamp
            COMMENT "gpu_calibrate: generating test clips")
        get_filename_component(_linker_dir "${CMAKE_LINKER}" DIRECTORY)
        find_program(GPU_CALIBRATE_DUMPBIN dumpbin HINTS "${_linker_dir}")
        string(REPLACE ";" "," _runtime_pipe "${PLAYER_RUNTIME_FILES}")
        set(_stage ${CMAKE_BINARY_DIR}/gpu_calibrate_pkg/gpu_calibrate_${PROJECT_VERSION})
        add_custom_target(package_gpu_calibrate
            COMMAND ${CMAKE_COMMAND}
                "-DEXE=$<TARGET_FILE:gpu_calibrate>"
                "-DRUNTIME=${_runtime_pipe}"
                "-DCLIPS=${_clip_dir}"
                "-DSRC=${CMAKE_CURRENT_SOURCE_DIR}/tools/gpu_calibrate"
                "-DGENERATED=${CMAKE_BINARY_DIR}/gpu_calibrate_pkg"
                "-DSTAGE=${_stage}"
                "-DZIP=${CMAKE_BINARY_DIR}/dist/gpu_calibrate_${PROJECT_VERSION}.zip"
                "-DDUMPBIN=${GPU_CALIBRATE_DUMPBIN}"
                -P ${CMAKE_CURRENT_SOURCE_DIR}/tools/gpu_calibrate/package.cmake
            DEPENDS gpu_calibrate ${_clip_dir}/hevc_4k30.mp4 ${_clip_dir}/h264_4k30.mp4
                tools/gpu_calibrate/package.cmake tools/gpu_calibrate/README.txt
            COMMENT "gpu_calibrate: packaging zip")
        # SDK package: tools/ holds the tool, its FFmpeg runtime and README;
        # by default it writes ../qml/Player/gpu_capacity.json (next to player.dll).
        install(TARGETS gpu_calibrate RUNTIME DESTINATION tools)
        install(FILES ${PLAYER_RUNTIME_FILES} DESTINATION tools)
        install(FILES tools/gpu_calibrate/README.md DESTINATION tools RENAME gpu_calibrate.md)
    else()
        message(STATUS "gpu_calibrate: fxc not found, tool skipped")
    endif()
endif()
