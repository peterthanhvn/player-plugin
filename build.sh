#!/bin/bash
#
# Build libplayer (shared library) using MinGW + system FFmpeg.
#
# Override defaults via env vars or flags:
#   FFMPEG_ROOT=<path>   FFmpeg install prefix (default: C:/ffmpeg)
#   MINGW_BIN=<path>     MinGW bin dir         (default: auto-detect from Qt)
#   BUILD_TYPE=Release   Debug | Release       (default: Release)
#   --clean              Wipe build/ before configuring
#
# Examples:
#   ./build.sh
#   ./build.sh --clean
#   FFMPEG_ROOT=D:/ffmpeg ./build.sh

set -e

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
BUILD_DIR="${SCRIPT_DIR}/build"
BUILD_TYPE="${BUILD_TYPE:-Release}"
FFMPEG_ROOT="${FFMPEG_ROOT:-C:/ffmpeg}"

# ----------------------------------------------------------------------------
# Parse flags
# ----------------------------------------------------------------------------
CLEAN=0
for arg in "$@"; do
    case "$arg" in
        --clean) CLEAN=1 ;;
        -h|--help)
            sed -n '2,16p' "$0"
            exit 0
            ;;
        *) echo "Unknown arg: $arg" >&2; exit 1 ;;
    esac
done

# ----------------------------------------------------------------------------
# Detect MinGW (prefer Qt's bundled toolchain)
# ----------------------------------------------------------------------------
if [ -z "$MINGW_BIN" ]; then
    for candidate in \
        "C:/Qt/Tools/mingw1310_64/bin" \
        "C:/Qt/Tools/mingw1120_64/bin" \
        "C:/Qt/Tools/mingw900_64/bin" \
        "C:/msys64/mingw64/bin"
    do
        if [ -x "$candidate/gcc.exe" ]; then
            MINGW_BIN="$candidate"
            break
        fi
    done
fi

if [ -z "$MINGW_BIN" ] || [ ! -x "$MINGW_BIN/gcc.exe" ]; then
    echo "ERROR: MinGW not found. Set MINGW_BIN=<path-to-mingw/bin>" >&2
    exit 1
fi

export PATH="$MINGW_BIN:$PATH"

# ----------------------------------------------------------------------------
# Sanity check FFmpeg
# ----------------------------------------------------------------------------
if [ ! -f "$FFMPEG_ROOT/include/libavcodec/avcodec.h" ]; then
    echo "ERROR: FFmpeg headers not found at $FFMPEG_ROOT/include" >&2
    echo "       Set FFMPEG_ROOT=<path> (must contain include/ and lib/)" >&2
    exit 1
fi

# ----------------------------------------------------------------------------
# Configure & build
# ----------------------------------------------------------------------------
echo "▶ MinGW:       $MINGW_BIN"
echo "▶ FFmpeg:      $FFMPEG_ROOT"
echo "▶ Build type:  $BUILD_TYPE"
echo "▶ Build dir:   $BUILD_DIR"
echo

if [ "$CLEAN" = "1" ] && [ -d "$BUILD_DIR" ]; then
    echo "🧹 Cleaning $BUILD_DIR"
    rm -rf "$BUILD_DIR"
fi

mkdir -p "$BUILD_DIR"

cmake -G "MinGW Makefiles" \
      -S "$SCRIPT_DIR" \
      -B "$BUILD_DIR" \
      -DCMAKE_BUILD_TYPE="$BUILD_TYPE" \
      -DCMAKE_MAKE_PROGRAM="$MINGW_BIN/mingw32-make.exe" \
      -DCMAKE_C_COMPILER="$MINGW_BIN/gcc.exe" \
      -DFFMPEG_ROOT="$FFMPEG_ROOT"

cmake --build "$BUILD_DIR" --parallel

echo
echo "✅ Built: $BUILD_DIR/libplayer.dll"
