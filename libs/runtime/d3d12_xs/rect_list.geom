#version 450
// Rectangle list emulation (AMD RECTLIST: three vertices v0, v1, v2 are three corners of a
// rectangle, v1 being the corner between v0 and v2; the fourth is v3 = v0 + v2 - v1, and every
// vertex output is interpolated linearly over the rectangle). One input triangle (v0, v1, v2) is
// emitted as two separate triangles (v0, v1, v2) and (v0, v2, v3), which cover the parallelogram
// exactly. Built once per count NP (1..8) of vec4 vertex outputs at locations 0..NP-1 (the vertex
// shader's parameters).
//
// Flat attributes (v_interp_mov P0 in the title's pixel shaders): both triangles start at v0, so
// v0 is the provoking vertex of every fragment of the rectangle (Vulkan's default first-vertex
// provoking mode). That the console's rect list takes its flat values from v0 is a HYPOTHESIS
// (the AMD guides do not state it); the title's UI color transforms carry the same value on all
// three vertices, where the choice does not matter.
// A pixel shader that reads attribute n both flat and interpolated reads its flat copy at location
// 16 + n (translator ABI 12). The copy holds the same value as location n, so it is written here
// from input n for every n < NP; copies the pixel shader does not read are unused outputs.
layout(triangles) in;
layout(triangle_strip, max_vertices = 6) out;
#define PARAM(n)                                                                                   \
    layout(location = n) in vec4 vin##n[3];                                                       \
    layout(location = n) out vec4 vout##n;                                                        \
    layout(location = 16 + n) out vec4 vcopy##n;
#define EMIT(n)                                                                                    \
    vout##n = fourth ? vin##n[0] + vin##n[2] - vin##n[1] : vin##n[i];                             \
    vcopy##n = vout##n;
#if NP > 0
PARAM(0)
#endif
#if NP > 1
PARAM(1)
#endif
#if NP > 2
PARAM(2)
#endif
#if NP > 3
PARAM(3)
#endif
#if NP > 4
PARAM(4)
#endif
#if NP > 5
PARAM(5)
#endif
#if NP > 6
PARAM(6)
#endif
#if NP > 7
PARAM(7)
#endif
// Input vertex i, or the fourth corner v0 + v2 - v1.
void emit(int i, bool fourth) {
    gl_Position = fourth ? gl_in[0].gl_Position + gl_in[2].gl_Position - gl_in[1].gl_Position
                         : gl_in[i].gl_Position;
#if NP > 0
    EMIT(0)
#endif
#if NP > 1
    EMIT(1)
#endif
#if NP > 2
    EMIT(2)
#endif
#if NP > 3
    EMIT(3)
#endif
#if NP > 4
    EMIT(4)
#endif
#if NP > 5
    EMIT(5)
#endif
#if NP > 6
    EMIT(6)
#endif
#if NP > 7
    EMIT(7)
#endif
    EmitVertex();
}
void main() {
    emit(0, false);
    emit(1, false);
    emit(2, false);
    EndPrimitive();
    emit(0, false);
    emit(2, false);
    emit(0, true);
    EndPrimitive();
}
