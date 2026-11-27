struct TraPathState {
  vec4 world;
  vec4 normal;
  vec4 radiance;
  vec4 throughput;
  vec4 direct;
};

struct TraPathHistory {
  vec4 world;
  vec4 normal;
  vec4 radiance;
};
