#include "describe_info.h"
#include "cJSON.h"

#include <stdlib.h>
#include <string.h>

/* Pure-C strict base64 decoder. Returns malloc'd buffer (caller frees) and sets
 * *out_len. Returns NULL on malformed input or empty result. */
static uint8_t *base64_decode(const char *s, int *out_len) {
  static int8_t tbl[256];
  static int inited = 0;
  if (!inited) {
    memset(tbl, -1, sizeof(tbl));
    const char *alpha =
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    for (int i = 0; i < 64; ++i) tbl[(unsigned char)alpha[i]] = (int8_t)i;
    inited = 1;
  }
  size_t n = strlen(s);
  uint8_t *out = (uint8_t *)malloc(n * 3 / 4 + 4);
  if (!out) return NULL;
  int val = 0, bits = 0, len = 0;
  for (size_t i = 0; i < n; ++i) {
    char c = s[i];
    if (c == '=' || c == '\n' || c == '\r' || c == ' ' || c == '\t') continue;
    int v = tbl[(unsigned char)c];
    if (v < 0) { free(out); return NULL; }
    val = (val << 6) | v;
    bits += 6;
    if (bits >= 8) {
      bits -= 8;
      out[len++] = (uint8_t)((val >> bits) & 0xFF);
    }
  }
  if (len == 0) { free(out); return NULL; }
  *out_len = len;
  return out;
}

static int media_type_from_string(const char *s) {
  if (s && strcmp(s, "video") == 0) return DESC_MEDIA_VIDEO;
  if (s && strcmp(s, "audio") == 0) return DESC_MEDIA_AUDIO;
  return DESC_MEDIA_OTHER;
}

static int jint(const cJSON *o, const char *key, int def) {
  const cJSON *it = cJSON_GetObjectItemCaseSensitive(o, key);
  return cJSON_IsNumber(it) ? (int)it->valuedouble : def;
}

static int64_t jint64(const cJSON *o, const char *key, int64_t def) {
  const cJSON *it = cJSON_GetObjectItemCaseSensitive(o, key);
  return cJSON_IsNumber(it) ? (int64_t)it->valuedouble : def;
}

static double jdouble(const cJSON *o, const char *key, double def) {
  const cJSON *it = cJSON_GetObjectItemCaseSensitive(o, key);
  return cJSON_IsNumber(it) ? it->valuedouble : def;
}

static const char *jstr(const cJSON *o, const char *key) {
  const cJSON *it = cJSON_GetObjectItemCaseSensitive(o, key);
  return cJSON_IsString(it) ? it->valuestring : NULL;
}

DescribeInfo *describe_info_parse(const char *json) {
  if (!json) return NULL;
  cJSON *root = cJSON_Parse(json);
  if (!root) return NULL;

  cJSON *arr = cJSON_GetObjectItemCaseSensitive(root, "streams");
  if (!cJSON_IsArray(arr)) { cJSON_Delete(root); return NULL; }

  int count = cJSON_GetArraySize(arr);
  DescribeInfo *info = (DescribeInfo *)calloc(1, sizeof(DescribeInfo));
  if (!info) { cJSON_Delete(root); return NULL; }
  info->count = count;
  if (count == 0) { cJSON_Delete(root); return info; }

  info->streams = (DescribeStreamInfo *)calloc(count, sizeof(DescribeStreamInfo));
  if (!info->streams) { free(info); cJSON_Delete(root); return NULL; }

  for (int i = 0; i < count; ++i) {
    cJSON *s = cJSON_GetArrayItem(arr, i);
    DescribeStreamInfo *out = &info->streams[i];

    out->index = jint(s, "index", i);
    out->media_type = media_type_from_string(jstr(s, "type"));
    out->codec_id = jint(s, "codecId", 0);
    out->profile = jint(s, "profile", -99);
    out->level = jint(s, "level", -99);
    out->bit_rate = jint64(s, "bit_rate", 0);

    cJSON *tb = cJSON_GetObjectItemCaseSensitive(s, "timebase");
    if (cJSON_IsObject(tb)) {
      out->tb_num = jint(tb, "num", 0);
      out->tb_den = jint(tb, "den", 0);
    }
    cJSON *fr = cJSON_GetObjectItemCaseSensitive(s, "frame_rate");
    if (cJSON_IsObject(fr)) {
      out->fr_num = jint(fr, "num", 0);
      out->fr_den = jint(fr, "den", 0);
    }
    out->fps = jdouble(s, "fps", 0.0);

    out->width = jint(s, "width", 0);
    out->height = jint(s, "height", 0);
    out->pix_fmt = jint(s, "pix_fmt_id", -1);

    out->sample_rate = jint(s, "sample_rate", 0);
    out->channels = jint(s, "channels", 0);
    out->channel_layout = (uint64_t)jint64(s, "channel_layout", 0);
    out->sample_fmt = jint(s, "sample_fmt_id", -1);
    out->frame_size = jint(s, "frame_size", 0);

    const char *b64 = jstr(s, "extradata");
    if (b64 && b64[0]) {
      int len = 0;
      uint8_t *bytes = base64_decode(b64, &len);
      if (bytes) { out->extradata = bytes; out->extradata_size = len; }
    }
  }

  cJSON_Delete(root);
  return info;
}

void describe_info_free(DescribeInfo *info) {
  if (!info) return;
  if (info->streams) {
    for (int i = 0; i < info->count; ++i)
      free(info->streams[i].extradata);
    free(info->streams);
  }
  free(info);
}

double describe_stream_rate(const DescribeStreamInfo *s) {
  if (!s) return 0.0;
  if (s->fr_num > 0 && s->fr_den > 0) {
    const double fr = (double)s->fr_num / (double)s->fr_den;
    if (fr > 0.0 && fr <= 240.0) return fr;
  }
  if (s->fps > 0.0 && s->fps <= 240.0) return s->fps;
  return 0.0;
}
