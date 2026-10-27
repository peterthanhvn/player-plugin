#pragma once

#include <QMatrix4x4>
#include <QSGMaterial>
#include <QSGMaterialShader>

#include "render/planetexture.h"
#include "player.h"

/*
 * Material chuyển YUV -> RGB trên GPU.
 *
 * Ma trận màu được tính sẵn trên CPU và gói vào uniform, thay vì phân nhánh
 * trong shader: cùng một shader phục vụ được cả BT.601/BT.709 lẫn cả hai dải màu.
 */
class YuvMaterial : public QSGMaterial {
public:
  explicit YuvMaterial(PlayerPixFmt fmt);
  ~YuvMaterial() override;

  QSGMaterialType   *type() const override;
  QSGMaterialShader *createShader(QSGRendererInterface::RenderMode) const override;
  int                compare(const QSGMaterial *other) const override;

  /* Nhận ownership của reference frame mới. Gọi trên render thread. */
  void setFrame(PlayerFrame *frame, const PlayerFrameInfo &info);
  void setRenderSize(const QSize &size) { m_renderSize = size; }
  /* VideoItem.renderPath for native D3D11 frames; applies from the next frame. */
  void setRenderPath(RenderPathSetting setting) { m_renderPath = setting; }
  /* Zoom Detail view; only native D3D11 frames are cropped here (software
   * frames arrive already cropped by the core). Re-targets the frame currently
   * held, so it also works when no new frame arrives. Returns true if changed. */
  bool setView(const PlayerViewRect &view);

  PlayerPixFmt      format() const { return m_format; }
  PlaneTexture     *plane(int i) const { return m_planes[i]; }
  int               planeCount() const {
    return m_format == PLAYER_PIX_D3D11_NV12 ? 1 :
           (m_format == PLAYER_PIX_NV12 ? 2 : 3);
  }
  const QMatrix4x4 &colorMatrix() const { return m_colorMatrix; }

private:
  PlayerPixFmt  m_format;
  PlaneTexture *m_planes[3] = {nullptr, nullptr, nullptr};
  QMatrix4x4    m_colorMatrix;
  PlayerFrame  *m_pendingFrame = nullptr;
  PlayerFrameColor m_matrixColor{}; /* tags m_colorMatrix was built from */
  bool          m_hasColorMatrix = false;
  QSize         m_renderSize;
  RenderPathSetting m_renderPath = RenderPathSetting::Auto;
  PlayerViewRect m_view{}; /* zero = not zoomed */
  QSize         m_nativeFrameSize; /* luma size of the D3D11 frame being held */
};
