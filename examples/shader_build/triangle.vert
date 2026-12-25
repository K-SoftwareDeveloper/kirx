#version 450
#extension GL_GOOGLE_include_directive : require
#include "scale.glsl"
void main() {
    vec2 p[3] = vec2[](vec2(0,-1), vec2(1,1), vec2(-1,1));
    gl_Position = vec4(p[gl_VertexIndex] * SCALE, 0, 1);
}
