#version 450
#extension GL_GOOGLE_include_directive : require
#extension GL_EXT_nonuniform_qualifier : require
#extension GL_EXT_samplerless_texture_functions : require

layout(constant_id = 0) const bool composite = false;
layout(constant_id = 1) const bool linearColor = false;
layout(constant_id = 2) const uint algorithm = 0;
layout(set = 0, binding = 0) uniform texture2D scene;
layout(set = 0, binding = 1) uniform texture2D depthImage;
layout(set = 0, binding = 2) uniform texture2D obscurance;
layout(push_constant) uniform Parameters {
  vec4 projection; // x scale, y scale, depth slope, depth intercept
  vec2 viewportDepth; // minimum, range
  ivec2 size;
};
layout(location = 0) out vec4 color;
#include "tra_ao_disk.glsl"

float readDepth(ivec2 pixel) {
  return texelFetch(depthImage, clamp(pixel, ivec2(0), size - 1), 0).r;
}

float viewDepth(float depth) {
  float clipDepth = (depth - viewportDepth.x) / viewportDepth.y;
  float divisor = min(clipDepth - projection.z, -0.000001);
  return projection.w / divisor;
}

vec3 viewPosition(ivec2 pixel, float depth) {
  vec2 uv = (vec2(pixel) + 0.5) / vec2(size);
  vec2 ndc = vec2(2.0, -2.0) * uv + vec2(-1.0, 1.0);
  float z = viewDepth(depth);
  return vec3(ndc / projection.xy, 1.0) * z;
}

bool sampleDelta(ivec2 pixel, vec3 origin, out vec3 delta) {
  if (any(lessThan(pixel, ivec2(0))) || any(greaterThanEqual(pixel, size)))
    return false;
  float depth = readDepth(pixel);
  if (depth >= 0.99999)
    return false;
  delta = viewPosition(pixel, depth) - origin;
  return true;
}

// The reference ASSAO and CACAO kernels use the same disk, paired taps,
// quadratic distance falloff and depth-based halo rejection.
float diskObscurance(ivec2 pixel, vec3 origin, vec3 normal, mat2 rotation,
                     float pixelRadius, float radius, bool adaptive) {
  float sum = 0.0;
  float total = 0.0;
  float maxHit = 0.0;
  int taps = adaptive ? 5 : 12;
  for (int i = 0; i < taps; i++) {
    ivec2 offset = ivec2(round(rotation * aoDisk[i].xy * pixelRadius));
    for (int side = -1; side <= 1; side += 2) {
      vec3 delta;
      if (!sampleDelta(pixel + side * offset, origin, delta))
        continue;
      float lengthSq = dot(delta, delta);
      float falloff = clamp(1.0 - lengthSq / (radius * radius), 0.0, 1.0);
      float hit = max(0.0, dot(normal, delta) * inversesqrt(max(lengthSq, 0.000001)) - 0.065) * falloff;
      float weight = aoDisk[i].z * mix(0.4, 1.0, clamp(2.0 + min(0.0, delta.z) / radius, 0.0, 1.0));
      sum += hit * weight;
      total += weight;
      maxHit = max(maxHit, hit);
    }
    // The compact CACAO port uses local base-pass importance rather than
    // allocating a separate importance map and global load counter.
    if (adaptive && i == 4) {
      float importance = clamp(3.0 * maxHit + 5.0 * sum / max(total, 0.001), 0.0, 1.0);
      taps = 8 + int(round(24.0 * importance));
    }
  }
  float obscurance = sum / max(total, 0.001);
  return pow(clamp(1.0 - 1.8 * obscurance, 0.35, 1.0), 1.45);
}

// Standard GTAO integrates cosine-weighted visibility over two horizons
// per slice, projected onto the plane formed by the view and screen axes.
float integrateArc(float h, float n) {
  return 0.25 * (cos(n) - cos(2.0 * h - n) + 2.0 * h * sin(n));
}

float groundTruthAo(ivec2 pixel, vec3 origin, vec3 normal, mat2 rotation,
                    float pixelRadius, float radius) {
  vec3 view = normalize(-origin);
  float visibility = 0.0;
  for (int slice = 0; slice < 4; slice++) {
    float angle = float(slice) * 0.78539816;
    vec2 direction = rotation * vec2(cos(angle), sin(angle));
    vec3 screen = vec3(direction.x / projection.x, -direction.y / projection.y, 0.0);
    vec3 tangent = normalize(screen - view * dot(screen, view));
    vec3 sliceNormal = cross(tangent, view);
    vec3 projectedNormal = normal - sliceNormal * dot(sliceNormal, normal);
    float n = clamp(atan(dot(projectedNormal, tangent), dot(projectedNormal, view)), -1.5707963, 1.5707963);
    vec2 horizon = vec2(-1.0);
    for (int i = 0; i < 2; i++) {
      float side = i == 0 ? 1.0 : -1.0;
      for (int step = 1; step <= 6; step++) {
        float spread = float(step * step) / 36.0;
        ivec2 offset = ivec2(round(side * direction * max(2.0, pixelRadius * spread)));
        vec3 delta;
        if (!sampleDelta(pixel + offset, origin, delta))
          continue;
        float distanceToSample = length(delta);
        float fade = 1.0 - smoothstep(0.35 * radius, radius, distanceToSample);
        float cosine = dot(view, delta) / max(distanceToSample, 0.0001);
        horizon[i] = max(horizon[i], mix(-1.0, cosine, fade));
      }
    }
    vec2 h = acos(clamp(horizon, -1.0, 1.0)) * vec2(1.0, -1.0);
    h = n + clamp(h - n, -1.5707963, 1.5707963);
    visibility += length(projectedNormal) * (integrateArc(h.x, n) + integrateArc(h.y, n));
  }
  return clamp(visibility * 0.25, 0.35, 1.0);
}

float evaluate(ivec2 pixel, float depth) {
  if (depth >= 0.99999)
    return 1.0;
  vec3 origin = viewPosition(pixel, depth);
  vec3 left = origin - viewPosition(pixel - ivec2(1, 0), readDepth(pixel - ivec2(1, 0)));
  vec3 right = viewPosition(pixel + ivec2(1, 0), readDepth(pixel + ivec2(1, 0))) - origin;
  vec3 top = origin - viewPosition(pixel - ivec2(0, 1), readDepth(pixel - ivec2(0, 1)));
  vec3 bottom = viewPosition(pixel + ivec2(0, 1), readDepth(pixel + ivec2(0, 1))) - origin;
  vec3 normal = cross(abs(left.z) < abs(right.z) ? left : right,
                     abs(top.z) < abs(bottom.z) ? top : bottom);
  float normalLength = length(normal);
  if (normalLength <= 0.000001)
    return 1.0;
  normal /= normalLength;

  float angle = 0.78539816 * float((pixel.x ^ pixel.y) & 3) * 0.25;
  mat2 rotation = mat2(cos(angle), sin(angle), -sin(angle), cos(angle));
  float pixelRadius = clamp(float(size.y) * 0.037, 12.0, 44.0);
  float radius = origin.z * pixelRadius * 2.0 / (float(size.y) * projection.y);
  if (algorithm == 1 || algorithm == 2)
    return diskObscurance(pixel, origin, normal, rotation, pixelRadius, radius, algorithm == 1);
  if (algorithm == 3)
    return groundTruthAo(pixel, origin, normal, rotation, pixelRadius, radius);
  float blocked = 0.0;
  const vec2 directions[8] = vec2[8](
    vec2(1, 0), vec2(0.707, 0.707), vec2(0, 1), vec2(-0.707, 0.707),
    vec2(-1, 0), vec2(-0.707, -0.707), vec2(0, -1), vec2(0.707, -0.707));
  for (int i = 0; i < 8; i++) {
    float directional = 0.0;
    for (int ring = 1; ring <= 3; ring++) {
      float spread = float(ring * ring) / 9.0;
      ivec2 samplePixel = pixel + ivec2(round(rotation * directions[i] * pixelRadius * spread));
      if (any(lessThan(samplePixel, ivec2(0))) || any(greaterThanEqual(samplePixel, size)))
        continue;
      float sampleDepth = readDepth(samplePixel);
      if (sampleDepth >= 0.99999)
        continue;
      vec3 delta = viewPosition(samplePixel, sampleDepth) - origin;
      float distanceToSample = length(delta);
      float elevation = dot(normal, delta) / max(distanceToSample, 0.0001);
      float weight = max(0.0, 1.0 - distanceToSample / max(radius, 0.0001));
      directional = max(directional, max(0.0, elevation - 0.07) * weight);
    }
    blocked += directional;
  }
  return 1.0 - clamp(blocked * 0.21, 0.0, 0.65);
}

void main() {
  ivec2 pixel = ivec2(gl_FragCoord.xy);
  if (!composite) {
    pixel = min(2 * pixel + 1, size - 1);
    float depth = readDepth(pixel);
    color = vec4(evaluate(pixel, depth), depth, 0.0, 1.0);
    return;
  }

  color = texelFetch(scene, pixel, 0);
  float depth = readDepth(pixel);
  if (depth >= 0.99999)
    return;
  float z = viewDepth(depth);
  ivec2 halfSize = textureSize(obscurance, 0);
  ivec2 base = ivec2(floor((vec2(pixel) - 1.0) * 0.5));
  float average = 0.0;
  float weights = 0.0;
  for (int y = 0; y < 2; y++) {
    for (int x = 0; x < 2; x++) {
      ivec2 p = clamp(base + ivec2(x, y), ivec2(0), halfSize - 1);
      vec2 sampleAo = texelFetch(obscurance, p, 0).rg;
      float relativeDifference = abs(viewDepth(sampleAo.y) - z) / max(z, 0.0001);
      float weight = max(0.0, 1.0 - 44.0 * relativeDifference);
      average += sampleAo.x * weight;
      weights += weight;
    }
  }
  if (weights > 0.01) {
    float visibility = average / weights;
    color.rgb *= linearColor ? visibility : sqrt(visibility);
  }
}
