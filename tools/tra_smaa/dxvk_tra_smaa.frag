#version 450
#extension GL_GOOGLE_include_directive : require
#extension GL_EXT_nonuniform_qualifier : require

layout(constant_id = 0) const uint passIndex = 0;
layout(set = 0, binding = 0) uniform sampler samplers[];
layout(set = 1, binding = 0) uniform texture2D inputImage;
layout(set = 1, binding = 1) uniform texture2D blendImage;
layout(set = 1, binding = 2) uniform texture2D areaImage;
layout(set = 1, binding = 3) uniform texture2D searchImage;
layout(push_constant) uniform Parameters {
  vec4 metrics;
  uint samplerIndex;
};
layout(location = 0) out vec4 color;

#define SMAA_GLSL_4
#define SMAA_PRESET_ULTRA
#define SMAA_RT_METRICS metrics
#define SMAA_SEPARATE_SAMPLER samplers[samplerIndex]
#include "smaa/SMAA.hlsl"

void main() {
  vec2 uv = gl_FragCoord.xy * metrics.xy;
  vec4 offsets[3];
  if (passIndex == 0) {
    SMAAEdgeDetectionVS(uv, offsets);
    color = vec4(SMAAColorEdgeDetectionPS(uv, offsets, inputImage), 0.0, 0.0);
  } else if (passIndex == 1) {
    vec2 pixel;
    SMAABlendingWeightCalculationVS(uv, pixel, offsets);
    color = SMAABlendingWeightCalculationPS(uv, pixel, offsets, inputImage,
      areaImage, searchImage, vec4(0.0));
  } else {
    SMAANeighborhoodBlendingVS(uv, offsets[0]);
    color = SMAANeighborhoodBlendingPS(uv, offsets[0], inputImage, blendImage);
  }
}
