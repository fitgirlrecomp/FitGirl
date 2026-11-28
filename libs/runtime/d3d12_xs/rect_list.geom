#version 450
// Rectangle list emulation (AMD RECTLIST: three vertices v0, v1, v2 are three corners of a
// rectangle, v1 being the corner between v0 and v2; the fourth is v3 = v0 + v2 - v1, and every
// vertex output is interpolated linearly over the rectangle). One input triangle (v0, v1, v2) is
// emitted as the strip v1, v0, v2, v3 = triangles (v1, v0, v2) and (v0, v2, v3), which cover the
// parallelogram exactly. Built once per count NP (1..8) of vec4 vertex outputs at locations
// 0..NP-1 (the vertex shader's parameters); flat (provoking vertex) attributes are not supported.
layout(triangles) in;
layout(triangle_strip, max_vertices = 4) out;
#if NP > 0
layout(location = 0) in vec4 vin0[3];
layout(location = 0) out vec4 vout0;
#endif
#if NP > 1
layout(location = 1) in vec4 vin1[3];
layout(location = 1) out vec4 vout1;
#endif
#if NP > 2
layout(location = 2) in vec4 vin2[3];
layout(location = 2) out vec4 vout2;
#endif
#if NP > 3
layout(location = 3) in vec4 vin3[3];
layout(location = 3) out vec4 vout3;
#endif
#if NP > 4
layout(location = 4) in vec4 vin4[3];
layout(location = 4) out vec4 vout4;
#endif
#if NP > 5
layout(location = 5) in vec4 vin5[3];
layout(location = 5) out vec4 vout5;
#endif
#if NP > 6
layout(location = 6) in vec4 vin6[3];
layout(location = 6) out vec4 vout6;
#endif
#if NP > 7
layout(location = 7) in vec4 vin7[3];
layout(location = 7) out vec4 vout7;
#endif
void emit(int a, int b, int c, bool fourth) {
    gl_Position = fourth ? gl_in[a].gl_Position + gl_in[c].gl_Position - gl_in[b].gl_Position
                         : gl_in[a].gl_Position;
#if NP > 0
    vout0 = fourth ? vin0[a] + vin0[c] - vin0[b] : vin0[a];
#endif
#if NP > 1
    vout1 = fourth ? vin1[a] + vin1[c] - vin1[b] : vin1[a];
#endif
#if NP > 2
    vout2 = fourth ? vin2[a] + vin2[c] - vin2[b] : vin2[a];
#endif
#if NP > 3
    vout3 = fourth ? vin3[a] + vin3[c] - vin3[b] : vin3[a];
#endif
#if NP > 4
    vout4 = fourth ? vin4[a] + vin4[c] - vin4[b] : vin4[a];
#endif
#if NP > 5
    vout5 = fourth ? vin5[a] + vin5[c] - vin5[b] : vin5[a];
#endif
#if NP > 6
    vout6 = fourth ? vin6[a] + vin6[c] - vin6[b] : vin6[a];
#endif
#if NP > 7
    vout7 = fourth ? vin7[a] + vin7[c] - vin7[b] : vin7[a];
#endif
    EmitVertex();
}
void main() {
    emit(1, 0, 2, false);
    emit(0, 0, 0, false);
    emit(2, 0, 0, false);
    emit(0, 1, 2, true);
    EndPrimitive();
}
