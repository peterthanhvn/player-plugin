#version 440

layout(location = 0) in vec2 vTexCoord;
layout(location = 0) out vec4 fragColor;

layout(std140, binding = 0) uniform buf {
    mat4  qt_Matrix;
    mat4  colorMatrix;
    float qt_Opacity;
} ubuf;

layout(binding = 1) uniform sampler2D planeY;
layout(binding = 2) uniform sampler2D planeU;
layout(binding = 3) uniform sampler2D planeV;

void main() {
    float y = texture(planeY, vTexCoord).r;
    float u = texture(planeU, vTexCoord).r;
    float v = texture(planeV, vTexCoord).r;

    // colorMatrix gói cả hệ số YUV->RGB lẫn phần bù dải màu (xem yuvmaterial.cpp)
    vec4 rgb = ubuf.colorMatrix * vec4(y, u, v, 1.0);
    fragColor = vec4(clamp(rgb.rgb, 0.0, 1.0), 1.0) * ubuf.qt_Opacity;
}
