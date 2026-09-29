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

add_library(player SHARED
    src/engine/player.c
    src/engine/player_lifecycle.c
    src/engine/player_control.c
    src/engine/player_query.c
    src/engine/player_process.c
    src/engine/player_video.c
    src/engine/player_audio.c
    src/engine/player_log.c
    src/engine/player_subtitle.c
    src/engine/player_stream.c
    src/engine/clock.c
    src/stats/player_stats.c
    src/recording/player_record.c
    src/queue/packet_queue.c
    src/queue/frame_queue.c
    src/output/frame_slot.c
    src/output/output_scaler.c
    src/decode/decoder.c
    src/decode/load_monitor.c
    src/decode/cpu_probe.c
    src/decode/backend_governor.c
    src/decode/gpu_probe.c
    src/decode/decode_scheduler.c
    src/decode/hw_decoder.c
    src/platform/player_compat.c
    src/source/player_source.c
    src/source/player_url.c
    src/source/client/player_source_client.c
    src/source/client/client.c
    src/source/client/describe_info.c
    src/third_party/cjson/cJSON.c)

target_compile_definitions(player PRIVATE
    PLAYER_EXPORTS _CRT_SECURE_NO_WARNINGS)
target_compile_definitions(player PUBLIC
    PLAYER_ENABLE_DIAGNOSTIC_LOG=$<BOOL:${PLAYER_ENABLE_DIAGNOSTIC_LOG}>)
target_include_directories(player
    PUBLIC
        $<BUILD_INTERFACE:${PLAYER_CORE_DIR}/include>
        $<INSTALL_INTERFACE:include>
    PRIVATE ${PLAYER_CORE_PRIVATE_INCLUDE_DIRS})
target_link_libraries(player PRIVATE ffmpeg ws2_32 bcrypt dxguid pdh)

install(FILES
    include/player.h
    include/player_types.h
    DESTINATION include/player)

# The repository-level unit tests compile selected private components directly.
# Export only their include roots; consumers of player never receive these.
set(PLAYER_CORE_DIR ${PLAYER_CORE_DIR} PARENT_SCOPE)
set(PLAYER_CORE_PRIVATE_INCLUDE_DIRS
    ${PLAYER_CORE_PRIVATE_INCLUDE_DIRS} PARENT_SCOPE)
