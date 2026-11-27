struct RtRay {
  vec4 originMin;
  vec4 directionMax;
};

struct RtSurface {
  vec3 world;
  vec3 normal;
  vec3 toEye;
  float pixelSize;
  float bias;
  float radius;
};

const int rtRaysPerPixel = 6;
const vec3 rtSun = vec3(-0.38, 0.55, 0.74) / length(vec3(-0.38, 0.55, 0.74));

vec3 rtPosition(ivec2 pixel, float depth) {
  vec2 uv = (vec2(pixel) + 0.5) / vec2(size);
  vec2 ndc = vec2(2.0, -2.0) * uv + vec2(-1.0, 1.0);
  vec4 point = sceneFromClip * vec4(ndc, (depth - viewportDepth.x) / viewportDepth.y, 1.0);
  return point.xyz / point.w;
}

bool rtSurface(ivec2 pixel, float depth, out RtSurface surface) {
  if (depth >= 0.99999)
    return false;
  vec3 world = rtPosition(pixel, depth);
  ivec2 x = ivec2(1, 0), y = ivec2(0, 1);
  vec3 left = world - rtPosition(pixel - x, readDepth(pixel - x));
  vec3 right = rtPosition(pixel + x, readDepth(pixel + x)) - world;
  vec3 up = world - rtPosition(pixel - y, readDepth(pixel - y));
  vec3 down = rtPosition(pixel + y, readDepth(pixel + y)) - world;
  vec3 dx = length(left) < length(right) ? left : right;
  vec3 dy = length(up) < length(down) ? up : down;
  vec3 normal = cross(dx, dy);
  if (!(length(normal) > 0.000001))
    return false;
  normal = normalize(normal);
  vec3 eye = rtPosition(pixel, viewportDepth.x);
  vec3 toEye = normalize(eye - world);
  if (dot(normal, toEye) < 0.0)
    normal = -normal;
  float pixelSize = max(length(dx), length(dy));
  surface = RtSurface(world, normal, toEye, pixelSize, clamp(pixelSize * 0.12, 0.5, 3.0),
    clamp(pixelSize * 60.0, 40.0, 550.0));
  return true;
}

RtRay rtMakeRay(RtSurface surface, ivec2 pixel, int sampleIndex, vec3 sunDir) {
  if (sampleIndex == 0)
    return RtRay(vec4(surface.world + surface.toEye * (surface.bias * 4.0), 0.0),
      vec4(-surface.toEye, surface.bias * 8.0));
  vec4 origin = vec4(surface.world + surface.normal * surface.bias, surface.bias);
  if (sampleIndex == 5)
    return RtRay(origin, vec4(sunDir, 12000.0));
  vec3 n = surface.normal;
  vec3 tangent = normalize(cross(abs(n.z) < 0.9 ? vec3(0, 0, 1) : vec3(0, 1, 0), n));
  vec3 bitangent = cross(n, tangent);
  uint scramble = (uint(pixel.x) * 0x9e3779b9u) ^ (uint(pixel.y) * 0x85ebca6bu);
  float phase = float(scramble >> 16) * (6.2831853 / 65536.0);
  float r = sqrt((float(sampleIndex - 1) + 0.5) * 0.25);
  float angle = phase + float(sampleIndex - 1) * 2.3999632;
  vec3 direction = r * (cos(angle) * tangent + sin(angle) * bitangent) + sqrt(1.0 - r * r) * n;
  return RtRay(origin, vec4(direction, surface.radius));
}
