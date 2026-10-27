// NV12 slice -> BGRA render target (Nv12Shader, plugin/render/nv12shader.cpp).
//
// Compiled at build time by fxc (plugin/CMakeLists.txt) into
// generated/nv12_present_vs.h (g_nv12_present_vs) and nv12_present_ps.h
// (g_nv12_present_ps): no d3dcompiler_47.dll at run time.
//
// Inputs: one decoder array slice, viewed as Texture2DArray with ArraySize 1
// (the per-slice SRV), so the array index sampled is always 0.
//   texY : R8 view of the luma plane       (DXGI_FORMAT_R8_UNORM)
//   texC : R8G8 view of the chroma plane   (DXGI_FORMAT_R8G8_UNORM)

Texture2DArray<float>  texY : register(t0);
Texture2DArray<float2> texC : register(t1);
SamplerState           smp  : register(s0); // linear, clamp

cbuffer CB : register(b0) {
  // makeColorMatrix: R,G,B,1 = mul(yuvToRgb, float4(Y,U,V,1)). Default
  // column_major packing, so QMatrix4x4::constData() (column-major) uploads as is.
  float4x4 yuvToRgb;
  float4   srcRect;  // uv x,y,w,h inside the texture (picture/zoom region)
  float4   uvClampY; // luma uv bounds (min.xy, max.zw), half a texel inside the real picture
  float4   uvClampC; // chroma uv bounds, likewise
  float2   texel;    // one source luma texel in uv (1/width, 1/height of the texture); unused by the shader since fix round 1, kept for the CB layout
  int      taps;     // 1: one sample; 2: two samples ±1/4 output pixel on the diagonal
};

struct VO {
  float4 pos : SV_Position;
  float2 uv  : TEXCOORD0; // 0..1 over the render target
};

// Full-screen triangle from SV_VertexID: no vertex/index buffer, no input layout.
VO vs(uint id : SV_VertexID) {
  VO o;
  float2 t = float2((id << 1) & 2, id & 2);
  o.pos = float4(t * float2(2, -2) + float2(-1, 1), 0, 1);
  o.uv  = t;
  return o;
}

// Every uv is clamped before sampling: the decoder texture is padded (e.g.
// 1088 rows for 1080p) and the linear filter must never reach that padding.
float3 yuv(float2 uv) {
  float  y = texY.Sample(smp, float3(clamp(uv, uvClampY.xy, uvClampY.zw), 0));
  float2 c = texC.Sample(smp, float3(clamp(uv, uvClampC.xy, uvClampC.zw), 0));
  return float3(y, c);
}

float4 ps(VO i) : SV_Target {
  float2 uv = srcRect.xy + i.uv * srcRect.zw;
  // One output pixel in uv, per axis (derivatives taken outside the branch).
  // taps 2: two bilinear samples a quarter OUTPUT pixel either side of the
  // centre, along the diagonal (player-sample's measured filter): each tap
  // already averages 2x2 texels, the diagonal pair spreads the footprint over
  // both axes at half the reads of a 4-tap box.
  float2 offset = 0.25 * fwidth(uv);
  float3 c;
  [branch] if (taps >= 2) { // uniform: taps comes from the constant buffer
    c = 0.5 * (yuv(uv - offset) + yuv(uv + offset));
  } else {
    c = yuv(uv);
  }
  float3 rgb = saturate(mul(yuvToRgb, float4(c, 1)).rgb);
  return float4(rgb, 1);
}
