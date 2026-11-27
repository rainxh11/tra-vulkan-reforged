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
  mat4 sceneFromClip;
  int rayStep;
  int rayDiagnostic;
  uint useFidelityFxGi;
  // Padding to match the C++ TraAoParameters layout: pathFrame at 108,
  // linearColor at 112, so mirrorShow lands on 116 like its C++ field.
  int _padPathFrame;
  int _padLinearColor;
  int mirrorMode;
  uint mirrorAvailable;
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

#include "tra_rt_surface.glsl"

// Game lights captured from D3D9 state, transformed to ray scene space once
// per present. Missing when the game has no lights for the frame.
struct TraGamePoint {
  vec4 pos_range;    // xyz, w = range (huge when infinite)
  vec4 dir_cos;      // xyz spot direction, w = outer cone cosine
  vec4 color_fall;   // rgb, w = spot falloff exponent
  vec4 atten_spot;   // xyz D3D attenuation, w = 1 for spot else 0
};
layout(set = 0, binding = 10, std430) readonly buffer GameLights {
  vec4 glSunDir;     // xyz
  vec4 glSunColor;   // rgb, w = hasSun
  vec4 glAmbient;    // rgb, w = lighting enabled
  vec4 glCounts;     // x = point count
  TraGamePoint glPoints[7];
};

vec3 gameSunDir() {
  return glSunColor.w > 0.5 ? normalize(glSunDir.xyz) : rtSun;
}

vec3 gameSunColor() {
  return glSunColor.w > 0.5 ? glSunColor.rgb : vec3(1.15, 1.08, 0.94);
}

vec3 gameAmbient(vec3 baked) {
  vec3 total = baked + glAmbient.rgb;
  return min(total, vec3(4.0));
}

// Analytic point/spot direct term. Matches fixed-function semantics, so
// like the original renderer it is not shadow-tested by the ray tracer.
vec3 gamePointLight(RtSurface surface, vec3 hit) {
  vec3 direct = vec3(0.0);
  uint count = min(uint(glCounts.x), 7u);
  for (uint i = 0u; i < count; i++) {
    vec3 delta = glPoints[i].pos_range.xyz - hit;
    float distance = length(delta);
    if (distance >= glPoints[i].pos_range.w || distance < 0.001)
      continue;
    vec3 toLight = delta / distance;
    float atten = 1.0 / max(glPoints[i].atten_spot.x +
      glPoints[i].atten_spot.y * distance +
      glPoints[i].atten_spot.z * distance * distance, 0.001);
    float spot = 1.0;
    if (glPoints[i].atten_spot.w > 0.5) {
      float cone = dot(-toLight, glPoints[i].dir_cos.xyz);
      float t = clamp((cone - glPoints[i].dir_cos.w) /
        max(1.0 - glPoints[i].dir_cos.w, 0.001), 0.0, 1.0);
      spot = pow(t, max(glPoints[i].color_fall.w, 0.0));
    }
    direct += glPoints[i].color_fall.rgb * min(atten, 8.0) * spot *
      max(dot(surface.normal, toLight), 0.0);
  }
  return direct;
}

#include "tra_rt_visibility.glsl"
#include "tra_rt_radeon.glsl"
#include "tra_rt_path_data.glsl"
layout(set = 0, binding = 4, std430) readonly buffer FilteredPathLight {
  TraPathHistory pathLight[];
};
layout(set = 0, binding = 8, std430) readonly buffer LiveGi { uint giWords[]; };
layout(set = 0, binding = 9, std430) readonly buffer RawPath { TraPathState pathSamples[]; };
// Mirror-tag mask: stencil aspect of the scene depth (0x80 = water-like
// draw tagged at draw time). Falls back to a 1x1 zero dummy view.
layout(set = 0, binding = 11) uniform usampler2D mirrorTag;
layout(set = 0, binding = 12, std430) readonly buffer MirrorPlane {
  vec4 waterPlane;
  uvec4 waterCounts;
  vec4 waterTriangles[];
};

bool mirrorSurface(ivec2 pixel, out RtSurface surface) {
  if (mirrorMode == -2 || mirrorAvailable == 0u || dot(waterPlane.xyz, waterPlane.xyz) < 0.5)
    return false;
  vec3 eye = rtPosition(pixel, viewportDepth.x);
  vec3 direction = normalize(rtPosition(pixel, viewportDepth.x + viewportDepth.y * 0.5) - eye);
  float denominator = dot(waterPlane.xyz, direction);
  if (abs(denominator) < 1e-5) return false;
  float distanceToPlane = -(dot(waterPlane.xyz, eye) + waterPlane.w) / denominator;
  if (distanceToPlane <= 0.0) return false;
  vec3 point = eye + direction * distanceToPlane;
  float opaqueDepth = readDepth(pixel);
  if (opaqueDepth < 0.99999 && dot(rtPosition(pixel, opaqueDepth) - eye, direction) + 1.0 < distanceToPlane)
    return false;
  bool covered = false;
  for (uint i=0u; i<waterCounts.x; ++i) {
    vec3 a=waterTriangles[i*3u].xyz;
    vec3 b=waterTriangles[i*3u+1u].xyz;
    vec3 c=waterTriangles[i*3u+2u].xyz;
    if (abs(dot(cross(b-a,c-a),waterPlane.xyz)) < 0.0001) continue;
    vec3 edges=vec3(dot(cross(b-a,point-a),waterPlane.xyz),
                    dot(cross(c-b,point-b),waterPlane.xyz),
                    dot(cross(a-c,point-c),waterPlane.xyz));
    if (all(greaterThanEqual(edges,vec3(-0.01))) || all(lessThanEqual(edges,vec3(0.01)))) {
      covered=true;
      break;
    }
  }
  if (!covered) return false;
  vec3 normal = denominator > 0.0 ? -waterPlane.xyz : waterPlane.xyz;
  surface = RtSurface(eye + direction * distanceToPlane, normal, -direction, 1.0, 0.5, 550.0);
  return true;
}

// Coverage survives the game's subsequent stencil clears and respects opaque depth.
bool isMirrorPixel(ivec2 pixel) {
  RtSurface surface;
  return mirrorSurface(pixel, surface);
}

// All vectors passed to the BVH must be in ray scene coordinates.
vec3 mirrorDirection(RtSurface surface) {
  return reflect(-surface.toEye, surface.normal);
}

// Geometry hits outside the current color image have no material sample yet.
// Keep the game's reflection there instead of substituting black.
bool mirrorHitColor(vec3 hit, out vec3 radiance) {
  vec4 clip = inverse(sceneFromClip) * vec4(hit, 1.0);
  if (clip.w <= 0.0) return false;
  vec2 uv = clip.xy / clip.w * vec2(0.5, -0.5) + 0.5;
  if (any(lessThan(uv, vec2(0.0))) || any(greaterThanEqual(uv, vec2(1.0))))
    return false;
  ivec2 sourcePixel = ivec2(uv * vec2(size));
  float sourceDepth = readDepth(sourcePixel);
  if (sourceDepth >= 0.99999 || distance(rtPosition(sourcePixel, sourceDepth), hit) > 64.0)
    return false;
  vec3 sampleColor = texelFetch(scene, sourcePixel, 0).rgb;
  radiance = linearColor ? sampleColor : sampleColor * sampleColor;
  return true;
}

vec3 applyMirror(ivec2 pixel, float depth, vec3 base) {
  RtSurface surface;
  if (!mirrorSurface(pixel, surface))
    return base;
  vec3 direction = mirrorDirection(surface);
  vec3 origin = surface.world + surface.normal * surface.bias;
  uint triangle;
  vec2 barycentric;
  float t = rtTraceHit(origin, direction, surface.bias, 12000.0, triangle, barycentric);
  if (t >= 12000.0)
    return base;
  vec3 reflected;
  if (!mirrorHitColor(origin + direction * t, reflected))
    reflected = rtHitRadiance(triangle, barycentric);
  // Scene color is display encoded at this point, even for a linear output.
  vec3 displayReflection = sqrt(max(reflected, vec3(0.0)));
  float ndv = clamp(dot(surface.normal, surface.toEye), 0.0, 1.0);
  float fresnel = 0.02 + 0.98 * pow(1.0 - ndv, 5.0);
  return mix(base, displayReflection, fresnel);
}

vec3 readGi(uint offset) {
  return vec3(unpackHalf2x16(giWords[offset]), unpackHalf2x16(giWords[offset + 1u]).x);
}

vec4 giClipColumn(uint offset) {
  return uintBitsToFloat(uvec4(giWords[offset], giWords[offset + 1u],
    giWords[offset + 2u], giWords[offset + 3u]));
}

bool giSourcePixel(ivec2 pixel, float depth, uint count, out uint index) {
  index = uint(pixel.y * size.x + pixel.x);
  if (useFidelityFxGi == 1u)
    return (giWords[6u * count + index] >> 24u) == 255u;

  const uint offset = 7u * count;
  mat4 oldClip = mat4(giClipColumn(offset), giClipColumn(offset + 4u),
    giClipColumn(offset + 8u), giClipColumn(offset + 12u));
  vec4 clip = oldClip * vec4(rtPosition(pixel, depth), 1.0);
  if (!(clip.w > 0.0 && clip.z >= 0.0 && clip.z < clip.w))
    return false;
  vec3 ndc = clip.xyz / clip.w;
  vec2 uv = ndc.xy * vec2(0.5, -0.5) + 0.5;
  if (!all(greaterThanEqual(uv, vec2(0.0))) || !all(lessThan(uv, vec2(1.0))))
    return false;

  ivec2 source = ivec2(uv * vec2(size));
  index = uint(source.y * size.x + source.x);
  float historyDepth = uintBitsToFloat(giWords[5u * count + index]);
  vec4 historyNormal = unpackUnorm4x8(giWords[6u * count + index]);
  if (historyNormal.w < 1.0 || !(abs(historyDepth - ndc.z) < max(0.000002, (1.0 - ndc.z) * 0.01)))
    return false;

  RtSurface surface;
  return rtSurface(pixel, depth, surface) && dot(surface.normal, historyNormal.xyz * 2.0 - 1.0) > 0.85;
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
  // Mirror debug views. Gate: TRA_RT_MIRROR_TEST=show|trace|refl.
  // 1 = mask (white = stencil 0x80), 2 = reflect hit (green) / miss (red),
  // 3 = fetched reflection color (magenta = miss).
  if (composite && algorithm == 6 && mirrorMode == 1) {
    float tagged = isMirrorPixel(pixel) ? 1.0 : 0.0;
    color = vec4(mix(texelFetch(scene, pixel, 0).rgb * 0.2, vec3(1.0), tagged), 1.0);
    return;
  }
  if (composite && (mirrorMode == 2 || mirrorMode == 3 || mirrorMode == 4) && algorithm == 6) {
    float tagged = isMirrorPixel(pixel) ? 1.0 : 0.0;
    vec3 outc = texelFetch(scene, pixel, 0).rgb * 0.15;
    if (tagged > 0.0) {
      float depth = readDepth(pixel);
      RtSurface msurface;
      if (mirrorSurface(pixel, msurface)) {
        vec3 reflDir = mirrorDirection(msurface);
        float tbias = max(msurface.bias, 0.01);
        uint hitTriangle;
        vec2 hitBarycentric;
        float t = rtTraceHit(msurface.world + msurface.normal * tbias, reflDir, tbias, 12000.0, hitTriangle, hitBarycentric);
        if (t < 12000.0) {
          if (mirrorMode == 2) {
            outc = vec3(0.0, 1.0, 0.0);
          } else {
            vec3 hitPos = msurface.world + msurface.normal * tbias + reflDir * t;
            vec3 refl;
            if (mirrorMode == 4 || !mirrorHitColor(hitPos, refl))
              refl = rtHitRadiance(hitTriangle, hitBarycentric);
            outc = sqrt(max(refl, vec3(0.0)));
          }
        } else {
          outc = mirrorMode == 2 ? vec3(1.0, 0.0, 0.0) : vec3(1.0, 0.0, 1.0);
        }
      }
    }
    color = vec4(outc, 1.0);
    return;
  }
  if (!composite) {
    int stepSize = algorithm >= 4 ? rayStep : 2;
    ivec2 cell = pixel;
    pixel = min(stepSize * pixel + stepSize / 2, size - 1);
    float depth = readDepth(pixel);
    if (algorithm == 6) {
      int gridWidth = (size.x + rayStep - 1) / rayStep;
      TraPathHistory sampleLight = pathLight[cell.y * gridWidth + cell.x];
      color = vec4(sampleLight.radiance.rgb, sampleLight.world.w > 0.0 ? depth : -1.0);
      return;
    }
    vec3 lighting;
    if (algorithm == 5)
      lighting = radeonLighting(cell, pixel, depth);
    else if (algorithm == 4)
      lighting = rtLighting(pixel, depth);
    else
      lighting = vec3(evaluate(pixel, depth), 0.0, 0.0);
    color = vec4(lighting.x, depth, lighting.yz);
    return;
  }

  color = texelFetch(scene, pixel, 0);
  if (mirrorMode == -1) {
    if (linearColor) color.rgb *= color.rgb;
    return;
  }
  float depth = readDepth(pixel);
  if (depth >= 0.99999)
    return;
  float z = viewDepth(depth);
  ivec2 halfSize = textureSize(obscurance, 0);
  int stepSize = algorithm >= 4 ? rayStep : 2;
  vec2 sampleCoord = (vec2(pixel) - float(stepSize / 2)) / float(stepSize);
  ivec2 base = ivec2(floor(sampleCoord));
  float average = 0.0;
  float sun = 0.0;
  vec3 bounce = vec3(0.0);
  vec3 pathRadiance = vec3(0.0);
  float weights = 0.0;
  for (int y = 0; y < 2; y++) {
    for (int x = 0; x < 2; x++) {
      ivec2 p = clamp(base + ivec2(x, y), ivec2(0), halfSize - 1);
      vec4 sampleAo = texelFetch(obscurance, p, 0);
      float sampleDepth = algorithm == 6 ? sampleAo.w : sampleAo.y;
      if ((algorithm == 6 ? sampleAo.w : sampleAo.x) < 0.0)
        continue;
      float relativeDifference = abs(viewDepth(sampleDepth) - z) / max(z, 0.0001);
      // The low-resolution ray buffer covers stepSize x stepSize pixels per
      // tap, so depth varies across a tap far more than with the 2x2 AO
      // buffer. Scale the rejection tolerance with the stride to avoid
      // collapsing to a single tap (visible 8x8 blocks) on angled surfaces.
      float depthTolerance = algorithm >= 4 ? 44.0 * 2.0 / float(stepSize) : 44.0;
      float weight = max(0.0, 1.0 - depthTolerance * relativeDifference);
      if (algorithm >= 4) {
        vec2 interpolation = 1.0 - abs(sampleCoord - vec2(base + ivec2(x, y)));
        weight *= interpolation.x * interpolation.y;
        if (rayDiagnostic == 2) {
          sun += sampleAo.z * weight;
          bounce += unpackUnorm4x8(uint(sampleAo.w)).rgb * weight;
        }
      }
      if (algorithm == 6)
        pathRadiance += sampleAo.rgb * weight;
      else
        average += sampleAo.x * weight;
      weights += weight;
    }
  }
  if (algorithm == 6) {
    if (weights > 0.01 && mirrorMode != -3) {
      // Enhance in DISPLAY space (color.rgb is sRGB-encoded here): a
      // display-space multiply scales channels proportionally, so warm
      // baked hues survive. The old linear roundtrip (square, darken,
      // sqrt) compressed every ratio toward gray and veiled interiors.
      float vis = 1.0;
      vec3 specular = vec3(0.0);
      if (useFidelityFxGi != 0u) {
        const uint count = uint(size.x * size.y);
        uint pixelIndex;
        ivec2 cell = pixel / rayStep;
        int gridWidth = (size.x + rayStep - 1) / rayStep;
        TraPathState hit = pathSamples[cell.y * gridWidth + cell.x];
        if (hit.world.w > 0.0 && giSourcePixel(pixel, depth, count, pixelIndex)) {
          specular = readGi(2u * (pixelIndex + count));
          if (!any(isnan(specular)) && !any(isinf(specular))) {
            float v = uintBitsToFloat(giWords[4u * count + pixelIndex]);
            vis = (isnan(v) || isinf(v)) ? (hit.radiance.w > 0.0 ? 1.0 : 0.0) : clamp(v, 0.0, 1.0);
          }
        }
        // NOTE: worker diffuse intentionally unused. It carries the
        // worker's own sky-tinted ambient, which veiled warm baked
        // interiors blue-gray. Baked light already holds the bounce.
        // TRA's color already contains authored light and shadow. Absolute
        // worker radiance raised black texels into flat gray patches, while
        // another strong AO multiply double-darkened the baked shadows.
        // Bound the enhancement relative to that authored surface color.
        if (any(isnan(specular)) || any(isinf(specular))) specular = vec3(0.0);
        vec3 reflectedEnergy = clamp(sqrt(max(specular, vec3(0.0))), vec3(0.0), vec3(1.0));
        if (mirrorMode == -4) {
          // Regression reference, reachable only through the developer cycle probe.
          color.rgb *= mix(1.0, vis, 0.3);
          color.rgb += sqrt(max(specular, vec3(0.0))) * 0.05;
        } else {
          color.rgb *= mix(1.0, vis, 0.05) * (vec3(1.0) + reflectedEnergy * 0.08);
        }
        RtSurface gameSurface;
        if (rtSurface(pixel, depth, gameSurface))
          color.rgb += color.rgb * gamePointLight(gameSurface, rtPosition(pixel, depth));

      } else {
        // No GI worker: modulate the baked base by raw path brightness.
        vec3 path = pathRadiance / max(weights, 1e-3);
        float g = dot(path, vec3(0.3333));
        if (isnan(g) || isinf(g)) g = 1.0;
        color.rgb *= clamp(1.0 + (g - 1.0) * 0.04, 0.98, 1.04);
        RtSurface gameSurface;
        if (rtSurface(pixel, depth, gameSurface))
          color.rgb += color.rgb * gamePointLight(gameSurface, rtPosition(pixel, depth));

      }
    }
    // Reflection does not depend on GI availability or low-resolution tap validity.
    color.rgb = applyMirror(pixel, depth, color.rgb);
    if (linearColor)
      color.rgb *= color.rgb;
  } else if (algorithm >= 4) {
    if (rayDiagnostic == 1)
      color.rgb = vec3(weights > 0.01 ? average / weights : 0.25);
    else if (weights > 0.01) {
      // Native fallback, same display-space enhance contract: the baked
      // base keeps its hue; PT only deepens occlusion and adds a little
      // bounced warmth sampled from the scene itself (hue-correct).
      float ao = clamp(average / weights, 0.0, 1.0);
      vec3 indirect = 0.36 * bounce / weights;
      RtSurface gameSurface;
      vec3 pl = vec3(0.0);
      if (rtSurface(pixel, depth, gameSurface))
        pl = gamePointLight(gameSurface, rtPosition(pixel, depth));
      color.rgb *= mix(1.0, ao, 0.25);
      color.rgb += sqrt(max(indirect, vec3(0.0))) * 0.2 + color.rgb * pl;
      if (linearColor)
        color.rgb = color.rgb * color.rgb;
    }
  } else if (weights > 0.01) {
    float visibility = average / weights;
    color.rgb *= linearColor ? visibility : sqrt(visibility);
  }
}
