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
#   ./build.sh --qt-root /c/Qt/6.11.1/msvc2022_64 --ffmpeg-root /d/ffmpeg
#   ./build.sh --qt-root /c/Qt/6.11.1/msvc2022_64 \
#       --build-dir build-qt611 --install-prefix ../player-plugin-qt611
#
# Kiểm tra quan trọng nhất: Qt SDK dùng để build phải TRÙNG version với Qt mà
# PySide6 mang theo. Lệch version thì plugin vẫn build được nhưng sẽ crash hoặc
# không nạp được lúc chạy, với thông báo không chỉ ra nguyên nhân.

set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
BUILD="$ROOT/build"
# App dùng SDK độc lập nằm cùng cấp với source repository:
#   lib_3rdparty/player-sample
#   lib_3rdparty/player-plugin
INSTALL_PREFIX="$ROOT/../player-plugin"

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
        --build-dir)    BUILD="${2:?--build-dir cần đường dẫn}"; shift ;;
        --install-prefix) INSTALL_PREFIX="${2:?--install-prefix cần đường dẫn}"; shift ;;
        -h|--help)      usage ;;
        *)              fail "tham số lạ: $1  (dùng --help)" ;;
    esac
    shift
done

FFMPEG_ROOT="$(to_win "$FFMPEG_ROOT")"
case "$BUILD" in
    /*|?:/*) ;;
    *) BUILD="$ROOT/$BUILD" ;;
esac
case "$INSTALL_PREFIX" in
    /*|?:/*) ;;
    *) INSTALL_PREFIX="$ROOT/$INSTALL_PREFIX" ;;
esac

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

    pyside_qt="$(python -c 'from PySide6.QtCore import qVersion; print(qVersion())' 2>/dev/null || true)"

    if [ -z "$QT_ROOT" ]; then
        # Ưu tiên kit khớp PySide6 vì artifact đó có thể chạy demo ngay. Nếu
        # không có thì chọn Qt mới nhất (hiện hỗ trợ cả Qt 6.11.1) để vẫn build
        # được SDK; bootstrap sẽ kiểm tra ABI lúc chạy.
        if [ -n "$pyside_qt" ] && \
           [ -d "/c/Qt/$pyside_qt/msvc2022_64/lib/cmake/Qt6" ]; then
            QT_ROOT="/c/Qt/$pyside_qt/msvc2022_64"
        fi
        for d in $(ls -1 /c/Qt 2>/dev/null | grep -E '^6\.[0-9]+\.[0-9]+$' | sort -Vr); do
            [ -n "$QT_ROOT" ] && break
            if [ -d "/c/Qt/$d/msvc2022_64/lib/cmake/Qt6" ]; then
                QT_ROOT="/c/Qt/$d/msvc2022_64"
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
    if [ -z "$pyside_qt" ]; then
        warn "Không hỏi được version Qt của PySide6. SDK vẫn được build nhưng chưa thể chạy demo."
    elif [ "$pyside_qt" != "$QT_VERSION" ]; then
        warn "Qt SDK ($QT_VERSION) khác Qt của PySide6 ($pyside_qt).

Build vẫn tiếp tục và package sẽ ghi qtVersion=$QT_VERSION. KHÔNG chạy app bằng
PySide6 $pyside_qt vì plugin dùng Qt private ABI.

Để chạy package vừa build, cài đúng runtime:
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
        --prefix "$(to_win "$INSTALL_PREFIX")" || fail "cmake install thất bại"
fi

# ---------------------------------------------------------------------------
# Test
# ---------------------------------------------------------------------------

if [ "$RUN_TESTS" -eq 1 ]; then
    step "Chạy test"
    # Các test link động với player.dll và FFmpeg. Đưa đúng output/config và
    # FFmpeg bin vào PATH để chạy được cả từ Git Bash sạch, không phụ thuộc PATH
    # của máy phát triển.
    build_runtime_unix="$(cygpath -u "$(to_win "$BUILD")/$CONFIG" 2>/dev/null || printf '%s/%s' "$BUILD" "$CONFIG")"
    ffmpeg_bin_unix="$(cygpath -u "$FFMPEG_ROOT/bin" 2>/dev/null || printf '%s/bin' "$ffmpeg_unix")"
    if [ "$NO_PLUGIN" -eq 0 ]; then
        # Package QML chứa cả các dependency gián tiếp của FFmpeg (OpenSSL,
        # libxml2, zlib...). Đặt nó trước FFmpeg bin để tránh lấy nhầm DLL khác
        # version từ PATH hệ thống.
        plugin_runtime_unix="$(cygpath -u "$(to_win "$INSTALL_PREFIX")/qml/Player" 2>/dev/null || printf '%s/qml/Player' "$INSTALL_PREFIX")"
        export PATH="$build_runtime_unix:$plugin_runtime_unix:$ffmpeg_bin_unix:$PATH"
    else
        export PATH="$build_runtime_unix:$ffmpeg_bin_unix:$PATH"
    fi
    ctest --test-dir "$(to_win "$BUILD")" -C "$CONFIG" --output-on-failure ||
        fail "có test thất bại"
fi

# ---------------------------------------------------------------------------
# Tổng kết
# ---------------------------------------------------------------------------

echo
step "Xong"
note "core:        $(to_win "$BUILD")/$CONFIG/player.dll"
note "probe_frame: $(to_win "$BUILD")/$CONFIG/probe_frame.exe"

if [ "$NO_PLUGIN" -eq 0 ]; then
    note "plugin SDK:  $(to_win "$INSTALL_PREFIX")/qml/Player/playerqml.dll"

    # player.dll và FFmpeg được CMake chép sang cạnh plugin — thiếu thì lúc chạy
    # Qt chỉ báo "module could not be found" mà không nói thiếu cái gì.
    for f in playerqml.dll qmldir player.dll avcodec-61.dll; do
        [ -f "$INSTALL_PREFIX/qml/Player/$f" ] || warn "thiếu $f trong plugin SDK"
    done
fi

echo
[ "$RUN_TESTS" -eq 1 ] || note "Chạy test:  ctest --test-dir build -C $CONFIG --output-on-failure"
if [ "$NO_PLUGIN" -eq 0 ]; then
    note "Chạy app:   python app/main.py"
    note "Chẩn đoán:  python app/harness.py   (sửa URLS ở đầu file)"
fi
