cmake_minimum_required(VERSION 3.16)
project(libplayer VERSION 1.0.0 LANGUAGES C CXX)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# ============================================================================
# Boost Setup
# ============================================================================
set(BOOST_ROOT "C:/Users/Remote PC BE Team/Downloads/boost_1_82_0/boost_1_82_0")
set(Boost_USE_STATIC_LIBS ON)
set(Boost_USE_MULTITHREADED ON)
set(Boost_USE_STATIC_RUNTIME OFF)

find_package(Boost REQUIRED)

# ============================================================================
# FFmpeg — system installation (pkg-config / vcpkg / manual)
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
# BUILD SHARED LIBRARY (player)
# ============================================================================

find_package(Threads REQUIRED)

add_library(player SHARED player.c player.h client.c client.h)

target_compile_definitions(player PRIVATE PLAYER_EXPORTS)
target_include_directories(player PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})

target_link_libraries(player PRIVATE
    ${FFMPEG_TARGET}
    Threads::Threads
)

if(WIN32)
    target_link_libraries(player PRIVATE ws2_32 bcrypt)
endif()

set_target_properties(player PROPERTIES
    VERSION ${PROJECT_VERSION}
    SOVERSION 1
    OUTPUT_NAME "player"
)

# ============================================================================
# BUILD SAMPLE CLIENT
# ============================================================================

add_executable(client client.cpp)
target_include_directories(client PRIVATE 
    ${CMAKE_CURRENT_SOURCE_DIR}
    ${Boost_INCLUDE_DIRS}
)
target_link_libraries(client PRIVATE
    Boost::boost
    Threads::Threads
)

if(WIN32)
    target_link_libraries(client PRIVATE ws2_32 bcrypt)
endif()

