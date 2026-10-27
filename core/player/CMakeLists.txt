set(PLAYER_CORE_DIR ${CMAKE_CURRENT_SOURCE_DIR})
set(PLAYER_CORE_PRIVATE_INCLUDE_DIRS
    ${PLAYER_CORE_DIR}/src/engine
    ${PLAYER_CORE_DIR}/src/decode
    ${PLAYER_CORE_DIR}/src/queue
    ${PLAYER_CORE_DIR}/src/output
    ${PLAYER_CORE_DIR}/src/source
    ${PLAYER_CORE_DIR}/src/source/client
    ${PLAYER_CORE_DIR}/src/recording
    ${PLAYER_CORE_DIR}/src/stats
    ${PLAYER_CORE_DIR}/src/platform
    ${PLAYER_CORE_DIR}/src/third_party/cjson)

# hw_decoder.c is D3D11VA and gpu_probe.c enumerates DXGI — both use COM
# APIs that exist only on Windows. The *_none.c files implement the same
# headers and always report "not supported", so the engine's existing
# AUTO-mode fallback takes every stream straight to software decode.
if(WIN32)
    set(PLAYER_HW_DECODER_SRC ${PLAYER_CORE_DIR}/src/decode/hw_decoder.c
        ${PLAYER_CORE_DIR}/src/decode/secondary_scaler.c)
    set(PLAYER_GPU_PROBE_SRC ${PLAYER_CORE_DIR}/src/decode/gpu_probe.c
        ${PLAYER_CORE_DIR}/src/decode/gpu_counters.c
        ${PLAYER_CORE_DIR}/src/decode/gpu_device_pool.c)
else()
    set(PLAYER_HW_DECODER_SRC ${PLAYER_CORE_DIR}/src/decode/hw_decoder_none.c)
    set(PLAYER_GPU_PROBE_SRC ${PLAYER_CORE_DIR}/src/decode/gpu_probe_none.c
        ${PLAYER_CORE_DIR}/src/decode/gpu_counters.c)
endif()
set(PLAYER_HW_DECODER_SRC ${PLAYER_HW_DECODER_SRC} PARENT_SCOPE)
set(PLAYER_GPU_PROBE_SRC ${PLAYER_GPU_PROBE_SRC} PARENT_SCOPE)

set(PLAYER_CORE_SOURCES
    src/engine/player.c
    src/engine/player_lifecycle.c
    src/engine/player_control.c
    src/engine/player_query.c
    src/engine/player_process.c
    src/engine/player_video.c
    src/engine/player_audio.c
    src/engine/player_log.c
    src/engine/render_adapter.c
    src/engine/player_subtitle.c
    src/engine/player_stream.c
    src/engine/clock.c
    src/stats/player_stats.c
    src/recording/player_record.c
    src/queue/packet_queue.c
    src/queue/frame_queue.c
    src/output/frame_slot.c
    src/output/output_scaler.c
    src/output/view_rect.c
    src/decode/decoder.c
    src/decode/cpu_probe.c
    src/decode/cpu_sampler.c
    src/decode/gpu_allocator.c
    src/decode/gpu_capacity.c
    ${PLAYER_GPU_PROBE_SRC}
    src/decode/decode_scheduler.c
    ${PLAYER_HW_DECODER_SRC}
    src/platform/player_compat.c
    src/platform/cpu_qos.c
    src/source/player_source.c
    src/source/player_url.c
    src/source/client/player_source_client.c
    src/source/client/client.c
    src/source/client/describe_info.c
    src/third_party/cjson/cJSON.c)
add_library(player SHARED ${PLAYER_CORE_SOURCES})

target_compile_definitions(player PRIVATE
    PLAYER_EXPORTS _CRT_SECURE_NO_WARNINGS)
target_compile_definitions(player PUBLIC
    PLAYER_ENABLE_DIAGNOSTIC_LOG=$<BOOL:${PLAYER_ENABLE_DIAGNOSTIC_LOG}>)
target_include_directories(player
    PUBLIC
        $<BUILD_INTERFACE:${PLAYER_CORE_DIR}/include>
        $<INSTALL_INTERFACE:include>
    PRIVATE ${PLAYER_CORE_PRIVATE_INCLUDE_DIRS})
if(WIN32)
    target_link_libraries(player PRIVATE ffmpeg ws2_32 bcrypt dxguid d3d11 dxgi gdi32)
else()
    find_package(Threads REQUIRED)
    target_link_libraries(player PRIVATE ffmpeg Threads::Threads m ${CMAKE_DL_LIBS})
endif()

install(FILES
    include/player.h
    include/player_types.h
    DESTINATION include/player)

# The repository-level unit tests compile selected private components directly.
# Export only their include roots; consumers of player never receive these.
set(PLAYER_CORE_DIR ${PLAYER_CORE_DIR} PARENT_SCOPE)
# Whole-core list (absolute) for tests that link the engine statically and
# reach its non-exported test hooks.
set(_core_sources)
foreach(_src IN LISTS PLAYER_CORE_SOURCES)
    if(IS_ABSOLUTE "${_src}")
        list(APPEND _core_sources "${_src}")
    else()
        list(APPEND _core_sources "${PLAYER_CORE_DIR}/${_src}")
    endif()
endforeach()
set(PLAYER_CORE_SOURCES ${_core_sources} PARENT_SCOPE)
set(PLAYER_CORE_PRIVATE_INCLUDE_DIRS
    ${PLAYER_CORE_PRIVATE_INCLUDE_DIRS} PARENT_SCOPE)
