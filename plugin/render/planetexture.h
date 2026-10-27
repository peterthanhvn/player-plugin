#pragma once

#include <QByteArray>
#include <QRect>
#include <QSGTexture>
#include <QSize>
#include <rhi/qrhi.h>

#include "player_types.h"
#include "render/nv12shader.h"

#include <vector>
#include <cstdint>

/*
 * Một plane của frame YUV, nằm trong một QRhiTexture tái sử dụng.
 *
 * Đây là chỗ DUY NHẤT trong codebase đụng tới QRhi. Nếu về sau cần đổi sang
 * đường khác (ví dụ QQuickWindow::createTextureFromImage) thì chỉ thay ruột
 * file này, không lan ra ngoài.
 *
 * Vòng đời: đối tượng do YuvMaterial sở hữu, mọi phương thức chỉ được gọi trên
 * render thread của scene graph.
 */
class PlaneTexture : public QSGTexture {
public:
  PlaneTexture();
  ~PlaneTexture() override;

  /* Nhận con trỏ plane cho frame kế tiếp, chưa sao chép tại đây. YuvMaterial
   * giữ PlayerFrame sống tới commitTextureOperations, nơi QRhi sao chép dữ liệu.
   *
   *
   * stride là linesize của AVFrame, gần như luôn LỚN HƠN width do align 32/64
   * byte. Quên chỗ này là hình bị xé chéo. */
  void setPlane(const uchar *data, int stride, const QSize &size,
                QRhiTexture::Format format);
  /* color: the frame's colour tags (player_frame_color); the video processor
   * is told the stream colour space so it does not assume BT.601, the shader
   * uses the matching matrix. setting: VideoItem.renderPath; the path actually
   * taken is choosePresentPath() of it, the adapter vendor, the decoder pool's
   * bind flags and the frame's transfer (HDR → video processor). */
  void setNativeNv12(void *texture, unsigned int slice, const QSize &sourceSize,
                     const QSize &outputSize, const PlayerFrameColor &color,
                     RenderPathSetting setting = RenderPathSetting::Auto);
  /* Part of the native frame the video processor reads, in source pixels.
   * An empty rect means the whole frame. */
  void setNativeSourceRect(const QRect &rect);

  /* Path of the last native frame drawn; valid once hasPresented(). */
  PresentPath lastPresentPath() const { return m_lastPath; }
  bool        hasPresented() const { return m_presented; }
  /* Why the shader was wanted (renderPath Shader, or Auto on Intel) but the
   * video processor drew; empty when the shader drew or was not wanted. */
  const QByteArray &shaderFallbackReason() const { return m_shaderFallback; }

  /* QSGTexture */
  QSize        textureSize() const override { return m_size; }
  bool         hasAlphaChannel() const override { return false; }
  bool         hasMipmaps() const override { return false; }
  qint64       comparisonKey() const override;
  QRhiTexture *rhiTexture() const override { return m_texture; }
  void commitTextureOperations(QRhi *rhi, QRhiResourceUpdateBatch *batch) override;

private:
  static int bytesPerPixel(QRhiTexture::Format f) {
    return f == QRhiTexture::RG8 ? 2 : 1;
  }

  QRhiTexture        *m_texture = nullptr;
  QSize               m_size;
  QSize               m_nativeSourceSize;
  QRect               m_nativeSourceRect;
  PlayerFrameColor    m_nativeColor{};
  QRhiTexture::Format m_format = QRhiTexture::R8;
  const uchar        *m_data = nullptr; /* thuộc PlayerFrame do material giữ */
  int                 m_stride = 0;
  std::vector<uchar>  m_staging; /* fallback nếu backend không hỗ trợ stride */
  bool                m_dirty = false;
  uint32_t            m_loggedErrors = 0;
  struct NativeVideo;
  NativeVideo         *m_native = nullptr;
  RenderPathSetting    m_renderPath = RenderPathSetting::Auto;
  PresentPath          m_lastPath = PresentPath::VideoProcessor;
  bool                 m_presented = false;
  /* Sticky per PlaneTexture (survives the NativeVideo rebuilt on a size
   * change): once the shader failed here, this tile stays on the video
   * processor. */
  bool                 m_shaderFailed = false;
  QByteArray           m_shaderFailure;
  QByteArray           m_shaderFallback;
#ifdef _WIN32
  /* Size-independent, so it lives here rather than in NativeVideo (rebuilt on
   * every output-size step of a resize). Recreated only on a device change;
   * holds a reference on the last decoder pool texture (SRV cache). */
  Nv12Shader          *m_shader = nullptr;
#endif
  VpRetry              m_vpRetry;

  void commitNative(QRhi *rhi);
  bool ensureNativeOutput(QRhi *rhi);
  bool ensureVideoProcessor();
  bool drawVideoProcessor();
  bool drawShader();
};
