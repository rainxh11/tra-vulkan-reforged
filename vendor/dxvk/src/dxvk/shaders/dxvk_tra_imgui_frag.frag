#version 450

#extension GL_EXT_nonuniform_qualifier : require

layout(set = 0, binding = 0) uniform sampler s_samplers[];
layout(set = 1, binding = 0) uniform texture2D s_font;

layout(location = 0) in vec2 v_uv;
layout(location = 1) in vec4 v_color;
layout(location = 0) out vec4 o_color;

layout(push_constant) uniform Push {
  vec2 scale;
  vec2 translate;
  uint sampler_idx;
};

void main() {
  vec4 texel = texture(sampler2D(s_font, s_samplers[sampler_idx]), v_uv);
  o_color = vec4(texel.rgb, texel.a) * v_color;
}
