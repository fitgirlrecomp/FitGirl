#version 450
// Test vertex shader: three vertices from push constants (positions and two attribute vec4s).
layout(push_constant) uniform P { vec4 pos[3]; vec4 a0[3]; vec4 a1[3]; } p;
layout(location = 0) out vec4 o0;
layout(location = 1) out vec4 o1;
void main() {
    int i = gl_VertexIndex;
    gl_Position = p.pos[i];
    o0 = p.a0[i];
    o1 = p.a1[i];
}
