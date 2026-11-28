#version 460
layout(location=0) in vec2 position;
layout(location=1) in vec2 texcoord;
layout(location=0) out vec2 uv;
layout(push_constant) uniform Parameters { vec4 tint; float depth; } p;
void main() { gl_Position=vec4(position,p.depth,1.0); uv=texcoord; }
