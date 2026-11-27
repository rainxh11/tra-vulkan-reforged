#version 450

layout(location = 0) in vec2 in_pos;
layout(location = 1) in vec2 in_uv;
layout(location = 2) in uint in_color;

layout(location = 0) out vec2 v_uv;
layout(location = 1) out vec4 v_color;

layout(push_constant) uniform Push {
  vec2 scale;
  vec2 translate;
};

void main() {
  v_uv = in_uv;
  v_color = unpackUnorm4x8(in_color);
  gl_Position = vec4(in_pos * scale + translate, 0.0, 1.0);
}
