#!/usr/bin/env bash
# Build FFmpeg minimal cho player (Linux/gcc)
# Bản Linux tương đương build_ffmpeg_linux.sh gốc (vốn thật ra là script MSYS2/
# MinGW64 mang tên nhầm): thay D3D11VA/DXVA2 bằng VAAPI/VDPAU, bỏ toàn bộ lib
# Windows (bcrypt/winmm/ole32/shell32/ws2_32/crypt32/d3d11/dxgi/uuid), bỏ logic
# tự restart vào MSYS2.
# Vị trí: <player-plugin root>/scripts/build_ffmpeg_linux.sh
# Source: <player-plugin root>/3rdparty/FFmpeg
# Output: <player-plugin root>/3rdparty/FFmpeg/install

set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT="$(cd "$SCRIPT_DIR/.." && pwd)"
FFMPEG_DIR="$ROOT/3rdparty/FFmpeg"
INSTALL_DIR="$FFMPEG_DIR/install"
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

  --disable-autodetect

  --disable-cuda
  --disable-nvenc
  --disable-cuvid

  --enable-hwaccels
  --enable-vaapi
  --enable-vdpau

  --enable-avcodec
  --enable-avformat
  --enable-avdevice
  --enable-swscale
  --enable-swresample
  --enable-avfilter
  --enable-runtime-cpudetect

  --enable-openssl

  --enable-decoder=h264,hevc,aac,mp3,mpeg4,pcm_alaw,pcm_mulaw
  --enable-parser=h264,hevc,aac,ac3,mpeg4video
  --enable-demuxer=mov,matroska,mp3,aac,h264,hevc,flv,mp4,rtsp,dash,hls,mpegts,avi,wav,pcm_alaw,pcm_mulaw
  --enable-protocol=file,rtsp,rtp,tcp,udp,http,https,tls,concat,data,crypto

  --enable-libxml2
)

echo "Configuring FFmpeg..."
./configure "${CONFIGURE_FLAGS[@]}"

echo "Building FFmpeg (jobs=$JOBS)..."
make -j"$JOBS"

echo "Installing to $INSTALL_DIR..."
make install

echo "FFmpeg build done: $INSTALL_DIR"
