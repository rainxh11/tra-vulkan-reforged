#include "tra_radeon_bridge.h"
#include <radeonrays_vlk.h>

using namespace dxvk::radeon;

namespace {

  struct Pointer {
    RRContext context;
    RRDevicePtr value = nullptr;
    Pointer(RRContext ctx, RadeonBuffer buffer) : context(ctx) {
      rrGetDevicePtrFromVkBuffer(ctx, buffer.handle, buffer.offset, &value);
    }
    ~Pointer() { if (value) rrReleaseDevicePtr(context, value); }
    Pointer(const Pointer&) = delete;
  };

  struct Commands {
    RRContext context;
    RRCommandStream value = nullptr;
    Commands(RRContext ctx, VkCommandBuffer cmd) : context(ctx) {
      rrGetCommandStreamFromVkCommandBuffer(ctx, cmd, &value);
    }
    ~Commands() { if (value) rrReleaseExternalCommandStream(context, value); }
    Commands(const Commands&) = delete;
  };

  RRGeometryBuildInput inputFor(RRTriangleMeshPrimitive& mesh) {
    RRGeometryBuildInput input{};
    input.primitive_type = RR_PRIMITIVE_TYPE_TRIANGLE_MESH;
    input.primitive_count = 1;
    input.triangle_mesh_primitives = &mesh;
    return input;
  }

  constexpr RRBuildOptions options{RR_BUILD_FLAG_BITS_PREFER_FAST_BUILD, nullptr};

}

extern "C" __declspec(dllexport) void* TraRadeonCreate(
  VkDevice device, VkPhysicalDevice adapter, VkQueue queue, uint32_t family) {
  RRContext context = nullptr;
  rrSetLogLevel(RR_LOG_LEVEL_WARN);
  if (rrCreateContextVk(RR_API_VERSION, device, adapter, queue, family, &context) != RR_SUCCESS)
    return nullptr;
  return context;
}

extern "C" __declspec(dllexport) void TraRadeonDestroy(void* context) {
  rrDestroyContext(static_cast<RRContext>(context));
}

extern "C" __declspec(dllexport) bool TraRadeonQuery(
  void* context, uint32_t vertices, uint32_t triangles, uint32_t rays, RadeonSizes* sizes) {
  auto c = static_cast<RRContext>(context);
  RRTriangleMeshPrimitive mesh{nullptr, vertices, 12, nullptr, triangles, RR_INDEX_TYPE_UINT32};
  const auto input = inputFor(mesh);
  RRMemoryRequirements geometry{};
  size_t traceScratch = 0;
  if (rrGetGeometryBuildMemoryRequirements(c, &input, &options, &geometry) != RR_SUCCESS ||
      rrGetTraceMemoryRequirements(c, rays, &traceScratch) != RR_SUCCESS)
    return false;
  *sizes = {geometry.result_buffer_size, geometry.temporary_build_buffer_size, traceScratch};
  return true;
}

extern "C" __declspec(dllexport) bool TraRadeonBuild(
  void* context, VkCommandBuffer command, uint32_t vertices, uint32_t triangles,
  RadeonBuffer vertexBuffer, RadeonBuffer indexBuffer, RadeonBuffer scratch, RadeonBuffer output) {
  auto c = static_cast<RRContext>(context);
  Commands cmd(c, command);
  Pointer v(c, vertexBuffer), i(c, indexBuffer), temp(c, scratch), result(c, output);
  if (!cmd.value || !v.value || !i.value || !temp.value || !result.value)
    return false;
  RRTriangleMeshPrimitive mesh{v.value, vertices, 12, i.value, triangles, RR_INDEX_TYPE_UINT32};
  const auto input = inputFor(mesh);
  return rrCmdBuildGeometry(c, RR_BUILD_OPERATION_BUILD, &input, &options, temp.value, result.value, cmd.value) == RR_SUCCESS;
}

extern "C" __declspec(dllexport) bool TraRadeonTrace(
  void* context, VkCommandBuffer command, uint32_t rays, RadeonBuffer geometry,
  RadeonBuffer input, RadeonBuffer hits, RadeonBuffer scratch) {
  auto c = static_cast<RRContext>(context);
  Commands cmd(c, command);
  Pointer bvh(c, geometry), directions(c, input), intersections(c, hits), temp(c, scratch);
  if (!cmd.value || !bvh.value || !directions.value || !intersections.value || !temp.value)
    return false;
  return rrCmdIntersect(c, bvh.value, RR_INTERSECT_QUERY_CLOSEST, directions.value, rays, nullptr,
    RR_INTERSECT_QUERY_OUTPUT_FULL_HIT, intersections.value, temp.value, cmd.value) == RR_SUCCESS;
}
