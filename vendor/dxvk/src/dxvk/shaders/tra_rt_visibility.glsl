layout(set = 0, binding = 3, std430) readonly buffer TraHierarchy {
  uvec4 hierarchy[];
};

float rtTraceHit(vec3 origin, vec3 direction, float minDistance, float maxDistance,
                 out uint hitTriangle, out vec2 hitBarycentric) {
  hitTriangle = 0xffffffffu;
  hitBarycentric = vec2(0.0);
  vec3 nonzero = mix(vec3(-1.0), vec3(1.0), greaterThanEqual(direction, vec3(0.0)));
  vec3 invDirection = 1.0 / (nonzero * max(abs(direction), 0.000001));
  uint stack[24];
  uint count = 1;
  stack[0] = 0;
  float closest = maxDistance;
  while (count != 0) {
    uint node = stack[--count];
    uvec4 low = hierarchy[node];
    uvec4 high = hierarchy[node + 1];
    vec3 t0 = (uintBitsToFloat(low.xyz) - origin) * invDirection;
    vec3 t1 = (uintBitsToFloat(high.xyz) - origin) * invDirection;
    vec3 entry = min(t0, t1);
    vec3 exit = max(t0, t1);
    float enter = max(max(entry.x, entry.y), max(entry.z, minDistance));
    float leave = min(min(exit.x, exit.y), min(exit.z, closest));
    if (enter > leave)
      continue;
    if ((low.w & 0x80000000u) == 0) {
      stack[count++] = high.w;
      stack[count++] = low.w;
      continue;
    }
    uint first = low.w & 0x7fffffffu;
    for (uint i = 0; i < high.w; i++) {
      uint triangle = first + i * 3;
      vec3 a = uintBitsToFloat(hierarchy[triangle].xyz);
      vec3 edge1 = uintBitsToFloat(hierarchy[triangle + 1].xyz) - a;
      vec3 edge2 = uintBitsToFloat(hierarchy[triangle + 2].xyz) - a;
      vec3 p = cross(direction, edge2);
      float determinant = dot(edge1, p);
      if (abs(determinant) < 0.000001)
        continue;
      vec3 relative = origin - a;
      vec3 q = cross(relative, edge1);
      float u = dot(relative, p) / determinant;
      float v = dot(direction, q) / determinant;
      float t = dot(edge2, q) / determinant;
      if (u >= 0.0 && v >= 0.0 && u + v <= 1.0 && t >= minDistance && t < closest) {
        closest = t;
        hitTriangle = triangle;
        hitBarycentric = vec2(u, v);
      }
    }
  }
  return closest;
}

float rtTrace(vec3 origin, vec3 direction, float minDistance, float maxDistance) {
  uint triangle;
  vec2 barycentric;
  return rtTraceHit(origin, direction, minDistance, maxDistance, triangle, barycentric);
}

// Captured vertex colors include TRA's baked lighting. Unlike the raster
// color cache these are available even for occluded or offscreen triangles.
vec3 rtHitRadiance(uint triangle, vec2 barycentric) {
  vec3 a = unpackUnorm4x8(hierarchy[triangle].w).rgb;
  vec3 b = unpackUnorm4x8(hierarchy[triangle + 1].w).rgb;
  vec3 c = unpackUnorm4x8(hierarchy[triangle + 2].w).rgb;
  vec3 displayColor = a * (1.0 - barycentric.x - barycentric.y) + b * barycentric.x + c * barycentric.y;
  return displayColor * displayColor;
}

vec3 rtBounceColor(mat4 clipFromScene, vec3 world, float tolerance) {
  vec4 clip = clipFromScene * vec4(world, 1.0);
  if (clip.w <= 0.0)
    return vec3(0.0);
  vec3 ndc = clip.xyz / clip.w;
  vec2 uv = ndc.xy * vec2(0.5, -0.5) + 0.5;
  if (any(lessThan(uv, vec2(0.0))) || any(greaterThanEqual(uv, vec2(1.0))))
    return vec3(0.0);
  ivec2 pixel = ivec2(uv * vec2(size));
  float rasterDepth = readDepth(pixel);
  if (rasterDepth >= 0.99999 || distance(rtPosition(pixel, rasterDepth), world) > tolerance)
    return vec3(0.0);
  vec3 albedo = texelFetch(scene, pixel, 0).rgb;
  return linearColor ? albedo : albedo * albedo;
}

vec3 rtLighting(ivec2 pixel, float depth) {
  RtSurface surface;
  if (!rtSurface(pixel, depth, surface))
    return vec3(-1.0, 0.0, 0.0);
  RtRay coverage = rtMakeRay(surface, pixel, 0, gameSunDir());
  if (rtTrace(coverage.originMin.xyz, coverage.directionMax.xyz, coverage.originMin.w,
      coverage.directionMax.w) >= coverage.directionMax.w)
    return vec3(-1.0, 0.0, 0.0);

  float blocked = 0.0;
  vec3 bounce = vec3(0.0);
  mat4 clipFromScene = mat4(1.0);
  if (rayDiagnostic == 2)
    clipFromScene = inverse(sceneFromClip);
  for (int i = 1; i < 5; i++) {
    RtRay ray = rtMakeRay(surface, pixel, i, gameSunDir());
    float distance = rtTrace(ray.originMin.xyz, ray.directionMax.xyz, ray.originMin.w, ray.directionMax.w);
    float weight = 1.0 - distance / surface.radius;
    blocked += weight;
    if (rayDiagnostic == 2 && weight > 0.0) {
      vec3 hit = ray.originMin.xyz + ray.directionMax.xyz * distance;
      bounce += rtBounceColor(clipFromScene, hit, max(8.0, surface.pixelSize * 4.0)) * weight;
    }
  }
  float sun = 0.0;
  if (rayDiagnostic == 2) {
    vec3 sunDir = gameSunDir();
    RtRay ray = rtMakeRay(surface, pixel, 5, sunDir);
    sun = max(dot(surface.normal, sunDir), 0.0);
    if (sun > 0.0 && rtTrace(ray.originMin.xyz, sunDir, ray.originMin.w, ray.directionMax.w) < ray.directionMax.w)
      sun = 0.0;
  }
  float packedBounce = float(packUnorm4x8(vec4(clamp(bounce * 0.25, 0.0, 1.0), 0.0)));
  return vec3(1.0 - blocked * 0.25, sun, packedBounce);
}
