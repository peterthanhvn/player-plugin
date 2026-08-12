#!/usr/bin/env bash
#
# Build core + plugin QML bằng MSVC 2022, chạy được từ Git Bash.
#
# Bản tương đương của build.ps1. Dùng cái nào cũng được; giữ cả hai vì nhiều
# người ở đây làm việc trong Git Bash chứ không phải PowerShell.
#
#   ./build.sh                  core + plugin QML, Release
#   ./build.sh --clean --test   xoá build cũ, build xong chạy luôn ctest
#   ./build.sh --no-plugin      chỉ core, không cần cài Qt
#   ./build.sh --qt-root /d/Qt/6.7.3/msvc2022_64 --ffmpeg-root /d/ffmpeg
#
# Kiểm tra quan trọng nhất: Qt SDK dùng để build phải TRÙNG version với Qt mà
# PySide6 mang theo. Lệch version thì plugin vẫn build được nhưng sẽ crash hoặc
# không nạp được lúc chạy, với thông báo không chỉ ra nguyên nhân.

set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
BUILD="$ROOT/build"

CONFIG="Release"
CLEAN=0
RUN_TESTS=0
NO_PLUGIN=0
QT_ROOT=""
FFMPEG_ROOT="$ROOT/../ffmpeg/install"

# ---------------------------------------------------------------------------

step() { printf '\033[36m==> %s\033[0m\n' "$1"; }
note() { printf '    %s\n' "$1"; }
warn() { printf '\033[33m    CẢNH BÁO: %s\033[0m\n' "$1"; }
fail() { printf '\033[31mLỖI: %s\033[0m\n' "$1" >&2; exit 1; }

usage() {
    sed -n '3,17p' "${BASH_SOURCE[0]}" | sed 's/^# \{0,1\}//'
    exit 0
}

# Chuyển /c/foo của MSYS sang C:/foo — cmake nhận đường dẫn kiểu Windows.
to_win() {
    case "$1" in
        /?/*) printf '%s:/%s\n' "$(echo "${1:1:1}" | tr 'a-z' 'A-Z')" "${1:3}" ;;
        *)    printf '%s\n' "$1" ;;
    esac
}

while [ $# -gt 0 ]; do
    case "$1" in
        --clean)        CLEAN=1 ;;
        --test)         RUN_TESTS=1 ;;
        --no-plugin)    NO_PLUGIN=1 ;;
        --debug)        CONFIG="Debug" ;;
        --config)       CONFIG="${2:?--config cần Debug hoặc Release}"; shift ;;
        --qt-root)      QT_ROOT="${2:?--qt-root cần đường dẫn}"; shift ;;
        --ffmpeg-root)  FFMPEG_ROOT="${2:?--ffmpeg-root cần đường dẫn}"; shift ;;
        -h|--help)      usage ;;
        *)              fail "tham số lạ: $1  (dùng --help)" ;;
    esac
    shift
done

FFMPEG_ROOT="$(to_win "$FFMPEG_ROOT")"

# ---------------------------------------------------------------------------
# FFmpeg
# ---------------------------------------------------------------------------

step "Kiểm tra FFmpeg"

ffmpeg_unix="$(cygpath -u "$FFMPEG_ROOT" 2>/dev/null || printf '%s' "$FFMPEG_ROOT")"

[ -f "$ffmpeg_unix/include/libavcodec/avcodec.h" ] ||
    fail "Không thấy header FFmpeg ở $FFMPEG_ROOT/include. Dùng --ffmpeg-root <đường dẫn>."

# Core build bằng MSVC nên cần import lib .lib, không dùng được .dll.a của MinGW.
if [ ! -f "$ffmpeg_unix/bin/avcodec.lib" ] && \
   [ ! -f "$ffmpeg_unix/lib/avcodec.lib" ]; then
    fail "$FFMPEG_ROOT thiếu bin/avcodec.lib hoặc lib/avcodec.lib.
Project build bằng MSVC nên cần import library .lib."
fi

note "FFmpeg: $FFMPEG_ROOT"

# ---------------------------------------------------------------------------
# Qt — chỉ cần khi build plugin
# ---------------------------------------------------------------------------

if [ "$NO_PLUGIN" -eq 0 ]; then
    step "Kiểm tra Qt"

    if [ -z "$QT_ROOT" ]; then
        # Dò các bản Qt 6 có kit msvc2022_64, ưu tiên bản mới nhất.
        # sort -V để 6.10.0 xếp trên 6.9.0, khác hẳn sort thường.
        for d in $(ls -1 /c/Qt 2>/dev/null | grep -E '^6\.[0-9]+\.[0-9]+$' | sort -Vr); do
            if [ -d "/c/Qt/$d/msvc2022_64/lib/cmake/Qt6" ]; then
                QT_ROOT="/c/Qt/$d/msvc2022_64"
                break
            fi
        done
        [ -n "$QT_ROOT" ] || fail "Không tự dò được Qt trong C:/Qt.
Dùng --qt-root <đường dẫn tới .../msvc2022_64>, hoặc --no-plugin nếu chỉ cần core."
    fi

    qt_unix="$(cygpath -u "$QT_ROOT" 2>/dev/null || printf '%s' "$QT_ROOT")"
    [ -d "$qt_unix/lib/cmake/Qt6" ] ||
        fail "$QT_ROOT không giống thư mục Qt (thiếu lib/cmake/Qt6)."

    QT_VERSION="$(basename "$(dirname "$qt_unix")")"
    QT_ROOT_WIN="$(to_win "$QT_ROOT")"
    note "Qt SDK: $QT_ROOT_WIN  (version $QT_VERSION)"

    # -- Đối chiếu version với PySide6 -------------------------------------
    #
    # Plugin nạp vào tiến trình Python sẽ dùng Qt DLL CỦA PySide6, không phải của
    # SDK. Hai bên lệch version là hỏng chắc chắn, mà lúc chạy chỉ thấy "The
    # specified module could not be found" hoặc crash im lặng.
    pyside_qt="$(python -c 'from PySide6.QtCore import qVersion; print(qVersion())' 2>/dev/null || true)"

    if [ -z "$pyside_qt" ]; then
        note "Không hỏi được version Qt của PySide6 (chưa cài?) — bỏ qua bước đối chiếu."
    elif [ "$pyside_qt" != "$QT_VERSION" ]; then
        fail "Qt SDK ($QT_VERSION) KHÁC Qt của PySide6 ($pyside_qt).

Plugin build bằng SDK nhưng lúc chạy dùng Qt DLL của PySide6, nên lệch version là
crash hoặc không nạp được — và thông báo lỗi sẽ không nói ra nguyên nhân.

Chọn một trong hai:
  - Cài Qt $pyside_qt qua Qt Maintenance Tool rồi trỏ --qt-root tới kit msvc2022_64 của nó.
  - Hoặc cài PySide6 đúng version $QT_VERSION :  pip install \"PySide6==$QT_VERSION\""
    else
        note "PySide6 dùng Qt $pyside_qt — khớp."
    fi
fi

# ---------------------------------------------------------------------------
# Cấu hình và build
# ---------------------------------------------------------------------------

if [ "$CLEAN" -eq 1 ] && [ -d "$BUILD" ]; then
    step "Xoá $BUILD"
    rm -rf "$BUILD"
fi

step "Cấu hình"

cmake_args=(
    -G "Visual Studio 17 2022" -A x64
    -S "$(to_win "$ROOT")" -B "$(to_win "$BUILD")"
    "-DFFMPEG_ROOT=$FFMPEG_ROOT"
)

if [ "$NO_PLUGIN" -eq 1 ]; then
    cmake_args+=("-DBUILD_QML_PLUGIN=OFF")
    note "Bỏ qua plugin QML (--no-plugin)"
else
    cmake_args+=("-DBUILD_QML_PLUGIN=ON" "-DCMAKE_PREFIX_PATH=$QT_ROOT_WIN")
fi

cmake "${cmake_args[@]}" || fail "cmake configure thất bại"

step "Build ($CONFIG)"
cmake --build "$(to_win "$BUILD")" --config "$CONFIG" --parallel || fail "cmake build thất bại"

if [ "$NO_PLUGIN" -eq 0 ]; then
    step "Cài Player QML SDK"
    cmake --install "$(to_win "$BUILD")" --config "$CONFIG" \
        --prefix "$(to_win "$ROOT/dist/player-plugin")" || fail "cmake install thất bại"
fi

# ---------------------------------------------------------------------------
# Test
# ---------------------------------------------------------------------------

if [ "$RUN_TESTS" -eq 1 ]; then
    step "Chạy test"
    ctest --test-dir "$(to_win "$BUILD")" -C "$CONFIG" --output-on-failure ||
        fail "có test thất bại"
fi

# ---------------------------------------------------------------------------
# Tổng kết
# ---------------------------------------------------------------------------

echo
step "Xong"
note "core:        build/$CONFIG/player.dll"
note "probe_frame: build/$CONFIG/probe_frame.exe"

if [ "$NO_PLUGIN" -eq 0 ]; then
    note "plugin SDK:  dist/player-plugin/qml/Player/playerqml.dll"

    # player.dll và FFmpeg được CMake chép sang cạnh plugin — thiếu thì lúc chạy
    # Qt chỉ báo "module could not be found" mà không nói thiếu cái gì.
    for f in playerqml.dll qmldir player.dll avcodec-61.dll; do
        [ -f "$ROOT/dist/player-plugin/qml/Player/$f" ] || warn "thiếu $f trong plugin SDK"
    done
fi

echo
[ "$RUN_TESTS" -eq 1 ] || note "Chạy test:  ctest --test-dir build -C $CONFIG --output-on-failure"
if [ "$NO_PLUGIN" -eq 0 ]; then
    note "Chạy app:   python app/main.py"
    note "Chẩn đoán:  python app/harness.py   (sửa URLS ở đầu file)"
fi
