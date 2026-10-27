#ifndef DESCRIBE_INFO_H
#define DESCRIBE_INFO_H

#include <stdint.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
  DESC_MEDIA_VIDEO = 0,
  DESC_MEDIA_AUDIO = 1,
  DESC_MEDIA_OTHER = 99
} DescMediaType;

typedef enum { DESC_BSF_ANNEXB = 0, DESC_BSF_AVCC = 1 } DescBitstreamFormat;

typedef struct DescribeStreamInfo {
  int index;
  int media_type;  /* DescMediaType */
  int codec_id;    /* maps to AVCodecID */
  int profile;
  int level;
  int64_t bit_rate;

  int tb_num;
  int tb_den;
  int fr_num;
  int fr_den;
  double fps;

  int width;
  int height;
  int pix_fmt;     /* AVPixelFormat enum value, -1 if unknown */

  int sample_rate;
  int channels;
  uint64_t channel_layout;
  int sample_fmt;  /* -1 if unknown */
  int frame_size;

  uint8_t *extradata;
  int extradata_size;
} DescribeStreamInfo;

typedef struct DescribeInfo {
  DescribeStreamInfo *streams;
  int count;
} DescribeInfo;

DescribeInfo *describe_info_parse(const char *json);
void describe_info_free(DescribeInfo *info);
/* Declared rate of a stream: frame_rate num/den, else fps; each only when
 * in (0, 240]. 0 when neither is declared (or both are out of range). */
double describe_stream_rate(const DescribeStreamInfo *s);

#ifdef __cplusplus
}
#endif

#endif /* DESCRIBE_INFO_H */
