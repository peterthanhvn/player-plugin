#!/usr/bin/env bash
# Build and package the Windows QML plugin.
#
# Source:         <lib_3rdparty>/player-sample
# Build tree:     <lib_3rdparty>/player-sample/build/windows
# Package output: <lib_3rdparty>/player-plugin/windows
#
# Examples:
#   ./scripts/build_window.sh
#   ./scripts/build_window.sh --clean --test
#   ./scripts/build_window.sh --qt-root /c/Qt/6.11.1/msvc2022_64

set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
PROJECT_ROOT="$(cd "$SCRIPT_DIR/.." && pwd)"
BUILD_DIR="$PROJECT_ROOT/build/windows"
OUTPUT_DIR="$PROJECT_ROOT/../../player-plugin/windows"

if [ ! -x "$PROJECT_ROOT/build.sh" ]; then
    printf 'ERROR: build script is missing or not executable: %s\n' \
        "$PROJECT_ROOT/build.sh" >&2
    exit 1
fi

# Delegate toolchain detection, FFmpeg validation, Qt/PySide6 ABI checks,
# compilation and installation to the canonical build entry point. Fixed
# paths come last so this packaging script always writes to windows/.
exec "$PROJECT_ROOT/build.sh" "$@" \
    --build-dir "$BUILD_DIR" \
    --install-prefix "$OUTPUT_DIR"
