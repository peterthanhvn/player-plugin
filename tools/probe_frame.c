/*
 * probe_frame — mở một URL, chờ frame đầu tiên, ghi ra file PPM.
 *
 * Dùng để chứng minh core đúng mà không cần Qt: nếu ảnh PPM đúng màu và đúng
 * tỉ lệ thì lỗi hiển thị về sau nằm ở tầng shader, không phải ở core.
 *
 * Usage: probe_frame <url> <out.ppm> [timeout_ms]
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <libavutil/imgutils.h>
#include <libavutil/time.h>
#include <libswscale/swscale.h>

#include "player.h"

static enum AVPixelFormat to_av_fmt(PlayerPixFmt fmt, PlayerColorRange range) {
  if (fmt == PLAYER_PIX_BGRA)
    return AV_PIX_FMT_BGRA;
  if (fmt == PLAYER_PIX_NV12)
    return AV_PIX_FMT_NV12;
  return range == PLAYER_RANGE_FULL ? AV_PIX_FMT_YUVJ420P : AV_PIX_FMT_YUV420P;
}

static int write_ppm(const char *path, const uint8_t *rgb, int w, int h, int stride) {
  FILE *f = fopen(path, "wb");
  if (!f) {
    fprintf(stderr, "cannot open %s for writing\n", path);
    return -1;
  }
  fprintf(f, "P6\n%d %d\n255\n", w, h);
  for (int y = 0; y < h; y++)
    fwrite(rgb + (size_t)y * stride, 1, (size_t)w * 3, f);
  fclose(f);
  return 0;
}

int main(int argc, char **argv) {
  if (argc < 3) {
    fprintf(stderr, "usage: probe_frame <url> <out.ppm> [timeout_ms]\n");
    return 2;
  }
  const char *url        = argv[1];
  const char *out_path   = argv[2];
  int         timeout_ms = argc > 3 ? atoi(argv[3]) : 10000;

  Player *p = player_create();
  if (!p) {
    fprintf(stderr, "player_create failed\n");
    return 1;
  }

  char errbuf[256];

  if (player_open(p, url, 0.0, PLAYER_SOURCE_AUTO, URL_SOURCE_AUTO) < 0) {
    player_get_error(p, errbuf, sizeof(errbuf));
    fprintf(stderr, "open failed: %s\n", errbuf);
    player_destroy(p);
    return 1;
  }

  /* Chờ frame đầu tiên. */
  PlayerFrame *frame    = NULL;
  int64_t      deadline = av_gettime_relative() + (int64_t)timeout_ms * 1000;
  while (av_gettime_relative() < deadline) {
    if (player_acquire_frame(p, 0, &frame))
      break;
    PlayerState st = player_get_state(p);
    if (st == PLAYER_STATE_ERROR || st == PLAYER_STATE_EOF) {
      player_get_error(p, errbuf, sizeof(errbuf));
      fprintf(stderr, "stream stopped before first frame: state=%d %s\n", st,
              errbuf);
      player_destroy(p);
      return 1;
    }
    av_usleep(10000);
  }

  if (!frame) {
    fprintf(stderr, "timed out after %d ms waiting for a frame\n", timeout_ms);
    player_destroy(p);
    return 1;
  }

  PlayerFrameInfo info;
  player_frame_info(frame, &info);
  printf("frame: %dx%d fmt=%d range=%d seq=%llu linesize=[%d,%d,%d]\n",
         info.width, info.height, info.format, info.range,
         (unsigned long long)info.seq, info.linesize[0], info.linesize[1],
         info.linesize[2]);

  /* YUV -> RGB24 để ghi PPM. Đây là việc của tool, không phải của core. */
  struct SwsContext *sws =
      sws_getContext(info.width, info.height, to_av_fmt(info.format, info.range),
                     info.width, info.height, AV_PIX_FMT_RGB24, SWS_BILINEAR,
                     NULL, NULL, NULL);
  if (!sws) {
    fprintf(stderr, "sws_getContext failed\n");
    player_frame_release(frame);
    player_destroy(p);
    return 1;
  }

  int      rgb_stride = info.width * 3;
  uint8_t *rgb        = malloc((size_t)rgb_stride * info.height);
  if (!rgb) {
    fprintf(stderr, "out of memory\n");
    sws_freeContext(sws);
    player_frame_release(frame);
    player_destroy(p);
    return 1;
  }

  const uint8_t *src[4]    = {info.plane[0], info.plane[1], info.plane[2], NULL};
  int            src_ls[4] = {info.linesize[0], info.linesize[1], info.linesize[2], 0};
  uint8_t       *dst[4]    = {rgb, NULL, NULL, NULL};
  int            dst_ls[4] = {rgb_stride, 0, 0, 0};

  sws_scale(sws, src, src_ls, 0, info.height, dst, dst_ls);

  int rc = write_ppm(out_path, rgb, info.width, info.height, rgb_stride);
  if (rc == 0)
    printf("wrote %s\n", out_path);

  free(rgb);
  sws_freeContext(sws);

  /* Cố ý destroy player TRƯỚC khi release frame: kiểm chứng quy tắc
   * "PlayerFrame sống độc lập với Player" trên đường chạy thật. */
  player_destroy(p);
  player_frame_release(frame);

  return rc == 0 ? 0 : 1;
}
