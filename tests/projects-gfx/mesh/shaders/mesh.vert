#version 450
layout(location=0) in uvec3 vertex;
layout(binding=0) uniform Scene { float scale; };
layout(binding=2, std430) readonly buffer Positions { float x[]; };
layout(push_constant) uniform Mode { uint cube; };
layout(location=0) out vec2 uv;
void main() {
    uv = vec2(vertex.xy);
    vec3 p = vec3(vertex) - 0.5;
    if (cube != 0) {
        p.xz = mat2(0.8, 0.6, -0.6, 0.8) * p.xz;
        gl_Position = vec4(p.x * scale + x[gl_InstanceIndex], p.y, p.z * 0.5 + 0.5, 1);
    } else {
        gl_Position = vec4(p.xy, 0.5, 1);
    }
}
