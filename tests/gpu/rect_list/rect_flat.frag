#version 450
// Flat reads through the rect list emulation: location 1 read flat, and its flat copy at 17 (what
// the translator emits for an attribute read both flat and interpolated). Both must be v0's value
// over the whole rectangle, the fourth-corner triangle included.
layout(location = 0) in vec4 i0;
layout(location = 1) flat in vec4 i1;
layout(location = 17) flat in vec4 c1;
layout(location = 0) out vec4 color;
void main() { color = vec4(i0.x, i1.x, c1.y, 1.0); }
