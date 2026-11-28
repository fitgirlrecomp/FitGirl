#version 460
layout(set=0,binding=0) uniform texture2D image;
layout(set=0,binding=1) uniform sampler image_sampler;
layout(location=0) in vec2 uv;
layout(location=0) out vec4 color;
layout(push_constant) uniform Parameters { vec4 tint; float depth; } p;
void main() { color=texture(sampler2D(image,image_sampler),uv)*p.tint; }
