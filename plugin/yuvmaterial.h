#pragma once

#include <QMatrix4x4>
#include <QSGMaterial>
#include <QSGMaterialShader>

#include "planetexture.h"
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

  /* Nạp dữ liệu frame mới. Gọi trên render thread. */
  void setFrame(QRhi *rhi, const PlayerFrameInfo &info);

  PlayerPixFmt      format() const { return m_format; }
  PlaneTexture     *plane(int i) const { return m_planes[i]; }
  int               planeCount() const { return m_format == PLAYER_PIX_NV12 ? 2 : 3; }
  const QMatrix4x4 &colorMatrix() const { return m_colorMatrix; }

private:
  PlayerPixFmt  m_format;
  PlaneTexture *m_planes[3] = {nullptr, nullptr, nullptr};
  QMatrix4x4    m_colorMatrix;
};
