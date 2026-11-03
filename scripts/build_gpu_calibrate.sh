#!/usr/bin/env bash
# Build the portable gpu_calibrate package (.zip) for field machines.
#
# Output: <build-dir>/dist/gpu_calibrate_<version>.zip
#         (gpu_calibrate.exe, FFmpeg DLLs, clips/, calibrate.cmd, README.txt)
#
# Examples:
#   ./scripts/build_gpu_calibrate.sh
#   ./scripts/build_gpu_calibrate.sh --clean
#   ./scripts/build_gpu_calibrate.sh --ffmpeg /d/tools/ffmpeg/bin/ffmpeg.exe
#   ./scripts/build_gpu_calibrate.sh --with-plugin --out /d/release
#
# Options:
#   --ffmpeg FILE   ffmpeg with libx264 + libx265, used only to generate the
#                   test clips (default: ffmpeg on PATH, then C:/ffmpeg/bin)
#   --out DIR       also copy the zip to DIR
#   --with-plugin   build in build/windows with the QML plugin (needs Qt), the
#                   tree ./scripts/build_window.sh uses; default: core only in
#                   build/gpu_calibrate, which is all gpu_calibrate needs and
#                   leaves build/windows untouched
#   --clean         delete the build tree first
#   --build-dir DIR build tree (overrides the default above)

set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT="$(cd "$SCRIPT_DIR/.." && pwd)"
BUILD_DIR=""
FFMPEG_EXE=""
OUT_DIR=""
WITH_PLUGIN=0
CLEAN=0

step() { printf '\033[36m==> %s\033[0m\n' "$1"; }
fail() { printf '\033[31mERROR: %s\033[0m\n' "$1" >&2; exit 1; }
usage() { sed -n '2,23p' "${BASH_SOURCE[0]}" | sed 's/^# \{0,1\}//'; exit 0; }
to_win() {
    case "$1" in
        /?/*) printf '%s:/%s\n' "$(echo "${1:1:1}" | tr 'a-z' 'A-Z')" "${1:3}" ;;
        *)    printf '%s\n' "$1" ;;
    esac
}

while [ $# -gt 0 ]; do
    case "$1" in
        --ffmpeg)      FFMPEG_EXE="${2:?--ffmpeg needs a path}"; shift ;;
        --out)         OUT_DIR="${2:?--out needs a directory}"; shift ;;
        --with-plugin) WITH_PLUGIN=1 ;;
        --clean)       CLEAN=1 ;;
        --build-dir)   BUILD_DIR="${2:?--build-dir needs a path}"; shift ;;
        -h|--help)     usage ;;
        *)             fail "unknown option: $1 (see --help)" ;;
    esac
    shift
done
if [ -z "$BUILD_DIR" ]; then
    [ "$WITH_PLUGIN" -eq 1 ] && BUILD_DIR="$ROOT/build/windows" || BUILD_DIR="$ROOT/build/gpu_calibrate"
fi
case "$BUILD_DIR" in /*|?:*) ;; *) BUILD_DIR="$ROOT/$BUILD_DIR" ;; esac

if [ -z "$FFMPEG_EXE" ]; then
    FFMPEG_EXE="$(command -v ffmpeg 2>/dev/null || true)"
    [ -z "$FFMPEG_EXE" ] && [ -x /c/ffmpeg/bin/ffmpeg.exe ] && FFMPEG_EXE=/c/ffmpeg/bin/ffmpeg.exe
fi
[ -n "$FFMPEG_EXE" ] && [ -x "$FFMPEG_EXE" ] ||
    fail "no ffmpeg found for the test clips; pass --ffmpeg <ffmpeg.exe> (needs libx264 + libx265)"
encoders="$("$FFMPEG_EXE" -hide_banner -encoders 2>/dev/null || true)"
for enc in libx264 libx265; do
    printf '%s' "$encoders" | grep -q " $enc " ||
        fail "$FFMPEG_EXE has no $enc encoder; pass --ffmpeg with a build that has libx264 + libx265"
done

step "Build (core$([ "$WITH_PLUGIN" -eq 1 ] && echo ' + plugin'))"
build_args=(--build-dir "$BUILD_DIR")
[ "$CLEAN" -eq 1 ] && build_args+=(--clean)
[ "$WITH_PLUGIN" -eq 0 ] && build_args+=(--no-plugin)
"$ROOT/build.sh" "${build_args[@]}"

step "Configure clip ffmpeg: $FFMPEG_EXE"
cmake "$(to_win "$BUILD_DIR")" "-DPLAYER_CLIP_FFMPEG=$(to_win "$FFMPEG_EXE")" >/dev/null ||
    fail "cmake re-configure failed"

step "Package gpu_calibrate"
cmake --build "$(to_win "$BUILD_DIR")" --config Release --target package_gpu_calibrate ||
    fail "package_gpu_calibrate failed"

zip="$(ls -t "$BUILD_DIR"/dist/gpu_calibrate_*.zip 2>/dev/null | head -1)"
[ -n "$zip" ] || fail "no zip under $BUILD_DIR/dist"
if [ -n "$OUT_DIR" ]; then
    mkdir -p "$OUT_DIR"
    cp -f "$zip" "$OUT_DIR/"
    zip="$OUT_DIR/$(basename "$zip")"
fi

step "Done"
printf '    %s (%s)\n' "$zip" "$(du -h "$zip" | cut -f1)"
printf '    On the field machine: unzip, run calibrate.cmd, send back result\\report_*.txt\n'
