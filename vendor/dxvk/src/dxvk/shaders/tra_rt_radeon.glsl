struct RadeonHit {
  vec2 uv;
  uint instance;
  uint primitive;
};

layout(set = 0, binding = 4, std430) readonly buffer RadeonRays {
  RtRay radeonRays[];
};
layout(set = 0, binding = 5, std430) readonly buffer RadeonHits {
  RadeonHit radeonHits[];
};
layout(set = 0, binding = 6, std430) readonly buffer RadeonVertices {
  float radeonVertices[];
};
layout(set = 0, binding = 7, std430) readonly buffer RadeonIndices {
  uint radeonIndices[];
};

vec3 radeonPosition(uint index) {
  uint j = index * 3;
  return vec3(radeonVertices[j], radeonVertices[j + 1], radeonVertices[j + 2]);
}

float radeonDistance(int index) {
  RtRay ray = radeonRays[index];
  RadeonHit hit = radeonHits[index];
  if (hit.instance == 0xffffffffu || hit.primitive >= radeonIndices.length() / 3)
    return ray.directionMax.w;
  uint triangle = hit.primitive * 3;
  vec3 a = radeonPosition(radeonIndices[triangle]);
  vec3 b = radeonPosition(radeonIndices[triangle + 1]);
  vec3 c = radeonPosition(radeonIndices[triangle + 2]);
  vec3 point = a + (b - a) * hit.uv.x + (c - a) * hit.uv.y;
  return clamp(dot(point - ray.originMin.xyz, ray.directionMax.xyz), ray.originMin.w, ray.directionMax.w);
}

vec3 radeonLighting(ivec2 cell, ivec2 pixel, float depth) {
  RtSurface surface;
  if (!rtSurface(pixel, depth, surface))
    return vec3(-1.0, 0.0, 0.0);
  int gridWidth = (size.x + rayStep - 1) / rayStep;
  int base = (cell.y * gridWidth + cell.x) * rtRaysPerPixel;
  if (radeonDistance(base) >= radeonRays[base].directionMax.w)
    return vec3(-1.0, 0.0, 0.0);
  float blocked = 0.0, sun = 0.0;
  vec3 bounce = vec3(0.0);
  vec3 sunDir = gameSunDir();
  mat4 clipFromScene = mat4(1.0);
  if (rayDiagnostic == 2)
    clipFromScene = inverse(sceneFromClip);
  for (int i = 1; i < 5; i++) {
    float hitDistance = radeonDistance(base + i);
    float weight = 1.0 - hitDistance / surface.radius;
    blocked += weight;
    if (rayDiagnostic == 2 && weight > 0.0) {
      RtRay ray = radeonRays[base + i];
      vec3 hitPoint = ray.originMin.xyz + ray.directionMax.xyz * hitDistance;
      bounce += rtBounceColor(clipFromScene, hitPoint, max(8.0, surface.pixelSize * 4.0)) * weight;
    }
  }
  if (rayDiagnostic == 2 && radeonDistance(base + 5) >= radeonRays[base + 5].directionMax.w)
    sun = max(dot(surface.normal, sunDir), 0.0);
  float packedBounce = float(packUnorm4x8(vec4(clamp(bounce * 0.25, 0.0, 1.0), 0.0)));
  return vec3(1.0 - blocked * 0.25, sun, packedBounce);
}
