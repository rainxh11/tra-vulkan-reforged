#include <radeonrays_vlk.h>

#include <array>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>

namespace {

void check(RRError error, const char* action) {
  if (error != RR_SUCCESS)
    throw std::runtime_error(std::string(action) + " returned " + std::to_string(error));
}

struct Context {
  RRContext value = nullptr;

  Context() { check(rrCreateContext(RR_API_VERSION, RR_API_VK, &value), "rrCreateContext"); }
  ~Context() { rrDestroyContext(value); }
  Context(const Context&) = delete;
  Context& operator=(const Context&) = delete;
};

struct Buffer {
  RRContext context;
  RRDevicePtr value = nullptr;

  Buffer(RRContext c, size_t size, const void* data = nullptr) : context(c) {
    check(rrAllocateDeviceBuffer(c, size, &value), "rrAllocateDeviceBuffer");
    if (data) {
      void* mapped = nullptr;
      check(rrMapDevicePtr(c, value, &mapped), "rrMapDevicePtr");
      std::memcpy(mapped, data, size);
      check(rrUnmapDevicePtr(c, value, &mapped), "rrUnmapDevicePtr");
    }
  }
  ~Buffer() { rrReleaseDevicePtr(context, value); }
  Buffer(const Buffer&) = delete;
  Buffer& operator=(const Buffer&) = delete;
};

template <typename T>
void read(std::istream& input, T* values, size_t count) {
  if (!input.read(reinterpret_cast<char*>(values), count * sizeof(T)))
    throw std::runtime_error("Incomplete binary input");
}

} // namespace

int wmain(int argc, wchar_t** argv) try {
  if (argc != 3)
    throw std::runtime_error("Expected a TRASCNE1 scene and a binary RRRay array");

  std::ifstream scene(std::filesystem::path(argv[1]), std::ios::binary);
  std::array<char, 8> magic{};
  std::array<uint32_t, 4> counts{};
  std::array<float, 16> matrix{};
  read(scene, magic.data(), magic.size());
  read(scene, counts.data(), counts.size());
  read(scene, matrix.data(), matrix.size());
  const auto [vertexCount, indexCount, width, height] = counts;
  if (std::memcmp(magic.data(), "TRASCNE1", magic.size()) ||
      !vertexCount || vertexCount > 900000 || !indexCount || indexCount > 900000 || indexCount % 3 ||
      !width || !height)
    throw std::runtime_error("Invalid TRASCNE1 header");

  std::vector<std::array<float, 3>> vertices(vertexCount);
  std::vector<uint32_t> indices(indexCount);
  read(scene, vertices.data(), vertices.size());
  read(scene, indices.data(), indices.size());
  for (const auto& position : vertices)
    for (auto coordinate : position)
      if (!std::isfinite(coordinate))
        throw std::runtime_error("A position is not finite");
  for (auto index : indices)
    if (index >= vertices.size())
      throw std::runtime_error("An index exceeds the vertex count");
  if (scene.peek() != std::ios::traits_type::eof())
    throw std::runtime_error("Unexpected trailing scene data");

  std::ifstream raysFile(std::filesystem::path(argv[2]), std::ios::binary | std::ios::ate);
  const auto rayBytes = static_cast<std::streamoff>(raysFile.tellg());
  constexpr auto raySize = static_cast<std::streamoff>(sizeof(RRRay));
  if (rayBytes <= 0 || rayBytes > 65536 * raySize || rayBytes % raySize)
    throw std::runtime_error("Invalid RRRay input length");
  const auto rayCount = uint32_t(rayBytes / raySize);
  std::vector<RRRay> rays(rayCount);
  raysFile.seekg(0);
  read(raysFile, rays.data(), rays.size());

  check(rrSetLogLevel(RR_LOG_LEVEL_WARN), "rrSetLogLevel");
  Context context;
  const auto c = context.value;
  const Buffer vertexBuffer(c, vertices.size() * sizeof(vertices[0]), vertices.data());
  const Buffer indexBuffer(c, indices.size() * sizeof(indices[0]), indices.data());
  RRTriangleMeshPrimitive mesh{vertexBuffer.value, vertexCount, sizeof(vertices[0]),
    indexBuffer.value, indexCount / 3, RR_INDEX_TYPE_UINT32};
  RRGeometryBuildInput input{};
  input.primitive_type = RR_PRIMITIVE_TYPE_TRIANGLE_MESH;
  input.primitive_count = 1;
  input.triangle_mesh_primitives = &mesh;
  const RRBuildOptions options{RR_BUILD_FLAG_BITS_PREFER_FAST_BUILD, nullptr};
  RRMemoryRequirements sizes{};
  check(rrGetGeometryBuildMemoryRequirements(c, &input, &options, &sizes), "rrGetGeometryBuildMemoryRequirements");
  size_t traceScratchSize = 0;
  check(rrGetTraceMemoryRequirements(c, rayCount, &traceScratchSize), "rrGetTraceMemoryRequirements");
  const Buffer geometry(c, sizes.result_buffer_size);
  const Buffer buildScratch(c, sizes.temporary_build_buffer_size);
  const Buffer traceScratch(c, traceScratchSize);
  const Buffer rayBuffer(c, rays.size() * sizeof(RRRay), rays.data());
  const Buffer hits(c, rays.size() * sizeof(RRHit));

  RRCommandStream stream = nullptr;
  check(rrAllocateCommandStream(c, &stream), "rrAllocateCommandStream");
  check(rrCmdBuildGeometry(c, RR_BUILD_OPERATION_BUILD, &input, &options,
    buildScratch.value, geometry.value, stream), "rrCmdBuildGeometry");
  RREvent built = nullptr;
  check(rrSumbitCommandStream(c, stream, nullptr, &built), "rrSumbitCommandStream (build)");
  check(rrWaitEvent(c, built), "rrWaitEvent (build)");
  check(rrReleaseEvent(c, built), "rrReleaseEvent (build)");
  check(rrReleaseCommandStream(c, stream), "rrReleaseCommandStream (build)");

  check(rrAllocateCommandStream(c, &stream), "rrAllocateCommandStream (trace)");
  check(rrCmdIntersect(c, geometry.value, RR_INTERSECT_QUERY_CLOSEST, rayBuffer.value,
    rayCount, nullptr, RR_INTERSECT_QUERY_OUTPUT_FULL_HIT, hits.value, traceScratch.value, stream), "rrCmdIntersect");
  RREvent traced = nullptr;
  check(rrSumbitCommandStream(c, stream, nullptr, &traced), "rrSumbitCommandStream (trace)");
  check(rrWaitEvent(c, traced), "rrWaitEvent (trace)");
  check(rrReleaseEvent(c, traced), "rrReleaseEvent (trace)");
  check(rrReleaseCommandStream(c, stream), "rrReleaseCommandStream (trace)");

  void* mapped = nullptr;
  check(rrMapDevicePtr(c, hits.value, &mapped), "rrMapDevicePtr (hits)");
  const auto* results = static_cast<const RRHit*>(mapped);
  constexpr auto miss = static_cast<uint32_t>(RR_INAVLID_VALUE);
  for (uint32_t i = 0; i < rayCount; i++)
    std::cout << (results[i].inst_id == miss ? miss : results[i].prim_id) << '\n';
  check(rrUnmapDevicePtr(c, hits.value, &mapped), "rrUnmapDevicePtr (hits)");
  return 0;
} catch (const std::exception& error) {
  std::cerr << error.what() << '\n';
  return 1;
}
