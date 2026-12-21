#version 450
layout(binding=1) uniform sampler2D image;
layout(location=0) in vec2 uv;
layout(location=0) out vec4 color;
void main() {
    color = gl_FragCoord.z > 0.55 ? vec4(1,0,0,1) : textureLod(image, uv, 1.0);
}
