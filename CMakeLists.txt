cmake_minimum_required(VERSION 3.16)
project(libplayer VERSION 1.0.0 LANGUAGES C)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)

# ============================================================================
# FFmpeg — system installation (pkg-config / vcpkg / manual)
#
# Auto-detect order:
#   1) pkg-config (Linux, MSYS2, MinGW)
#   2) find_path / find_library on system / CMAKE_PREFIX_PATH / FFMPEG_ROOT
#
# If auto-detect fails, configure with one of:
#   -DCMAKE_TOOLCHAIN_FILE=<vcpkg>/scripts/buildsystems/vcpkg.cmake     (vcpkg)
#   -DFFMPEG_ROOT=<path>            (manual install; expects include/ and lib/)
#   -DCMAKE_PREFIX_PATH=<path>      (any prefix containing FFmpeg)
# ============================================================================

set(FFMPEG_ROOT "" CACHE PATH "Optional FFmpeg install prefix (with include/ and lib/)")

# 1) Try pkg-config first
find_package(PkgConfig QUIET)
if(PkgConfig_FOUND)
    pkg_check_modules(FFMPEG QUIET IMPORTED_TARGET
        libavcodec libavformat libavutil libswscale)
endif()

if(FFMPEG_FOUND)
    message(STATUS "FFmpeg: pkg-config (avcodec ${FFMPEG_libavcodec_VERSION})")
    set(FFMPEG_TARGET PkgConfig::FFMPEG)
else()
    # 2) Fallback: find_path / find_library
    if(FFMPEG_ROOT)
        list(APPEND CMAKE_PREFIX_PATH "${FFMPEG_ROOT}")
    endif()

    find_path(FFMPEG_INCLUDE_DIR libavcodec/avcodec.h)
    find_library(AVCODEC_LIB  avcodec)
    find_library(AVFORMAT_LIB avformat)
    find_library(AVUTIL_LIB   avutil)
    find_library(SWSCALE_LIB  swscale)

    if(NOT FFMPEG_INCLUDE_DIR OR NOT AVCODEC_LIB OR NOT AVFORMAT_LIB
       OR NOT AVUTIL_LIB OR NOT SWSCALE_LIB)
        message(FATAL_ERROR
            "FFmpeg not found. Install via system package manager / vcpkg, "
            "or pass -DFFMPEG_ROOT=<path> (expecting include/ and lib/).\n"
            "  include:  ${FFMPEG_INCLUDE_DIR}\n"
            "  avcodec:  ${AVCODEC_LIB}\n"
            "  avformat: ${AVFORMAT_LIB}\n"
            "  avutil:   ${AVUTIL_LIB}\n"
            "  swscale:  ${SWSCALE_LIB}")
    endif()

    message(STATUS "FFmpeg include: ${FFMPEG_INCLUDE_DIR}")
    message(STATUS "FFmpeg avcodec: ${AVCODEC_LIB}")

    add_library(ffmpeg_imported INTERFACE)
    target_include_directories(ffmpeg_imported INTERFACE ${FFMPEG_INCLUDE_DIR})
    target_link_libraries(ffmpeg_imported INTERFACE
        ${AVCODEC_LIB} ${AVFORMAT_LIB} ${AVUTIL_LIB} ${SWSCALE_LIB})
    set(FFMPEG_TARGET ffmpeg_imported)
endif()

# ============================================================================
# BUILD SHARED LIBRARY
# ============================================================================

find_package(Threads REQUIRED)
find_package(Boost REQUIRED COMPONENTS system)

add_library(player SHARED player.c player.h client.c json.hpp)

target_compile_definitions(player PRIVATE PLAYER_EXPORTS)

target_include_directories(player PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})

target_link_libraries(player PRIVATE
    ${FFMPEG_TARGET}
    Threads::Threads
    Boost::system
)

if(WIN32)
    target_link_libraries(player PRIVATE ws2_32 bcrypt)
endif()

set_target_properties(player PROPERTIES
    VERSION ${PROJECT_VERSION}
    SOVERSION 1
    OUTPUT_NAME "player"
)
