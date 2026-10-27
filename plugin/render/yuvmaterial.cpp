#include "render/yuvmaterial.h"

#include "render/colormatrix.h"

#include <cstring>

namespace {

/* Ma trận chuyển YUV -> RGB của frame; hệ số dùng chung với Nv12Shader
 * (render/colormatrix.h). QMatrix4x4(const float *) nhận row-major. */
QMatrix4x4 makeColorMatrix(const PlayerFrameColor &c) {
  float rows[16];
  colorMatrixRows(c, rows);
  return QMatrix4x4(rows);
}

/* Bố cục uniform block, phải khớp chính xác với cả hai shader:
 *   offset   0: mat4  qt_Matrix     (64 byte)
 *   offset  64: mat4  colorMatrix   (64 byte)
 *   offset 128: float qt_Opacity    (4 byte)
 */
constexpr int kOffsetQtMatrix   = 0;
constexpr int kOffsetColorMatrix = 64;
constexpr int kOffsetOpacity     = 128;
constexpr int kUniformSize       = 132;

class YuvShader : public QSGMaterialShader {
public:
  explicit YuvShader(PlayerPixFmt fmt) {
    setShaderFileName(VertexStage, QStringLiteral(":/shaders/yuv.vert.qsb"));
    setShaderFileName(FragmentStage,
                      fmt == PLAYER_PIX_D3D11_NV12
                          ? QStringLiteral(":/shaders/bgra.frag.qsb")
                          : (fmt == PLAYER_PIX_NV12
                                 ? QStringLiteral(":/shaders/yuv_nv12.frag.qsb")
                                 : QStringLiteral(":/shaders/yuv_i420.frag.qsb")));
  }

  bool updateUniformData(RenderState &state, QSGMaterial *newMaterial,
                         QSGMaterial *oldMaterial) override {
    QByteArray *buf = state.uniformData();
    Q_ASSERT(buf->size() >= kUniformSize);
    bool changed = false;

    if (state.isMatrixDirty()) {
      const QMatrix4x4 m = state.combinedMatrix();
      std::memcpy(buf->data() + kOffsetQtMatrix, m.constData(), 64);
      changed = true;
    }

    auto *mat = static_cast<YuvMaterial *>(newMaterial);
    if (newMaterial != oldMaterial) {
      std::memcpy(buf->data() + kOffsetColorMatrix,
                  mat->colorMatrix().constData(), 64);
      changed = true;
    }

    if (state.isOpacityDirty()) {
      const float opacity = state.opacity();
      std::memcpy(buf->data() + kOffsetOpacity, &opacity, 4);
      changed = true;
    }

    return changed;
  }

  void updateSampledImage(RenderState &state, int binding, QSGTexture **texture,
                          QSGMaterial *newMaterial, QSGMaterial *) override {
    auto *mat = static_cast<YuvMaterial *>(newMaterial);
    /* binding 0 là uniform buffer, sampler bắt đầu từ 1. */
    const int idx = binding - 1;
    if (idx < 0 || idx >= mat->planeCount())
      return;

    PlaneTexture *t = mat->plane(idx);
    /* Scene graph KHÔNG tự gọi commitTextureOperations cho texture tự quản —
     * chính material shader phải gọi, ngay tại đây, đúng như các node dựng sẵn
     * của Qt vẫn làm. Thiếu lời gọi này thì texture không bao giờ được upload
     * và shader sample ra toàn 0, không kèm một cảnh báo nào. */
    t->commitTextureOperations(state.rhi(), state.resourceUpdateBatch());
    *texture = t;
  }
};

} // namespace

YuvMaterial::YuvMaterial(PlayerPixFmt fmt) : m_format(fmt) {
  const int n = planeCount();
  for (int i = 0; i < n; ++i)
    m_planes[i] = new PlaneTexture();
  setFlag(Blending, false);
}

YuvMaterial::~YuvMaterial() {
  player_frame_release(m_pendingFrame);
  for (auto *p : m_planes)
    delete p;
}

QSGMaterialType *YuvMaterial::type() const {
  /* Hai type tĩnh riêng biệt: scene graph dùng con trỏ này để quyết định có
   * dùng lại pipeline hay không, nên I420 và NV12 phải khác nhau. */
  static QSGMaterialType i420Type;
  static QSGMaterialType nv12Type;
  static QSGMaterialType bgraType;
  return m_format == PLAYER_PIX_D3D11_NV12 ? &bgraType :
         (m_format == PLAYER_PIX_NV12 ? &nv12Type : &i420Type);
}

QSGMaterialShader *YuvMaterial::createShader(QSGRendererInterface::RenderMode) const {
  return new YuvShader(m_format);
}

int YuvMaterial::compare(const QSGMaterial *other) const {
  if (other == this)
    return 0;
  /* Khác đối tượng nghĩa là khác texture — không gộp batch được. */
  return this < other ? -1 : 1;
}

namespace {
/* Empty when Zoom Detail is off: PlaneTexture then reads the whole frame on
 * its original path. */
QRect viewSourceRect(const PlayerViewRect &view, const QSize &frame) {
  if (!view.active)
    return QRect();
  int x = 0, y = 0, width = 0, height = 0;
  player_view_source_rect(&view, frame.width(), frame.height(), &x, &y, &width,
                          &height);
  return QRect(x, y, width, height);
}
} // namespace

bool YuvMaterial::setView(const PlayerViewRect &view) {
  if (player_view_equal(&view, &m_view))
    return false;
  m_view = view;
  if (m_format == PLAYER_PIX_D3D11_NV12 && m_pendingFrame &&
      !m_nativeFrameSize.isEmpty())
    m_planes[0]->setNativeSourceRect(viewSourceRect(m_view, m_nativeFrameSize));
  return true;
}

void YuvMaterial::setFrame(PlayerFrame *frame, const PlayerFrameInfo &info) {
  player_frame_release(m_pendingFrame);
  m_pendingFrame = frame;

  PlayerFrameColor color;
  player_frame_color(frame, &color);
  if (!m_hasColorMatrix || m_matrixColor.matrix != color.matrix ||
      m_matrixColor.range != color.range) {
    m_colorMatrix = makeColorMatrix(color);
    m_matrixColor = color;
    m_hasColorMatrix = true;
  }

  const QSize luma(info.width, info.height);
  const QSize chroma((info.width + 1) / 2, (info.height + 1) / 2);

  if (m_format == PLAYER_PIX_D3D11_NV12) {
    const QSize output = m_renderSize.isEmpty() ? luma : m_renderSize;
    /* Output keeps the tile's size whatever the view: PlaneTexture rebuilds
     * its video processor when the output size changes, which must not happen
     * on every wheel notch. The processor scales the cropped region up or down. */
    m_planes[0]->setNativeNv12(info.native_texture, info.native_slice, luma,
                               output.boundedTo(luma), color, m_renderPath);
    m_nativeFrameSize = luma;
    m_planes[0]->setNativeSourceRect(viewSourceRect(m_view, luma));
    return;
  }

  m_planes[0]->setPlane(info.plane[0], info.linesize[0], luma, QRhiTexture::R8);

  if (m_format == PLAYER_PIX_NV12) {
    m_planes[1]->setPlane(info.plane[1], info.linesize[1], chroma, QRhiTexture::RG8);
  } else {
    m_planes[1]->setPlane(info.plane[1], info.linesize[1], chroma, QRhiTexture::R8);
    m_planes[2]->setPlane(info.plane[2], info.linesize[2], chroma, QRhiTexture::R8);
  }
}
