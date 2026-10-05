#!/usr/bin/env bash
# Build and package the Linux QML plugin.
#
# Source:         <lib_3rdparty>/source/player-plugin (this repo)
# Build tree:     <this repo>/build/linux
# Package output: <lib_3rdparty>/player-plugin/linux
#
# Yêu cầu hệ thống (một lần):
#   sudo apt install build-essential cmake libgl1-mesa-dev libglx-dev \
#       libxkbcommon-dev libxkbcommon-x11-dev libvulkan-dev libva-dev libvdpau-dev
#
# Qt6 dev SDK phải TRÙNG version với Qt mà PySide6 mang theo (plugin dùng Qt
# private ABI — lệch version thì vẫn build được nhưng nạp vào PySide6 sẽ lỗi
# "cannot open shared object file" hoặc crash im lặng). Ubuntu apt chỉ có Qt
# 6.4 (quá cũ) nên cần cài qua aqtinstall:
#   pip install aqtinstall
#   python -m aqt install-qt linux desktop <version> linux_gcc_64 \
#       -m qtmultimedia qtshadertools -O "$HOME/Qt"
# (thay <version> bằng: python -c 'from PySide6.QtCore import qVersion; print(qVersion())')
#
# Examples:
#   ./scripts/build_linux.sh
#   ./scripts/build_linux.sh --clean --test
#   ./scripts/build_linux.sh --no-plugin
#   ./scripts/build_linux.sh --qt-root ~/Qt/6.11.1/gcc_64
#   ./scripts/build_linux.sh --qt-root ~/Qt/6.11.1/gcc_64 \
#       --build-dir build-qt611 --install-prefix ../player-plugin-qt611

set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT="$(cd "$SCRIPT_DIR/.." && pwd)"
BUILD="$ROOT/build/linux"
# App dùng SDK độc lập nằm cùng cấp với source repository:
#   lib_3rdparty/source/player-plugin  (repo này)
#   lib_3rdparty/player-plugin/linux   (package output)
INSTALL_PREFIX="$ROOT/../../player-plugin/linux"

CONFIG="Release"
CLEAN=0
RUN_TESTS=0
NO_PLUGIN=0
QT_ROOT=""
FFMPEG_ROOT="$ROOT/3rdparty/FFmpeg/install"

# ---------------------------------------------------------------------------

step() { printf '\033[36m==> %s\033[0m\n' "$1"; }
note() { printf '    %s\n' "$1"; }
warn() { printf '\033[33m    CẢNH BÁO: %s\033[0m\n' "$1"; }
fail() { printf '\033[31mLỖI: %s\033[0m\n' "$1" >&2; exit 1; }

usage() {
    sed -n '3,25p' "${BASH_SOURCE[0]}" | sed 's/^# \{0,1\}//'
    exit 0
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
        --build-dir)    BUILD="${2:?--build-dir cần đường dẫn}"; shift ;;
        --install-prefix) INSTALL_PREFIX="${2:?--install-prefix cần đường dẫn}"; shift ;;
        -h|--help)      usage ;;
        *)              fail "tham số lạ: $1  (dùng --help)" ;;
    esac
    shift
done

case "$BUILD" in
    /*) ;;
    *) BUILD="$ROOT/$BUILD" ;;
esac
case "$INSTALL_PREFIX" in
    /*) ;;
    *) INSTALL_PREFIX="$ROOT/$INSTALL_PREFIX" ;;
esac

# ---------------------------------------------------------------------------
# Toolchain
# ---------------------------------------------------------------------------

step "Kiểm tra toolchain"

for tool in cmake gcc g++ make; do
    command -v "$tool" >/dev/null 2>&1 ||
        fail "Thiếu $tool. Cài: sudo apt install build-essential cmake"
done
note "gcc:   $(gcc --version | head -1)"
note "cmake: $(cmake --version | head -1)"

# ---------------------------------------------------------------------------
# FFmpeg
# ---------------------------------------------------------------------------

step "Kiểm tra FFmpeg"

if [ ! -f "$FFMPEG_ROOT/include/libavcodec/avcodec.h" ] ||
   [ ! -f "$FFMPEG_ROOT/lib/libavcodec.so" ]; then
    warn "Không thấy FFmpeg build sẵn ở $FFMPEG_ROOT — tự build bằng scripts/build_ffmpeg_linux.sh"
    [ -x "$SCRIPT_DIR/build_ffmpeg_linux.sh" ] ||
        fail "Không tìm thấy $SCRIPT_DIR/build_ffmpeg_linux.sh"
    "$SCRIPT_DIR/build_ffmpeg_linux.sh" || fail "Build FFmpeg thất bại"
fi

note "FFmpeg: $FFMPEG_ROOT"

# ---------------------------------------------------------------------------
# Qt — chỉ cần khi build plugin
# ---------------------------------------------------------------------------

if [ "$NO_PLUGIN" -eq 0 ]; then
    step "Kiểm tra Qt"

    PYTHON_CMD="python3"
    command -v "$PYTHON_CMD" >/dev/null 2>&1 || PYTHON_CMD="python"
    pyside_qt="$($PYTHON_CMD -c 'from PySide6.QtCore import qVersion; print(qVersion())' 2>/dev/null || true)"

    if [ -z "$QT_ROOT" ]; then
        # aqtinstall cài vào $HOME/Qt/<version>/gcc_64 theo mặc định. Ưu tiên bản
        # khớp PySide6 vì package build ra chạy demo được ngay; không có thì lấy
        # bản mới nhất tìm thấy để vẫn build được SDK (bootstrap kiểm tra ABI lúc
        # chạy và sẽ báo rõ nếu lệch).
        if [ -n "$pyside_qt" ] && [ -d "$HOME/Qt/$pyside_qt/gcc_64/lib/cmake/Qt6" ]; then
            QT_ROOT="$HOME/Qt/$pyside_qt/gcc_64"
        fi
        for d in $(ls -1 "$HOME/Qt" 2>/dev/null | grep -E '^6\.[0-9]+\.[0-9]+$' | sort -Vr); do
            [ -n "$QT_ROOT" ] && break
            if [ -d "$HOME/Qt/$d/gcc_64/lib/cmake/Qt6" ]; then
                QT_ROOT="$HOME/Qt/$d/gcc_64"
            fi
        done
        [ -n "$QT_ROOT" ] || fail "Không tự dò được Qt trong \$HOME/Qt.

Cài qua aqtinstall:
  pip install aqtinstall
  python -m aqt install-qt linux desktop ${pyside_qt:-<version>} linux_gcc_64 \\
      -m qtmultimedia qtshadertools -O \"\$HOME/Qt\"

Hoặc dùng --qt-root <đường dẫn tới .../gcc_64>, hoặc --no-plugin nếu chỉ cần core."
    fi

    [ -d "$QT_ROOT/lib/cmake/Qt6" ] ||
        fail "$QT_ROOT không giống thư mục Qt (thiếu lib/cmake/Qt6)."

    QT_VERSION="$(basename "$(dirname "$QT_ROOT")")"
    note "Qt SDK: $QT_ROOT  (version $QT_VERSION)"

    # -- Đối chiếu version với PySide6 -------------------------------------
    #
    # Plugin nạp vào tiến trình Python sẽ dùng Qt .so CỦA PySide6, không phải
    # của SDK build. Hai bên lệch version là hỏng chắc chắn, mà lúc chạy chỉ
    # thấy "cannot open shared object file" hoặc crash im lặng.
    if [ -z "$pyside_qt" ]; then
        warn "Không hỏi được version Qt của PySide6. SDK vẫn được build nhưng chưa thể chạy demo."
    elif [ "$pyside_qt" != "$QT_VERSION" ]; then
        warn "Qt SDK ($QT_VERSION) khác Qt của PySide6 ($pyside_qt).

Build vẫn tiếp tục và package sẽ ghi qtVersion=$QT_VERSION. KHÔNG chạy package
bằng PySide6 $pyside_qt vì plugin dùng Qt private ABI.

Để chạy được package vừa build, cài đúng runtime:
  pip install \"PySide6==$QT_VERSION\""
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
    -S "$ROOT" -B "$BUILD"
    -DCMAKE_BUILD_TYPE="$CONFIG"
    "-DFFMPEG_ROOT=$FFMPEG_ROOT"
)

if [ "$NO_PLUGIN" -eq 1 ]; then
    cmake_args+=("-DBUILD_QML_PLUGIN=OFF")
    note "Bỏ qua plugin QML (--no-plugin)"
else
    cmake_args+=("-DBUILD_QML_PLUGIN=ON" "-DCMAKE_PREFIX_PATH=$QT_ROOT")
fi

cmake "${cmake_args[@]}" || fail "cmake configure thất bại"

step "Build ($CONFIG)"
cmake --build "$BUILD" --parallel "$(nproc)" || fail "cmake build thất bại"

if [ "$NO_PLUGIN" -eq 0 ]; then
    step "Cài Player QML SDK"
    cmake --install "$BUILD" --prefix "$INSTALL_PREFIX" || fail "cmake install thất bại"
fi

# ---------------------------------------------------------------------------
# Test
# ---------------------------------------------------------------------------

if [ "$RUN_TESTS" -eq 1 ]; then
    step "Chạy test"
    # RPATH ($ORIGIN + fallback tuyệt đối FFMPEG_ROOT, xem CMakeLists.txt) tự
    # tìm libplayer.so và FFmpeg .so trong build tree — không cần
    # LD_LIBRARY_PATH.
    ctest --test-dir "$BUILD" --output-on-failure || fail "có test thất bại"
fi

# ---------------------------------------------------------------------------
# Tổng kết
# ---------------------------------------------------------------------------

echo
step "Xong"
note "core:        $BUILD/core/player/libplayer.so"
note "probe_frame: $BUILD/probe_frame"

if [ "$NO_PLUGIN" -eq 0 ]; then
    note "plugin SDK:  $INSTALL_PREFIX/qml/Player/libplayerqml.so"

    # libplayer.so và toàn bộ .so của FFmpeg được CMake chép sang cạnh plugin
    # (RPATH $ORIGIN) — thiếu file nào thì package không tự đủ để copy sang
    # máy khác chạy được.
    for f in libplayerqml.so qmldir libplayer.so libavcodec.so; do
        [ -f "$INSTALL_PREFIX/qml/Player/$f" ] || warn "thiếu $f trong plugin SDK"
    done
fi

echo
[ "$RUN_TESTS" -eq 1 ] || note "Chạy test:  ctest --test-dir $BUILD --output-on-failure"
if [ "$NO_PLUGIN" -eq 0 ]; then
    note "Chạy app:   PLAYER_PLUGIN_ROOT=\"$INSTALL_PREFIX\" python3 app/main.py"
    note "Chẩn đoán:  python3 app/harness.py   (sửa URLS ở đầu file)"
fi
