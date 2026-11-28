#version 450
layout(location = 0) in vec4 i0;
layout(location = 1) in vec4 i1;
layout(location = 0) out vec4 color;
void main() { color = vec4(i0.x, i0.y, i1.x, 1.0); }
