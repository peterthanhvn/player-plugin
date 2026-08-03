#version 440

layout(location = 0) in vec2 vTexCoord;
layout(location = 0) out vec4 fragColor;

layout(std140, binding = 0) uniform buf {
    mat4  qt_Matrix;
    mat4  colorMatrix;
    float qt_Opacity;
} ubuf;

layout(binding = 1) uniform sampler2D planeY;
layout(binding = 2) uniform sampler2D planeUV;

void main() {
    float y  = texture(planeY, vTexCoord).r;
    // NV12 để U và V xen kẽ trong một plane RG8: .r là U, .g là V.
    vec2  uv = texture(planeUV, vTexCoord).rg;

    vec4 rgb = ubuf.colorMatrix * vec4(y, uv.x, uv.y, 1.0);
    fragColor = vec4(clamp(rgb.rgb, 0.0, 1.0), 1.0) * ubuf.qt_Opacity;
}
