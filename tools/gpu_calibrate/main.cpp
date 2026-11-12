/*
 * gpu_calibrate -- measures, per hardware GPU adapter, the decode capacity
 * (HEVC, H.264; MPix/s) and the render capacity (MPix/s of 4K NV12 source
 * downscaled to a 480x270 tile) that the open-time GPU allocator uses, then
 * writes gpu_capacity.json next to the plugin and prints built-in table rows.
 *
 * Decode: N = 1, 2, 4, 8 ... parallel sessions decode the clip in a loop,
 * unpaced, on the adapter's pooled D3D11VA device (the device the plugin
 * decodes on), for --seconds each; total MPix/s = sum(frames x w x h) /
 * elapsed. The ramp stops when a step gains < 5 %; capacity = peak.
 * Render: the path the plugin presents with on that adapter (Nv12Shader on
 * Intel, VideoProcessorBlt elsewhere), offscreen, GPU-timed with event queries.
 *
 * Exit codes: 0 ok; 1 failure (bad arguments, no adapter, measurement or
 * write failure); 2 a clip is missing/unsuitable or an entry was refused;
 * 3 free RAM < 4 GiB.
 */
#define NOMINMAX
#include <windows.h>
#include <shellapi.h>
#include <d3d11_1.h>
#include <dxgi1_2.h>

#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <exception>
#include <ctime>
#include <memory>
#include <string>
#include <thread>
#include <vector>

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/hwcontext.h>
#include <libavutil/pixdesc.h>

#include "gpu_capacity.h"
#include "gpu_device_pool.h"
#include "gpu_probe.h"
}

#include "render/nv12shader.h"

#include "install.h"
#include "report.h"
#include "video_budget.h"

#ifndef GPU_CALIBRATE_VERSION
#define GPU_CALIBRATE_VERSION "unknown"
#endif

namespace {

using Clock = std::chrono::steady_clock;

constexpr double kMinFreeRamMiB = 4096.0;
constexpr double kGainStop = 1.05;   /* a step must add >= 5 % */
constexpr int kTileW = 480, kTileH = 270;
constexpr int kSrcW = 3840, kSrcH = 2160;

struct Options {
  std::string hevc, h264, out;
  double seconds = 4.0;
  int maxSessions = 32;
  bool hevcOnly = false;
  bool noRender = false, keepTableRender = false;
  bool report = false;
  std::string installDir;
  bool noVideoBudget = false, videoBudgetOnly = false;
  int videoBudgetMax = 96;
};

/* Prints like printf; when `lines` is set, also keeps each non-empty line of
 * the output (for the --report file). */
void vsay(std::vector<std::string> *lines, const char *fmt, va_list ap) {
  va_list cp;
  va_copy(cp, ap);
  std::vprintf(fmt, ap);
  if (lines) {
    va_list sz;
    va_copy(sz, cp);
    const int n = std::vsnprintf(nullptr, 0, fmt, sz);
    va_end(sz);
    if (n > 0) {
      std::string text(size_t(n) + 1, '\0');
      std::vsnprintf(&text[0], text.size(), fmt, cp);
      text.resize(size_t(n));
      size_t b = 0;
      while (b <= text.size()) {
        size_t e = text.find('\n', b);
        if (e == std::string::npos)
          e = text.size();
        if (e > b)
          lines->push_back(text.substr(b, e - b));
        b = e + 1;
      }
    }
  }
  va_end(cp);
}

void say(gcr::AdapterReport *a, const char *fmt, ...) {
  va_list ap;
  va_start(ap, fmt);
  vsay(a ? &a->lines : nullptr, fmt, ap);
  va_end(ap);
}

void sayLines(std::vector<std::string> *lines, const char *fmt, ...) {
  va_list ap;
  va_start(ap, fmt);
  vsay(lines, fmt, ap);
  va_end(ap);
}

std::string errText(int err) {
  char b[AV_ERROR_MAX_STRING_SIZE] = {};
  av_strerror(err, b, sizeof b);
  return b;
}

std::wstring widen(const std::string &u) {
  if (u.empty())
    return std::wstring();
  int n = MultiByteToWideChar(CP_UTF8, 0, u.data(), (int)u.size(), nullptr, 0);
  if (n <= 0)  // invalid UTF-8: empty path, so the caller's open fails loudly
    return std::wstring();
  std::wstring w((size_t)n, L'\0');
  MultiByteToWideChar(CP_UTF8, 0, u.data(), (int)u.size(), &w[0], n);
  return w;
}

std::string narrow(const wchar_t *w) {
  int n = w && *w ? WideCharToMultiByte(CP_UTF8, 0, w, -1, nullptr, 0, nullptr, nullptr) : 0;
  if (n <= 1)
    return std::string();
  std::string s((size_t)n, '\0');
  WideCharToMultiByte(CP_UTF8, 0, w, -1, &s[0], n, nullptr, nullptr);
  s.resize((size_t)n - 1);
  return s;
}

bool fileExists(const std::string &p) {
  DWORD a = GetFileAttributesW(widen(p).c_str());
  return a != INVALID_FILE_ATTRIBUTES && !(a & FILE_ATTRIBUTE_DIRECTORY);
}

std::string exeDir() {
  wchar_t p[32768] = {};
  DWORD n = GetModuleFileNameW(nullptr, p, 32768);
  int m = n ? WideCharToMultiByte(CP_UTF8, 0, p, (int)n, nullptr, 0, nullptr, nullptr) : 0;
  std::string s((size_t)m, '\0');
  if (m)
    WideCharToMultiByte(CP_UTF8, 0, p, (int)n, &s[0], m, nullptr, nullptr);
  size_t k = s.find_last_of("\\/");
  return k == std::string::npos ? std::string(".") : s.substr(0, k);
}

/* ---- clips ---------------------------------------------------------------- */
struct ClipInfo {
  enum AVCodecID codec = AV_CODEC_ID_NONE;
  int profile = AV_PROFILE_UNKNOWN, width = 0, height = 0, bitDepth = 0;
  bool yuv420 = false;
  double fps = 0;
};

/* First existing candidate under a clips/ folder next to the tool (or the
 * source tree's), or "": no machine-specific fallback in the shipped binary. */
std::string findClip(const char *file) {
  std::vector<std::string> c = {exeDir() + "\\clips\\" + file,
                                exeDir() + "\\gpu_calibrate\\clips\\" + file};
#ifdef GPU_CALIBRATE_SOURCE_DIR
  c.push_back(std::string(GPU_CALIBRATE_SOURCE_DIR) + "/clips/" + file);
#endif
  for (auto &p : c)
    if (fileExists(p))
      return p;
  return {};
}

bool probeClip(const std::string &path, ClipInfo &ci, std::string &why) {
  AVFormatContext *fmt = nullptr;
  int r = avformat_open_input(&fmt, path.c_str(), nullptr, nullptr);
  if (r < 0) {
    why = "cannot open (" + errText(r) + ")";
    return false;
  }
  bool ok = false;
  if ((r = avformat_find_stream_info(fmt, nullptr)) < 0) {
    why = "no stream info (" + errText(r) + ")";
  } else {
    int vs = av_find_best_stream(fmt, AVMEDIA_TYPE_VIDEO, -1, -1, nullptr, 0);
    if (vs < 0) {
      why = "no video stream";
    } else {
      const AVCodecParameters *par = fmt->streams[vs]->codecpar;
      const AVPixFmtDescriptor *d = av_pix_fmt_desc_get((enum AVPixelFormat)par->format);
      ci.codec = par->codec_id;
      ci.profile = par->profile;
      ci.width = par->width;
      ci.height = par->height;
      ci.bitDepth = d ? d->comp[0].depth : 0;
      ci.yuv420 = d && d->nb_components == 3 && d->log2_chroma_w == 1 && d->log2_chroma_h == 1;
      AVRational fr = av_guess_frame_rate(fmt, fmt->streams[vs], nullptr);
      ci.fps = fr.den ? av_q2d(fr) : 0;
      ok = true;
    }
  }
  avformat_close_input(&fmt);
  return ok;
}

/* "" when usable; otherwise why not. */
std::string clipProblem(const ClipInfo &ci, enum AVCodecID want) {
  if (ci.codec != want)
    return std::string("codec is ") + avcodec_get_name(ci.codec) + ", need " +
           avcodec_get_name(want);
  if (ci.bitDepth != 8 || !ci.yuv420)
    return "need 8-bit 4:2:0 (the capacity model is for 8-bit 4:2:0)";
  if (ci.width <= 0 || ci.height <= 0)
    return "unknown picture size";
  return {};
}

/* ---- decode sessions -------------------------------------------------------- */
enum AVPixelFormat pickD3D11(AVCodecContext *, const enum AVPixelFormat *f) {
  for (; *f != AV_PIX_FMT_NONE; ++f)
    if (*f == AV_PIX_FMT_D3D11)
      return *f;
  return AV_PIX_FMT_NONE; /* no software fallback: it would not measure the GPU */
}

struct Control {
  std::atomic<int> phase{0}; /* 0 warm-up, 1 measure, 2 stop */
  std::atomic<int> ready{0}, failed{0};
};

struct Session {
  std::string path;
  AVBufferRef *device = nullptr; /* reference owned by the session */
  AVFormatContext *fmt = nullptr;
  AVCodecContext *cc = nullptr;
  AVPacket *pkt = nullptr;
  AVFrame *frame = nullptr;
  int vs = -1;
  bool draining = false;
  long long frames = 0;
  double pixels = 0;
  std::string error;

  ~Session() {
    av_frame_free(&frame);
    av_packet_free(&pkt);
    avcodec_free_context(&cc);
    avformat_close_input(&fmt);
    av_buffer_unref(&device);
  }

  bool open() {
    int r = avformat_open_input(&fmt, path.c_str(), nullptr, nullptr);
    if (r < 0 || (r = avformat_find_stream_info(fmt, nullptr)) < 0)
      return fail("open", r);
    vs = av_find_best_stream(fmt, AVMEDIA_TYPE_VIDEO, -1, -1, nullptr, 0);
    if (vs < 0)
      return fail("no video stream", vs);
    const AVCodec *dec = avcodec_find_decoder(fmt->streams[vs]->codecpar->codec_id);
    if (!dec || !(cc = avcodec_alloc_context3(dec)))
      return fail("no decoder", AVERROR_DECODER_NOT_FOUND);
    if ((r = avcodec_parameters_to_context(cc, fmt->streams[vs]->codecpar)) < 0)
      return fail("codec parameters", r);
    cc->hw_device_ctx = av_buffer_ref(device);
    cc->get_format = pickD3D11;
    cc->thread_count = 1; /* DXVA decodes on the GPU; CPU threads add surfaces only */
    if (!cc->hw_device_ctx || (r = avcodec_open2(cc, dec, nullptr)) < 0)
      return fail("avcodec_open2", r);
    pkt = av_packet_alloc();
    frame = av_frame_alloc();
    if (!pkt || !frame)
      return fail("alloc", AVERROR(ENOMEM));
    return true;
  }

  bool fail(const char *what, int r) {
    error = std::string(what) + ": " + errText(r);
    return false;
  }

  /* One decoded frame, looping the clip at EOF. 0 ok, <0 error. */
  int next() {
    for (;;) {
      av_frame_unref(frame);
      int r = avcodec_receive_frame(cc, frame);
      if (r == 0) {
        if (frame->format != AV_PIX_FMT_D3D11)
          return fail("software frame (hardware decode not active)", AVERROR(ENOSYS)), -1;
        return 0;
      }
      if (r == AVERROR_EOF) {
        avcodec_flush_buffers(cc);
        int64_t ts = fmt->start_time == AV_NOPTS_VALUE ? 0 : fmt->start_time;
        if ((r = av_seek_frame(fmt, -1, ts, AVSEEK_FLAG_BACKWARD)) < 0)
          return fail("seek", r), r;
        draining = false;
        continue;
      }
      if (r != AVERROR(EAGAIN))
        return fail("decode", r), r;
      if (draining)
        return fail("decode", r), r; /* EAGAIN while draining: should not happen */
      r = av_read_frame(fmt, pkt);
      if (r == AVERROR_EOF) {
        draining = true;
        avcodec_send_packet(cc, nullptr);
        continue;
      }
      if (r < 0)
        return fail("read", r), r;
      if (pkt->stream_index == vs) {
        r = avcodec_send_packet(cc, pkt);
        av_packet_unref(pkt);
        if (r < 0 && r != AVERROR(EAGAIN) && r != AVERROR_INVALIDDATA)
          return fail("send_packet", r), r;
      } else {
        av_packet_unref(pkt);
      }
    }
  }

  void run(Control &c) {
    if (!open() || next() < 0) {
      c.failed.fetch_add(1);
      return;
    }
    c.ready.fetch_add(1);
    for (;;) {
      int phase = c.phase.load();
      if (phase == 2)
        return;
      if (next() < 0) {
        c.failed.fetch_add(1);
        return;
      }
      if (c.phase.load() == 1) {
        ++frames;
        pixels += double(frame->width) * frame->height;
      }
    }
  }
};

struct StepResult {
  bool ok = false;
  double mpix = 0;
  std::string error;
};

StepResult decodeStep(AVBufferRef *device, const std::string &clip, int n, double seconds) {
  StepResult res;
  Control ctl;
  std::vector<std::unique_ptr<Session>> s;
  std::vector<std::thread> th;
  for (int i = 0; i < n; ++i) {
    s.emplace_back(new Session());
    s.back()->path = clip;
    s.back()->device = av_buffer_ref(device);
  }
  for (int i = 0; i < n; ++i)
    th.emplace_back([&, i] { s[size_t(i)]->run(ctl); });
  const auto deadline = Clock::now() + std::chrono::seconds(30);
  while (ctl.ready.load() + ctl.failed.load() < n && Clock::now() < deadline)
    Sleep(10);
  double elapsed = 0;
  if (ctl.failed.load() == 0 && ctl.ready.load() == n) {
    Sleep(250); /* every session decoding: steady state before the window */
    const auto t0 = Clock::now();
    ctl.phase = 1;
    Sleep(DWORD(seconds * 1000));
    ctl.phase = 2;
    elapsed = std::chrono::duration<double>(Clock::now() - t0).count();
  }
  ctl.phase = 2;
  for (auto &t : th)
    t.join();
  double pixels = 0;
  for (auto &x : s) {
    if (!x->error.empty() && res.error.empty())
      res.error = x->error;
    pixels += x->pixels;
  }
  if (res.error.empty() && ctl.ready.load() < n)
    res.error = "sessions did not start within 30 s";
  res.ok = res.error.empty() && elapsed > 0;
  if (res.ok)
    res.mpix = pixels / elapsed / 1e6;
  return res;
}

double freeRamMiB() {
  MEMORYSTATUSEX m = {};
  m.dwLength = sizeof m;
  return GlobalMemoryStatusEx(&m) ? double(m.ullAvailPhys) / (1024.0 * 1024.0) : 0;
}

/* Memory n sessions on one adapter need, by the allocator's memory rule: per
 * session 29 NV12 frames at the clip size (min 64 MiB), plus the 256 MiB
 * margin, plus 48 MiB for the first session on the adapter (its device). */
double sessionsMiB(const ClipInfo &ci, int n) {
  const double frames = 29.0 * ci.width * ci.height * 1.5 / (1024.0 * 1024.0);
  return n * std::max(frames, 64.0) + 256.0 + 48.0;
}

/* Peak MPix/s over the ramp, 0 when even N = 1 fails. */
double measureDecode(int adapter, const GpuAdapterInfo &info, const char *label,
                     const std::string &clip, const ClipInfo &ci, const Options &o,
                     std::string &why, gcr::AdapterReport *cur) {
  AVBufferRef *dev = nullptr;
  int r = gpu_device_pool_acquire(adapter, &dev);
  if (r < 0) {
    why = "pooled device: " + errText(r);
    return 0;
  }
  why.clear(); /* the caller reuses `why` across steps: never report a stale reason */
  double peak = 0, prev = 0;
  int peakN = 0;
  char reason[160];
  for (int n = 1; n <= o.maxSessions; n *= 2) {
    double avail = 0;
    const double need = sessionsMiB(ci, n);
    reason[0] = 0;
    if (gpu_probe_available_mib(adapter, &avail) && avail < need)
      std::snprintf(reason, sizeof reason, "GPU memory available %.0f MiB < %.0f MiB", avail,
                    need);
    else if (info.integrated && freeRamMiB() < need + 2048.0)
      std::snprintf(reason, sizeof reason, "free RAM %.0f MiB < %.0f MiB", freeRamMiB(),
                    need + 2048.0);
    if (reason[0]) {
      say(cur, "  %-5s N=%-3d skipped: %s\n", label, n, reason);
      if (peak <= 0)
        why = std::string("N=1 skipped: ") + reason;
      break;
    }
    StepResult s = decodeStep(dev, clip, n, o.seconds);
    if (!s.ok) {
      if (s.error.empty())
        s.error = "no frames measured";
      say(cur, "  %-5s N=%-3d failed: %s\n", label, n, s.error.c_str());
      if (peak <= 0)
        why = s.error;
      break;
    }
    say(cur, "  %-5s N=%-3d %8.0f MPix/s  (%.1f x %dx%d@%.0f streams)\n", label, n, s.mpix,
        s.mpix * 1e6 / (double(ci.width) * ci.height * (ci.fps > 0 ? ci.fps : 30)), ci.width,
        ci.height, ci.fps > 0 ? ci.fps : 30.0);
    std::fflush(stdout);
    if (s.mpix > peak) {
      peak = s.mpix;
      peakN = n;
    }
    if (prev > 0 && s.mpix < prev * kGainStop)
      break;
    prev = s.mpix;
  }
  av_buffer_unref(&dev);
  if (peak > 0)
    say(cur, "  %-5s capacity %.0f MPix/s (peak at N=%d)\n", label, peak, peakN);
  else if (why.empty())
    why = "no step measured";
  return peak;
}

/* ---- render ----------------------------------------------------------------- */
template <typename T> void rel(T *&p) {
  if (p) {
    p->Release();
    p = nullptr;
  }
}

struct RenderGpu {
  ID3D11Device *dev = nullptr;
  ID3D11DeviceContext *ctx = nullptr;
  ID3D11Texture2D *src = nullptr;
  static constexpr int kSlices = 4, kTargets = 8;
  ID3D11Texture2D *tgt[kTargets] = {};
  ID3D11RenderTargetView *rtv[kTargets] = {};
  ID3D11Query *query = nullptr;
  ~RenderGpu() {
    rel(query);
    for (int i = 0; i < kTargets; ++i) {
      rel(rtv[i]);
      rel(tgt[i]);
    }
    rel(src);
    rel(ctx);
    rel(dev);
  }
};

bool setupRender(int adapter, RenderGpu &g, bool &srcHasSrv, std::string &why) {
  IDXGIAdapter1 *a = nullptr;
  if (!gpu_probe_adapter_dxgi(adapter, reinterpret_cast<void **>(&a)) || !a) {
    why = "adapter not available";
    return false;
  }
  HRESULT hr = D3D11CreateDevice(a, D3D_DRIVER_TYPE_UNKNOWN, nullptr,
                                 D3D11_CREATE_DEVICE_VIDEO_SUPPORT, nullptr, 0,
                                 D3D11_SDK_VERSION, &g.dev, nullptr, &g.ctx);
  a->Release();
  if (FAILED(hr)) {
    char b[64];
    std::snprintf(b, sizeof b, "D3D11CreateDevice hr=0x%08lx", (unsigned long)hr);
    why = b;
    return false;
  }
  D3D11_TEXTURE2D_DESC td = {};
  td.Width = kSrcW;
  td.Height = kSrcH;
  td.MipLevels = 1;
  td.ArraySize = RenderGpu::kSlices; /* a decoder-pool-like array, slices rotated */
  td.Format = DXGI_FORMAT_NV12;
  td.SampleDesc.Count = 1;
  td.Usage = D3D11_USAGE_DEFAULT;
  td.BindFlags = D3D11_BIND_DECODER | D3D11_BIND_SHADER_RESOURCE;
  srcHasSrv = true;
  if (FAILED(g.dev->CreateTexture2D(&td, nullptr, &g.src))) {
    td.BindFlags = D3D11_BIND_DECODER; /* pool without SRV: video processor only */
    srcHasSrv = false;
    if (FAILED(hr = g.dev->CreateTexture2D(&td, nullptr, &g.src))) {
      why = "NV12 texture";
      return false;
    }
  }
  /* Content: a gradient, so neither path sees a constant surface. */
  std::vector<uint8_t> data(size_t(kSrcW) * kSrcH * 3 / 2);
  for (int s = 0; s < RenderGpu::kSlices; ++s) {
    for (int y = 0; y < kSrcH; ++y)
      for (int x = 0; x < kSrcW; ++x)
        data[size_t(y) * kSrcW + x] = uint8_t(16 + ((x + y + s * 37) % 220));
    for (size_t i = size_t(kSrcW) * kSrcH; i < data.size(); ++i)
      data[i] = uint8_t(64 + (i + s) % 128);
    g.ctx->UpdateSubresource(g.src, D3D11CalcSubresource(0, UINT(s), 1), nullptr, data.data(),
                             kSrcW, 0);
  }
  D3D11_TEXTURE2D_DESC od = {};
  od.Width = kTileW;
  od.Height = kTileH;
  od.MipLevels = 1;
  od.ArraySize = 1;
  od.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
  od.SampleDesc.Count = 1;
  od.Usage = D3D11_USAGE_DEFAULT;
  od.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
  for (int i = 0; i < RenderGpu::kTargets; ++i)
    if (FAILED(g.dev->CreateTexture2D(&od, nullptr, &g.tgt[i])) ||
        FAILED(g.dev->CreateRenderTargetView(g.tgt[i], nullptr, &g.rtv[i]))) {
      why = "BGRA render target";
      return false;
    }
  D3D11_QUERY_DESC qd = {D3D11_QUERY_EVENT, 0};
  if (FAILED(g.dev->CreateQuery(&qd, &g.query))) {
    why = "event query";
    return false;
  }
  return true;
}

/* Runs `draw(i)` in batches of 32 until `seconds` of GPU-completed work; the
 * first batch is warm-up. Returns draws per second, 0 on failure. */
template <typename Draw> double timeDraws(RenderGpu &g, double seconds, Draw draw) {
  auto batch = [&](long long base) {
    for (int k = 0; k < 32; ++k)
      if (!draw(base + k))
        return false;
    g.ctx->End(g.query);
    g.ctx->Flush();
    BOOL done = FALSE;
    while (g.ctx->GetData(g.query, &done, sizeof done, 0) == S_FALSE)
      std::this_thread::yield();
    return true;
  };
  if (!batch(0))
    return 0;
  long long n = 0;
  const auto t0 = Clock::now();
  double el = 0;
  while ((el = std::chrono::duration<double>(Clock::now() - t0).count()) < seconds) {
    if (!batch(n))
      return 0;
    n += 32;
  }
  el = std::chrono::duration<double>(Clock::now() - t0).count();
  return el > 0 ? double(n) / el : 0;
}

double measureShader(RenderGpu &g, double seconds, std::string &why) {
  std::unique_ptr<Nv12Shader> sh(Nv12Shader::create(g.dev));
  if (!sh) {
    why = "Nv12Shader::create failed";
    return 0;
  }
  const PlayerFrameColor color = {PLAYER_MATRIX_BT709, PLAYER_RANGE_LIMITED, PLAYER_TRANSFER_SDR};
  double rate = timeDraws(g, seconds, [&](long long i) {
    return sh->draw(g.ctx, g.rtv[i % RenderGpu::kTargets], kTileW, kTileH, g.src,
                    unsigned(i % RenderGpu::kSlices), QSizeLike{kSrcW, kSrcH}, RectLike{},
                    color);
  });
  if (rate <= 0)
    why = std::string("shader draw failed: ") + (sh->lastError() ? sh->lastError() : "?");
  return rate;
}

double measureVideoProcessor(RenderGpu &g, double seconds, std::string &why) {
  ID3D11VideoDevice *vdev = nullptr;
  ID3D11VideoContext *vctx = nullptr;
  ID3D11VideoContext1 *vctx1 = nullptr;
  ID3D11VideoProcessorEnumerator *en = nullptr;
  ID3D11VideoProcessor *vp = nullptr;
  ID3D11VideoProcessorOutputView *ov[RenderGpu::kTargets] = {};
  ID3D11VideoProcessorInputView *iv[RenderGpu::kSlices] = {};
  double rate = 0;
  do {
    if (FAILED(g.dev->QueryInterface(IID_PPV_ARGS(&vdev))) ||
        FAILED(g.ctx->QueryInterface(IID_PPV_ARGS(&vctx)))) {
      why = "no video device";
      break;
    }
    vctx->QueryInterface(IID_PPV_ARGS(&vctx1));
    /* Same content description and colour setup as PlaneTexture. */
    D3D11_VIDEO_PROCESSOR_CONTENT_DESC cd = {};
    cd.InputFrameFormat = D3D11_VIDEO_FRAME_FORMAT_PROGRESSIVE;
    cd.InputFrameRate = {30, 1};
    cd.OutputFrameRate = {30, 1};
    cd.InputWidth = kSrcW;
    cd.InputHeight = kSrcH;
    cd.OutputWidth = kTileW;
    cd.OutputHeight = kTileH;
    cd.Usage = D3D11_VIDEO_USAGE_PLAYBACK_NORMAL;
    if (FAILED(vdev->CreateVideoProcessorEnumerator(&cd, &en)) ||
        FAILED(vdev->CreateVideoProcessor(en, 0, &vp))) {
      why = "video processor creation";
      break;
    }
    bool views = true;
    D3D11_VIDEO_PROCESSOR_OUTPUT_VIEW_DESC od = {};
    od.ViewDimension = D3D11_VPOV_DIMENSION_TEXTURE2D;
    for (int i = 0; i < RenderGpu::kTargets && views; ++i)
      views = SUCCEEDED(vdev->CreateVideoProcessorOutputView(g.tgt[i], en, &od, &ov[i]));
    for (int s = 0; s < RenderGpu::kSlices && views; ++s) {
      D3D11_VIDEO_PROCESSOR_INPUT_VIEW_DESC id = {};
      id.ViewDimension = D3D11_VPIV_DIMENSION_TEXTURE2D;
      id.Texture2D.ArraySlice = UINT(s);
      views = SUCCEEDED(vdev->CreateVideoProcessorInputView(g.src, en, &id, &iv[s]));
    }
    if (!views) {
      why = "video processor views";
      break;
    }
    const RECT sr = {0, 0, kSrcW, kSrcH}, dr = {0, 0, kTileW, kTileH};
    vctx->VideoProcessorSetOutputTargetRect(vp, TRUE, &dr);
    vctx->VideoProcessorSetStreamSourceRect(vp, 0, TRUE, &sr);
    vctx->VideoProcessorSetStreamDestRect(vp, 0, TRUE, &dr);
    if (vctx1) {
      vctx1->VideoProcessorSetStreamColorSpace1(vp, 0, DXGI_COLOR_SPACE_YCBCR_STUDIO_G22_LEFT_P709);
      vctx1->VideoProcessorSetOutputColorSpace1(vp, DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709);
    } else {
      D3D11_VIDEO_PROCESSOR_COLOR_SPACE cs = {};
      cs.YCbCr_Matrix = 1;
      cs.Nominal_Range = D3D11_VIDEO_PROCESSOR_NOMINAL_RANGE_16_235;
      vctx->VideoProcessorSetStreamColorSpace(vp, 0, &cs);
      D3D11_VIDEO_PROCESSOR_COLOR_SPACE os = {};
      os.Nominal_Range = D3D11_VIDEO_PROCESSOR_NOMINAL_RANGE_0_255;
      vctx->VideoProcessorSetOutputColorSpace(vp, &os);
    }
    rate = timeDraws(g, seconds, [&](long long i) {
      D3D11_VIDEO_PROCESSOR_STREAM st = {};
      st.Enable = TRUE;
      st.pInputSurface = iv[i % RenderGpu::kSlices];
      return SUCCEEDED(vctx->VideoProcessorBlt(vp, ov[i % RenderGpu::kTargets], 0, 1, &st));
    });
    if (rate <= 0)
      why = "VideoProcessorBlt failed";
  } while (false);
  for (auto *&v : iv)
    rel(v);
  for (auto *&v : ov)
    rel(v);
  rel(vp);
  rel(en);
  rel(vctx1);
  rel(vctx);
  rel(vdev);
  return rate;
}

/* MPix/s of 4K NV12 source read; 0 and `why` when it could not be measured
 * (the caller decides with gpu_capacity_choose_render: never silently "off"). */
double measureRender(int adapter, const GpuAdapterInfo &info, double seconds, std::string &why,
                     gcr::AdapterReport *cur) {
  RenderGpu g;
  bool srv = false;
  why.clear();
  if (!setupRender(adapter, g, srv, why))
    return 0;
  const PresentPath path =
      choosePresentPath(RenderPathSetting::Auto, info.vendor_id, srv, PLAYER_TRANSFER_SDR);
  const bool shader = path == PresentPath::Shader;
  double rate = shader ? measureShader(g, seconds, why) : measureVideoProcessor(g, seconds, why);
  if (rate <= 0) {
    if (why.empty())
      why = "no draw completed";
    return 0;
  }
  const double mpix = rate * kSrcW * kSrcH / 1e6;
  say(cur, "  render %s %dx%d NV12 -> %dx%d BGRA: %.0f draws/s = %.0f MPix/s\n",
      shader ? "Nv12Shader" : "VideoProcessorBlt", kSrcW, kSrcH, kTileW, kTileH, rate, mpix);
  return mpix;
}

std::string driverVersion(int adapter) {
  IDXGIAdapter1 *a = nullptr;
  std::string s;
  if (gpu_probe_adapter_dxgi(adapter, reinterpret_cast<void **>(&a)) && a) {
    LARGE_INTEGER v = {};
    if (SUCCEEDED(a->CheckInterfaceSupport(__uuidof(IDXGIDevice), &v))) {
      char b[64];
      std::snprintf(b, sizeof b, "%u.%u.%u.%u", unsigned(HIWORD(v.HighPart)),
                    unsigned(LOWORD(v.HighPart)), unsigned(HIWORD(v.LowPart)),
                    unsigned(LOWORD(v.LowPart)));
      s = b;
    }
    a->Release();
  }
  return s;
}

/* Next to the plugin's player.dll: in the SDK package the tool sits in tools/
 * and the plugin in qml/Player/ (same relation in the build tree). Otherwise
 * gpu_capacity_default_path() (beside this executable). */
std::string defaultOut() {
  const std::string qml = exeDir() + "\\..\\qml\\Player\\";
  if (fileExists(qml + "player.dll"))
    return qml + "gpu_capacity.json";
  return gpu_capacity_default_path();
}

/* ---- report header -------------------------------------------------------- */
std::string computerName() {
  wchar_t b[256] = {};
  DWORD n = 256;
  return GetComputerNameExW(ComputerNameDnsHostname, b, &n) ? narrow(b) : std::string();
}

std::string windowsVersion() {
  typedef LONG(WINAPI * RtlGetVersionFn)(PRTL_OSVERSIONINFOW);
  HMODULE nt = GetModuleHandleW(L"ntdll.dll");
  auto fn = nt ? reinterpret_cast<RtlGetVersionFn>(GetProcAddress(nt, "RtlGetVersion")) : nullptr;
  RTL_OSVERSIONINFOW v = {};
  v.dwOSVersionInfoSize = sizeof v;
  if (!fn || fn(&v) != 0)
    return "unknown";
  char b[96];
  std::snprintf(b, sizeof b, "Windows %lu.%lu build %lu", (unsigned long)v.dwMajorVersion,
                (unsigned long)v.dwMinorVersion, (unsigned long)v.dwBuildNumber);
  return b;
}

std::string cpuName() {
  wchar_t b[256] = {};
  DWORD size = sizeof b;
  if (RegGetValueW(HKEY_LOCAL_MACHINE, L"HARDWARE\\DESCRIPTION\\System\\CentralProcessor\\0",
                   L"ProcessorNameString", RRF_RT_REG_SZ, nullptr, b, &size) != ERROR_SUCCESS)
    return "unknown";
  std::string s = narrow(b);
  while (!s.empty() && s.back() == ' ')
    s.pop_back();
  return s;
}

std::string dirOf(const std::string &path) {
  size_t k = path.find_last_of("\\/");
  return k == std::string::npos ? std::string(".") : path.substr(0, k);
}

void usage() {
  std::printf(
      "usage: gpu_calibrate [--clip-hevc FILE] [--clip-h264 FILE] [--out FILE]\n"
      "                     [--seconds S] [--max-sessions N] [--hevc-only]\n"
      "                     [--no-render | --keep-table-render] [--report] [--install DIR]\n"
      "                     [--no-video-budget | --video-budget-only] [--video-budget-max N]\n"
      "  --clip-hevc FILE   HEVC 8-bit 4:2:0 clip, 4K30 (default clips\\hevc_4k30.mp4)\n"
      "  --clip-h264 FILE   H.264 8-bit 4:2:0 clip, 4K30 (default clips\\h264_4k30.mp4)\n"
      "  --out FILE         default: gpu_capacity.json next to the plugin's player.dll\n"
      "  --seconds S        measuring window per step (default 4)\n"
      "  --max-sessions N   upper bound of the decode ramp (default 32)\n"
      "  --hevc-only        no H.264 measurement: H.264 = built-in table value; GPUs\n"
      "                     without a table row are refused\n"
      "  render: measured by default; a failed render measurement refuses that GPU's\n"
      "          entry (exit 1). Choose explicitly instead:\n"
      "  --no-render        do not measure render; entries are written without render\n"
      "                     (render admission term off for those GPUs)\n"
      "  --keep-table-render  do not measure render; render = built-in table value;\n"
      "                     GPUs without a table render value are refused (exit 2)\n"
      "  --report           write result\\gpu_capacity.json and result\\report_<PC>_<time>.txt next to the tool\n"
      "  --install DIR      also merge the result into the VMS (or SDK) folder DIR, next to every player.dll found\n"
      "  video budget: per GPU, how many video processors a device that presents to a\n"
      "          window holds before the driver removes it (some Intel drivers: ~30).\n"
      "          Measured by default, reported only (not written to gpu_capacity.json).\n"
      "  --no-video-budget  skip it\n"
      "  --video-budget-only  measure only that (no clips, no decode/render, nothing written\n"
      "                     but the report); takes seconds\n"
      "  --video-budget-max N  stop the probe at N video processors (default 96)\n"
      "exit: 0 ok, 1 failure, 2 clip missing/unsuitable or entry refused, 3 free RAM < 4 GiB\n");
}

/* Prints (and keeps in the report) the video-object budget of adapter `i`
 * when presenting, twice: window on its own monitor, then on a monitor of
 * another GPU (cross-adapter present). Report only: nothing reaches
 * gpu_capacity.json. */
void reportVideoBudget(int i, int maxObjects, gcr::AdapterReport *cur) {
  IDXGIAdapter1 *a = nullptr;
  if (!gpu_probe_adapter_dxgi(i, reinterpret_cast<void **>(&a)) || !a) {
    say(cur, "  video budget: not measured (adapter not available)\n");
    return;
  }
  const std::vector<gvb::Monitor> mons = gvb::monitors();
  struct Pass { gvb::Placement placement; const char *label; gcr::BudgetProbe *dst; };
  const Pass passes[] = {
      {gvb::Placement::Own, "own monitor", cur ? &cur->budgetOwn : nullptr},
      {gvb::Placement::Other, "other GPU's monitor", cur ? &cur->budgetOther : nullptr}};
  for (const Pass &p : passes) {
    const gvb::Result r = gvb::measure(a, p.placement, mons, maxObjects);
    if (p.dst) {
      p.dst->measured = r.ran;
      p.dst->noMonitor = r.noMonitor;
      p.dst->removedAt = r.removedAt;
      p.dst->tested = r.tested;
    }
    if (r.noMonitor)
      say(cur, "  video budget, window on %s: no such monitor on this machine\n", p.label);
    else if (!r.ran)
      say(cur, "  video budget, window on %s: not measured (%s)\n", p.label, r.error.c_str());
    else if (r.removedAt > 0)
      say(cur,
          "  video budget, window on %s: device removed at %d video processors (hr=0x%08lx): "
          "holds at most %d video objects (decoders + video processors)\n",
          p.label, r.removedAt, r.hr, r.removedAt - 1);
    else if (!r.stop.empty())
      say(cur, "  video budget, window on %s: no removal; %d video processors held, then %s\n",
          p.label, r.tested, r.stop.c_str());
    else
      say(cur, "  video budget, window on %s: no limit found up to %d video processors\n",
          p.label, r.tested);
  }
  a->Release();
}

/* --video-budget-only: every adapter, seconds, no clips, nothing written but
 * the report (with --report). */
int runVideoBudgetOnly(const Options &o) {
  const int count = gpu_probe_enumerate();
  if (count <= 0) {
    std::fprintf(stderr, "no hardware GPU adapter found\n");
    return 1;
  }
  std::tm start = {};
  {
    std::time_t t = std::time(nullptr);
    localtime_s(&start, &t);
  }
  gcr::Report rep;
  if (o.report) {
    char b[64];
    std::strftime(b, sizeof b, "%Y-%m-%d %H:%M:%S", &start);
    rep.version = GPU_CALIBRATE_VERSION;
    rep.startedAt = b;
    rep.computer = computerName();
    rep.windows = windowsVersion();
    rep.cpu = cpuName();
    MEMORYSTATUSEX m = {};
    m.dwLength = sizeof m;
    if (GlobalMemoryStatusEx(&m)) {
      rep.totalRamMiB = double(m.ullTotalPhys) / (1024.0 * 1024.0);
      rep.freeRamMiB = double(m.ullAvailPhys) / (1024.0 * 1024.0);
    }
    rep.options.push_back("video-budget-only (no decode/render measurement, no gpu_capacity.json)");
    rep.options.push_back("video-budget-max " + std::to_string(o.videoBudgetMax));
  }
  for (int i = 0; i < count; ++i) {
    GpuAdapterInfo info = {};
    if (!gpu_probe_adapter_info(i, &info))
      continue;
    gcr::AdapterReport *cur = nullptr;
    if (o.report) {
      rep.adapters.emplace_back();
      cur = &rep.adapters.back();
      cur->index = i;
      cur->name = info.name;
      cur->vendor = info.vendor_id;
      cur->device = info.device_id;
      cur->subsys = info.subsys_id;
      cur->integrated = info.integrated != 0;
      cur->decodeEngines = info.decode_engines;
      cur->dedicatedMiB = info.dedicated_mib;
      cur->sharedMiB = info.shared_mib;
      cur->driver = driverVersion(i);
    }
    say(cur, "\nadapter %d: %s  0x%04X:0x%04X  %s  driver %s\n", i, info.name, info.vendor_id,
        info.device_id, info.integrated ? "integrated" : "discrete", driverVersion(i).c_str());
    reportVideoBudget(i, o.videoBudgetMax, cur);
  }
  gpu_probe_shutdown();
  if (!o.report)
    return 0;
  rep.exitCode = 0;
  const std::string dir = exeDir() + "\\result";
  CreateDirectoryW(widen(dir).c_str(), nullptr);
  const std::string path = dir + "\\" + gcr::fileName(rep.computer, start);
  const std::string text = gcr::format(rep);
  FILE *f = _wfopen(widen(path).c_str(), L"wb");
  bool ok = f && std::fwrite(text.data(), 1, text.size(), f) == text.size();
  if (f && std::fclose(f) != 0)
    ok = false;
  if (!ok) {
    std::fprintf(stderr, "cannot write report %s\n", path.c_str());
    return 1;
  }
  std::printf("report: %s\n", path.c_str());
  return 0;
}

} // namespace

static int run(int argc, char **argv);

int main(int, char **) {
  SetConsoleOutputCP(CP_UTF8);
  try {
    // The CRT argv is ANSI; all paths downstream are UTF-8.
    int wargc = 0;
    LPWSTR *wargv = CommandLineToArgvW(GetCommandLineW(), &wargc);
    if (!wargv) {
      std::fprintf(stderr, "gpu_calibrate: cannot read the command line\n");
      return 1;
    }
    std::vector<std::string> store;
    for (int i = 0; i < wargc; ++i)
      store.push_back(narrow(wargv[i]));
    LocalFree(wargv);
    std::vector<char *> av;
    for (auto &x : store)
      av.push_back(&x[0]);
    av.push_back(nullptr);
    return run(wargc, av.data());
  } catch (const std::exception &e) {
    std::fprintf(stderr, "gpu_calibrate: fatal: %s\n", e.what());
    return 1;
  } catch (...) {
    std::fprintf(stderr, "gpu_calibrate: fatal: unknown error\n");
    return 1;
  }
}

static int run(int argc, char **argv) {
  Options o;
  for (int i = 1; i < argc; ++i) {
    std::string a = argv[i];
    auto val = [&](std::string &out) {
      if (i + 1 >= argc)
        return false;
      out = argv[++i];
      return true;
    };
    std::string v;
    if (a == "--clip-hevc" && val(o.hevc)) {
    } else if (a == "--clip-h264" && val(o.h264)) {
    } else if (a == "--out" && val(o.out)) {
    } else if (a == "--seconds" && val(v) && (o.seconds = std::atof(v.c_str())) >= 0.5 &&
               o.seconds <= 120) {
    } else if (a == "--max-sessions" && val(v) && (o.maxSessions = std::atoi(v.c_str())) >= 1 &&
               o.maxSessions <= 128) {
    } else if (a == "--hevc-only") {
      o.hevcOnly = true;
    } else if (a == "--no-render") {
      o.noRender = true;
    } else if (a == "--keep-table-render") {
      o.keepTableRender = true;
    } else if (a == "--report") {
      o.report = true;
    } else if (a == "--install" && val(o.installDir) &&
               !(o.installDir = gci::trimInstallDir(o.installDir)).empty()) {
    } else if (a == "--no-video-budget") {
      o.noVideoBudget = true;
    } else if (a == "--video-budget-only") {
      o.videoBudgetOnly = true;
    } else if (a == "--video-budget-max" && val(v) &&
               (o.videoBudgetMax = std::atoi(v.c_str())) >= 1 && o.videoBudgetMax <= 512) {
    } else {
      if (a != "-h" && a != "--help")
        std::fprintf(stderr, "bad argument: %s\n", a.c_str());
      usage();
      return a == "-h" || a == "--help" ? 0 : 1;
    }
  }
  if (o.noRender && o.keepTableRender) {
    std::fprintf(stderr, "--no-render and --keep-table-render are exclusive\n");
    usage();
    return 1;
  }
  if (o.noVideoBudget && o.videoBudgetOnly) {
    std::fprintf(stderr, "--no-video-budget and --video-budget-only are exclusive\n");
    usage();
    return 1;
  }
  if (o.videoBudgetOnly && !o.installDir.empty()) {
    std::fprintf(stderr, "--video-budget-only writes no gpu_capacity.json: --install has nothing to install\n");
    usage();
    return 1;
  }
  setvbuf(stdout, nullptr, _IONBF, 0);
  if (o.videoBudgetOnly)
    return runVideoBudgetOnly(o);

  const double ram = freeRamMiB();
  std::printf("free RAM: %.0f MiB\n", ram);
  if (ram < kMinFreeRamMiB) {
    std::fprintf(stderr,
                 "refused: free RAM %.0f MiB < %.0f MiB. gpu_calibrate runs many parallel 4K "
                 "decode sessions; close applications and retry.\n",
                 ram, kMinFreeRamMiB);
    return 3;
  }

  /* --report: result\ next to the tool, before the clip checks (an explicit --out wins). */
  if (o.report && o.out.empty()) {
    const std::string dir = exeDir() + "\\result";
    CreateDirectoryW(widen(dir).c_str(), nullptr);
    o.out = dir + "\\gpu_capacity.json";
  }

  /* Clips: both are required unless --hevc-only (no invented H.264 numbers). */
  if (o.hevc.empty())
    o.hevc = findClip("hevc_4k30.mp4");
  if (o.h264.empty() && !o.hevcOnly)
    o.h264 = findClip("h264_4k30.mp4");
  ClipInfo hevcInfo, h264Info;
  std::string why;
  if (o.hevc.empty()) {
    std::fprintf(stderr, "refused: an HEVC clip is needed (8-bit 4:2:0 4K30): pass --clip-hevc "
                         "FILE or put hevc_4k30.mp4 in %s\\clips (see README)\n",
                 exeDir().c_str());
    return 2;
  }
  if (!probeClip(o.hevc, hevcInfo, why) || !(why = clipProblem(hevcInfo, AV_CODEC_ID_HEVC)).empty()) {
    std::fprintf(stderr, "refused: HEVC clip %s: %s\n", o.hevc.c_str(), why.c_str());
    return 2;
  }
  if (!o.hevcOnly) {
    if (o.h264.empty()) {
      std::fprintf(stderr,
                   "refused: an H.264 clip is needed (8-bit 4:2:0 4K30): pass --clip-h264 FILE, "
                   "put h264_4k30.mp4 in %s\\clips, or pass --hevc-only to use the built-in "
                   "table's H.264 value (see README)\n",
                   exeDir().c_str());
      return 2;
    }
    if (!probeClip(o.h264, h264Info, why) ||
        !(why = clipProblem(h264Info, AV_CODEC_ID_H264)).empty()) {
      std::fprintf(stderr, "refused: H.264 clip %s: %s\n", o.h264.c_str(), why.c_str());
      return 2;
    }
  }
  auto clipLine = [](const char *l, const std::string &p, const ClipInfo &c) {
    std::printf("%s clip: %s (%dx%d, %.2f fps, %d-bit)\n", l, p.c_str(), c.width, c.height,
                c.fps, c.bitDepth);
    if (c.width != kSrcW || c.height != kSrcH)
      std::printf("  note: not 3840x2160; capacity is still MPix/s but 4K clips are the "
                  "reference\n");
  };
  clipLine("HEVC ", o.hevc, hevcInfo);
  if (!o.hevcOnly)
    clipLine("H.264", o.h264, h264Info);
  else
    std::printf("H.264: not measured (--hevc-only): built-in table value\n");
  if (o.out.empty())
    o.out = defaultOut();

  av_log_set_level(AV_LOG_ERROR);
  const int count = gpu_probe_enumerate();
  if (count <= 0) {
    std::fprintf(stderr, "no hardware GPU adapter found\n");
    return 1;
  }

  char date[16] = {};
  std::tm start = {};
  {
    std::time_t t = std::time(nullptr);
    localtime_s(&start, &t);
    std::strftime(date, sizeof date, "%Y-%m-%d", &start);
  }

  /* Measuring starts: from here on, --report always writes its file. */
  gcr::Report rep;
  if (o.report) {
    char b[64];
    std::strftime(b, sizeof b, "%Y-%m-%d %H:%M:%S", &start);
    rep.version = GPU_CALIBRATE_VERSION;
    rep.startedAt = b;
    rep.computer = computerName();
    rep.windows = windowsVersion();
    rep.cpu = cpuName();
    MEMORYSTATUSEX m = {};
    m.dwLength = sizeof m;
    if (GlobalMemoryStatusEx(&m)) {
      rep.totalRamMiB = double(m.ullTotalPhys) / (1024.0 * 1024.0);
      rep.freeRamMiB = double(m.ullAvailPhys) / (1024.0 * 1024.0);
    }
    rep.options.push_back("clip-hevc " + o.hevc);
    rep.options.push_back("clip-h264 " +
                          (o.hevcOnly ? std::string("none (--hevc-only: built-in table value)")
                                      : o.h264));
    std::snprintf(b, sizeof b, "seconds %g", o.seconds);
    rep.options.push_back(b);
    rep.options.push_back("max-sessions " + std::to_string(o.maxSessions));
    rep.options.push_back(std::string("render ") +
                          (o.noRender          ? "not measured (--no-render)"
                           : o.keepTableRender ? "built-in table (--keep-table-render)"
                                               : "measured"));
    rep.options.push_back(o.noVideoBudget ? std::string("video budget not measured (--no-video-budget)")
                                          : "video-budget-max " + std::to_string(o.videoBudgetMax));
    rep.options.push_back("out " + o.out);
    if (!o.installDir.empty())
      rep.options.push_back("install " + o.installDir);
    rep.installRequested = !o.installDir.empty();
  }

  std::vector<GcFileEntry> entries;
  std::vector<int> entryAdapter; /* rep.adapters index of each entry; -1 without --report */
  int rc = 0;
  for (int i = 0; i < count; ++i) {
    GpuAdapterInfo info = {};
    if (!gpu_probe_adapter_info(i, &info))
      continue;
    gcr::AdapterReport *cur = nullptr; /* null without --report: say() only prints */
    if (o.report) {
      rep.adapters.emplace_back();
      cur = &rep.adapters.back(); /* stable: no adapter is added while it is in use */
      cur->index = i;
      cur->name = info.name;
      cur->vendor = info.vendor_id;
      cur->device = info.device_id;
      cur->subsys = info.subsys_id;
      cur->integrated = info.integrated != 0;
      cur->decodeEngines = info.decode_engines;
      cur->dedicatedMiB = info.dedicated_mib;
      cur->sharedMiB = info.shared_mib;
    }
    say(cur, "\nadapter %d: %s  0x%04X:0x%04X subsys 0x%X  %s  decode engines %d\n", i,
        info.name, info.vendor_id, info.device_id, info.subsys_id,
        info.integrated ? "integrated" : "discrete", info.decode_engines);
    GcFileEntry e = {};
    e.vendor = info.vendor_id;
    e.device = info.device_id;
    e.subsys = info.subsys_id;
    std::snprintf(e.name, sizeof e.name, "%s", info.name);
    std::snprintf(e.driver, sizeof e.driver, "%s", driverVersion(i).c_str());
    std::snprintf(e.date, sizeof e.date, "%s", date);
    if (cur)
      cur->driver = e.driver;
    /* First, before any pooled decode device exists: a removal stays on the
     * probe's own device and its own swap chain. */
    if (!o.noVideoBudget)
      reportVideoBudget(i, o.videoBudgetMax, cur);

    if (!(gpu_device_pool_codec_mask(AV_CODEC_ID_HEVC, hevcInfo.profile, 8, hevcInfo.width,
                                     hevcInfo.height) & (1u << i))) {
      say(cur, "  no DXVA HEVC decoder for this clip: entry not written\n");
      rc = rc ? rc : 1;
      continue;
    }
    e.hevc = measureDecode(i, info, "hevc", o.hevc, hevcInfo, o, why, cur);
    if (e.hevc <= 0) {
      say(cur, "  HEVC measurement failed (%s): entry not written\n", why.c_str());
      rc = 1;
      continue;
    }
    if (o.hevcOnly) {
      double h, h264, other, render;
      if (!gpu_capacity_table_lookup(e.vendor, e.device, &h, &h264, &other, &render)) {
        say(cur,
            "  refused: no built-in table row for 0x%04X:0x%04X, so no H.264 value "
            "without an H.264 clip; pass --clip-h264 FILE\n",
            e.vendor, e.device);
        rc = rc ? rc : 2;
        continue;
      }
      e.h264 = h264;
      e.other = other;
      say(cur, "  h264  %.0f MPix/s (built-in table, not measured)\n", e.h264);
    } else {
      if (!(gpu_device_pool_codec_mask(AV_CODEC_ID_H264, h264Info.profile, 8, h264Info.width,
                                       h264Info.height) & (1u << i))) {
        say(cur, "  no DXVA H.264 decoder for this clip: entry not written\n");
        rc = rc ? rc : 1;
        continue;
      }
      e.h264 = measureDecode(i, info, "h264", o.h264, h264Info, o, why, cur);
      if (e.h264 <= 0) {
        say(cur, "  H.264 measurement failed (%s): entry not written\n", why.c_str());
        rc = 1;
        continue;
      }
      e.other = e.h264; /* no clip for the other codecs: the table's convention */
    }
    {
      double measured = 0, th, t264, tother, trender = 0;
      if (!gpu_capacity_table_lookup(e.vendor, e.device, &th, &t264, &tother, &trender))
        trender = 0;
      if (!o.noRender && !o.keepTableRender)
        measured = measureRender(i, info, o.seconds, why, cur);
      switch (gpu_capacity_choose_render(measured, o.noRender, o.keepTableRender, trender,
                                         &e.render)) {
      case GC_RENDER_OK:
        if (o.noRender)
          say(cur, "  render not measured (--no-render): entry written without render\n");
        else if (o.keepTableRender)
          say(cur, "  render %.0f MPix/s (built-in table, --keep-table-render)\n", e.render);
        break;
      case GC_RENDER_MEASURE_FAILED:
        say(cur,
            "  render measurement failed (%s): entry not written. A file entry "
            "overrides the table, so writing it would switch the render term off; "
            "pass --no-render or --keep-table-render to choose that explicitly.\n",
            why.empty() ? "no value" : why.c_str());
        rc = 1;
        continue;
      case GC_RENDER_NO_TABLE_VALUE:
        say(cur,
            "  refused: --keep-table-render, but the built-in table has no render "
            "value for 0x%04X:0x%04X: entry not written\n",
            e.vendor, e.device);
        rc = rc ? rc : 2;
        continue;
      default:
        rc = 1;
        continue;
      }
    }
    char probe[1024];
    if (gpu_capacity_write_entry(&e, probe, sizeof probe) < 0) {
      say(cur, "  values out of range: entry not written\n");
      rc = 1;
      continue;
    }
    entries.push_back(e);
    entryAdapter.push_back(cur ? int(rep.adapters.size()) - 1 : -1);
  }
  gpu_device_pool_shutdown();

  /* Writes o.out. false (rc set) when nothing was written; --install and the
   * report still run after it. */
  const bool wrote = [&]() -> bool {
    if (entries.empty()) {
      std::fprintf(stderr, "\nno entry measured: %s not written\n", o.out.c_str());
      rc = rc ? rc : 1;
      return false;
    }
    /* Merge with the existing file: entries of adapters not measured this run
     * (absent, or their measurement failed) are kept; measured ones replace
     * the entry of the same vendor/device/subsys. */
    const int maxEntries = 64;
    std::vector<GcFileEntry> old(maxEntries), merged(maxEntries);
    int nold = gpu_capacity_read_entries(o.out.c_str(), old.data(), maxEntries);
    if (nold == GC_READ_MALFORMED) {
      std::fprintf(stderr, "\n%s exists but is malformed: not overwritten (its entries would "
                   "be lost); fix or delete it first\n", o.out.c_str());
      rc = 1;
      return false;
    }
    if (nold < 0) nold = 0; /* no file yet */
    std::vector<unsigned char> replaced(size_t(nold) + 1, 0);
    const int nmerged = gpu_capacity_merge_entries(old.data(), nold, entries.data(),
                                                   int(entries.size()), merged.data(),
                                                   maxEntries, replaced.data());
    if (nmerged < 0) {
      std::fprintf(stderr, "\ntoo many entries for %s (max %d)\n", o.out.c_str(), maxEntries);
      rc = 1;
      return false;
    }
    for (int k = 0; k < nold; ++k)
      std::printf("  %s entry 0x%04X:0x%04X subsys 0x%X (%s)\n",
                  replaced[size_t(k)] ? "replaced" : "kept", old[size_t(k)].vendor,
                  old[size_t(k)].device, old[size_t(k)].subsys, old[size_t(k)].name);
    if (gpu_capacity_write_file(o.out.c_str(), merged.data(), nmerged) < 0 ||
        gpu_capacity_load_file(o.out.c_str()) < 0) {
      std::fprintf(stderr, "\ncannot write %s\n", o.out.c_str());
      rc = 1;
      return false;
    }
    std::printf("\nwrote %s (%d adapter%s, %zu measured this run)\n", o.out.c_str(), nmerged,
                nmerged == 1 ? "" : "s", entries.size());
    std::printf("built-in table rows (core/player/src/decode/gpu_capacity.c):\n");
    for (size_t k = 0; k < entries.size(); ++k) {
      char row[512];
      const bool hasRow = gpu_capacity_format_table_row(&entries[k], row, sizeof row) > 0;
      if (hasRow)
        std::printf("    %s\n", row);
      if (entryAdapter[k] >= 0) {
        gcr::AdapterReport &a = rep.adapters[size_t(entryAdapter[k])];
        a.entryWritten = true;
        if (hasRow)
          a.tableRow = row;
      }
    }
    return true;
  }();
  gpu_probe_shutdown();

  /* --install: merge only this run's entries into every folder holding a
   * player.dll (never creates one); skipped when nothing was written. */
  if (!o.installDir.empty()) {
    std::vector<std::string> *il = o.report ? &rep.installLines : nullptr;
    std::printf("\n");
    if (!wrote) {
      sayLines(il, "install skipped: no entry was written\n");
    } else {
      const std::vector<std::string> dirs = gci::targetDirs(o.installDir);
      if (dirs.empty()) {
        sayLines(il, "not installed: no player.dll in any of these folders\n");
        for (const auto &d : gci::candidateDirs(o.installDir))
          sayLines(il, "tried: %s\n", d.c_str());
        rc = 1;
      }
      for (const auto &d : dirs) {
        std::string why2;
        if (gci::mergeInto(d, entries.data(), int(entries.size()), why2) == 0) {
          sayLines(il, "installed: %s\\gpu_capacity.json\n", d.c_str());
        } else {
          sayLines(il, "failed: %s\n", why2.c_str());
          rc = 1;
        }
      }
    }
  }

  /* --report: written last, so its exit code is the process's. */
  if (o.report) {
    rep.exitCode = rc;
    const std::string path = dirOf(o.out) + "\\" + gcr::fileName(rep.computer, start);
    const std::string text = gcr::format(rep);
    FILE *f = _wfopen(widen(path).c_str(), L"wb");
    bool ok = f && std::fwrite(text.data(), 1, text.size(), f) == text.size();
    if (f && std::fclose(f) != 0)
      ok = false;
    if (ok) {
      std::printf("report: %s\n", path.c_str());
    } else {
      std::fprintf(stderr, "cannot write report %s\n", path.c_str());
      rc = rc ? rc : 1;
    }
  }
  return rc;
}
