#version 440

layout(location = 0) in vec2 vTexCoord;
layout(location = 0) out vec4 fragColor;

layout(std140, binding = 0) uniform buf {
    mat4  qt_Matrix;
    mat4  colorMatrix;
    float qt_Opacity;
} ubuf;

layout(binding = 1) uniform sampler2D frameTexture;

void main() {
    fragColor = texture(frameTexture, vTexCoord) * ubuf.qt_Opacity;
}
