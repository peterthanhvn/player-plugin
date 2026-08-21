#!/usr/bin/env bash
# Build FFmpeg minimal cho player (MSYS2/MinGW64)
# Vị trí: <project root>/build_ffmpeg.sh
# Source: <project root>/3rdparty/FFmpeg
# Output: <project root>/3rdparty/FFmpeg/install

set -euo pipefail

# Tự định vị thư mục ffmpeg từ vị trí script → chạy được từ bất kỳ $PWD nào
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
FFMPEG_DIR="$SCRIPT_DIR/3rdparty/FFmpeg"
INSTALL_DIR="$FFMPEG_DIR/install"

# Git Bash và MSYS2 đều có prompt MINGW64 nhưng dùng hai MSYS runtime khác
# nhau. Không được trộn sed/mktemp của Git với GCC/make của MSYS2: đường dẫn
# /tmp sẽ bị diễn giải bởi hai runtime và FFmpeg configure thất bại. Nếu script
# được gọi từ Git Bash, khởi động lại TOÀN BỘ script trong MSYS2 MinGW64.
RUNTIME_ROOT="$(cygpath -m / 2>/dev/null || true)"
case "$RUNTIME_ROOT" in
  ?:/msys64/|?:/msys64) ;;
  *)
    for MSYS2_ROOT in /c/msys64 /d/msys64; do
      if [ -x "$MSYS2_ROOT/usr/bin/bash.exe" ] &&
         [ -x "$MSYS2_ROOT/mingw64/bin/gcc.exe" ]; then
        echo "Restarting in MSYS2 MinGW64: $MSYS2_ROOT"
        export MSYSTEM=MINGW64
        export CHERE_INVOKING=1
        exec "$MSYS2_ROOT/usr/bin/bash.exe" -l "$SCRIPT_DIR/build_ffmpeg.sh" "$@"
      fi
    done
    ;;
esac

for tool in gcc make pkg-config dlltool; do
  if ! command -v "$tool" >/dev/null 2>&1; then
    echo "Required MSYS2 tool not found: $tool" >&2
    echo "Run from MSYS2 MinGW x64, or install the mingw-w64-x86_64 toolchain." >&2
    exit 1
  fi
done

JOBS="${JOBS:-$(nproc)}"

if [ ! -x "$FFMPEG_DIR/configure" ]; then
  echo "FFmpeg source not found at: $FFMPEG_DIR" >&2
  echo "Run: git submodule update --init --recursive" >&2
  exit 1
fi

cd "$FFMPEG_DIR"

echo "Cleaning old build..."
make distclean 2>/dev/null || true
rm -rf "$INSTALL_DIR"

CONFIGURE_FLAGS=(
  --prefix="$INSTALL_DIR"
  --disable-static
  --enable-shared
  --disable-programs
  --disable-doc
  --disable-debug

  # Tắt autodetect để tránh kéo theo deps không cần thiết
  --disable-autodetect

  # Tắt hwaccel nặng
  --disable-vaapi
  --disable-vdpau
  --disable-cuda
  --disable-nvenc
  --disable-cuvid

  # Bật D3D11VA / DXVA2 (GPU decode Windows)
  --enable-hwaccels
  --enable-d3d11va
  --enable-dxva2

  # Các lib cần thiết
  --enable-avcodec
  --enable-avformat
  --enable-avdevice
  --enable-swscale
  --enable-swresample
  --enable-avfilter
  --enable-runtime-cpudetect

  # HTTPS / TLS
  --enable-openssl

  # Decoder / parser / demuxer phổ biến cho camera RTSP/RTMP
  --enable-decoder=h264,hevc,aac,mp3,mpeg4,pcm_alaw,pcm_mulaw
  --enable-parser=h264,hevc,aac,ac3,mpeg4video
  --enable-demuxer=mov,matroska,mp3,aac,h264,hevc,flv,mp4,rtsp,dash,hls,mpegts,avi,wav,pcm_alaw,pcm_mulaw
  --enable-protocol=file,rtsp,rtp,tcp,udp,http,https,tls,concat,data,crypto

  # libxml2 cho DASH/MPD
  --enable-libxml2
  --extra-cflags="-I/mingw64/include -I/mingw64/include/libxml2"
  --extra-ldflags="-L/mingw64/lib -lssl -lcrypto -lbcrypt -lwinmm -lole32 -lshell32 -lws2_32 -lcrypt32 -lxml2 -ld3d11 -ldxgi -luuid"
)

echo "Configuring FFmpeg..."
./configure "${CONFIGURE_FLAGS[@]}"

echo "Building FFmpeg (jobs=$JOBS)..."
make -j"$JOBS"

echo "Installing to $INSTALL_DIR..."
make install

echo "FFmpeg build done: $INSTALL_DIR"
