#pragma once

#include "player_types.h"

#include <cstring>

/*
 * YUV -> RGB matrix of a frame, shared by YuvMaterial (makeColorMatrix, QRhi
 * shaders) and Nv12Shader (D3D11 pixel shader). No Qt here, so the shader and
 * its test do not depend on Qt.
 *
 * Row-major 4x4, acting on (Y, U, V, 1) with components normalised to [0,1].
 * The last column folds in the range offsets (Y-16/255, U-128/255, V-128/255),
 * so shaders never subtract by hand.
 *
 * Coefficients per the frame's matrix (player_frame_color): BT.601, BT.709 or
 * BT.2020 (Kr 0.2627, Kb 0.0593). Untagged sources were already mapped by the
 * core by height — SD BT.601, HD and above BT.709 — as most IP cameras are.
 */
inline void colorMatrixRows(const PlayerFrameColor &c, float out[16]) {
  static const float kBt2020Full[16] = {
      1.0f,  0.000000f,  1.474600f, -0.737300f,
      1.0f, -0.164553f, -0.571353f,  0.367953f,
      1.0f,  1.881400f,  0.000000f, -0.940700f,
      0.0f,  0.0f,       0.0f,       1.0f};
  static const float kBt709Full[16] = {
      1.0f,  0.000000f,  1.574800f, -0.787400f,
      1.0f, -0.187324f, -0.468124f,  0.327724f,
      1.0f,  1.855600f,  0.000000f, -0.927800f,
      0.0f,  0.0f,       0.0f,       1.0f};
  static const float kBt601Full[16] = {
      1.0f,  0.000000f,  1.402000f, -0.701000f,
      1.0f, -0.344136f, -0.714136f,  0.529136f,
      1.0f,  1.772000f,  0.000000f, -0.886000f,
      0.0f,  0.0f,       0.0f,       1.0f};
  static const float kBt2020Limited[16] = {
      1.164383f,  0.000000f,  1.678674f, -0.915688f,
      1.164383f, -0.187326f, -0.650424f,  0.347458f,
      1.164383f,  2.141772f,  0.000000f, -1.148145f,
      0.0f,       0.0f,       0.0f,       1.0f};
  static const float kBt709Limited[16] = {
      1.164383f,  0.000000f,  1.792741f, -0.972945f,
      1.164383f, -0.213249f, -0.532909f,  0.301483f,
      1.164383f,  2.112402f,  0.000000f, -1.133402f,
      0.0f,       0.0f,       0.0f,       1.0f};
  /* BT.601 limited — the most common default of SD cameras */
  static const float kBt601Limited[16] = {
      1.164383f,  0.000000f,  1.596027f, -0.874202f,
      1.164383f, -0.391762f, -0.812968f,  0.531668f,
      1.164383f,  2.017232f,  0.000000f, -1.085631f,
      0.0f,       0.0f,       0.0f,       1.0f};

  const bool full = c.range == PLAYER_RANGE_FULL;
  const float *m;
  switch (c.matrix) {
  case PLAYER_MATRIX_BT2020: m = full ? kBt2020Full : kBt2020Limited; break;
  case PLAYER_MATRIX_BT709:  m = full ? kBt709Full : kBt709Limited; break;
  default:                   m = full ? kBt601Full : kBt601Limited; break;
  }
  std::memcpy(out, m, sizeof(float) * 16);
}
