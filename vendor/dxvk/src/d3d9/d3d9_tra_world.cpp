#include "../util/util_env.h"
#include "d3d9_swapchain.h"
#include "d3d9_surface.h"
#include <cmath>
#include "d3d9_device.h"
#include "d3d9_vertex_declaration.h"

#include "../dxvk/dxvk_shader_spirv.h"
#include "../dxvk/dxvk_gpu_query.h"

#include <tra_world_control.h>
#include <tra_world_evaluation.h>

namespace dxvk {

#include "d3d9_tra_ao.inc"

  bool D3D9DeviceEx::DrawTraWorld(const VkDrawIndexedIndirectCommand& draw) {
    struct Options {
      unsigned level = 1u;
      unsigned relief = 0u;
    };
    static const auto options = [] {
      wchar_t value[16]{};
      const auto length = GetEnvironmentVariableW(L"TRA_WORLD_TESSELLATION", value, std::size(value));
      Options result;
      if (!length || length >= std::size(value) ||
          swscanf_s(value, L"%u:%u", &result.level, &result.relief) != 2 ||
          result.level < 1u || result.level > 6u || result.relief > 100u)
        return Options{};
      return result;
    }();

    // Only known static meshes from TRA's level draw path. Water, alpha-blend
    // materials, arbitrary shaders, and user clip planes keep their old path.
    if (options.level <= 1u || draw.instanceCount != 1u || !m_state.vertexShader ||
        !m_dxvkDevice->features().core.features.tessellationShader ||
        m_state.renderStates[D3DRS_CLIPPLANEENABLE] ||
        m_state.renderStates[D3DRS_ALPHABLENDENABLE] ||
        m_state.vertexBuffers[0].stride != 20u)
      return false;

    const auto variant = GetCommonShader(m_state.vertexShader)->GetTraWorldVariant();
    if (!variant)
      return false;

    constexpr D3DVERTEXELEMENT9 layout[]{
      {0, 0, D3DDECLTYPE_SHORT4, D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_POSITION, 0},
      {0, 8, D3DDECLTYPE_D3DCOLOR, D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_COLOR, 0},
      {0, 12, D3DDECLTYPE_SHORT2, D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_TEXCOORD, 0},
      {0, 16, D3DDECLTYPE_SHORT2, D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_TEXCOORD, 1}
    };
    const auto& elements = m_state.vertexDecl->GetElements();
    if (elements.size() != std::size(layout) || std::memcmp(elements.data(), layout, sizeof(layout)))
      return false;

    // The verified shaders transform position by dotting against c0â€“c3.
    // Transpose the rows for GLSL's column-major matrix representation.
    const auto* registers = m_state.vsConsts->fConsts;
    const auto transform = transpose(Matrix4(registers[0], registers[1], registers[2], registers[3]));
    const auto transformChanged = !m_traWorldConstantsValid || transform != m_traWorldConstants.objectToClip;
    const auto settings = Vector4(float(options.level), float(options.relief) * 0.01f,
                                  variant == 2u ? 1.0f : 0.0f, 16.0f);
    const auto exportScale = Vector4(registers[4][0], registers[38][0], 0.0f, 0.0f);
    if (transformChanged || settings != m_traWorldConstants.settings ||
        exportScale != m_traWorldConstants.exportScale) {
      if (transformChanged) {
        auto inverseTransform = tryInverse(transform);
        if (!inverseTransform)
          return false;
        m_traWorldConstants.objectToClip = transform;
        m_traWorldConstants.clipToObject = *inverseTransform;
      }
      m_traWorldConstants.settings = settings;
      m_traWorldConstants.exportScale = exportScale;
      *GetConstantBuffer(CbvIndex::TraWorldConstants).AllocTyped<TraWorldConstants>(1u) = m_traWorldConstants;
      m_traWorldConstantsValid = true;
    }
    static_assert(sizeof(TraWorldConstants) == 160);

    if (!m_traWorldControl) {
      DxvkBindingInfo buffer;
      buffer.set = 1u; // Matches the uniform declaration in tra_world.glsl.
      buffer.binding = CbvIndex::TraWorldConstants;
      buffer.resourceIndex = CbvIndex::TraWorldConstants;
      buffer.descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
      buffer.access = VK_ACCESS_UNIFORM_READ_BIT;
      buffer.flags.set(DxvkDescriptorFlag::UniformBuffer);
      DxvkSpirvShaderCreateInfo shader;
      shader.bindingCount = 1u;
      shader.bindings = &buffer;
      shader.patchVertexCount = 3u;
      shader.debugName = "TRA world tessellation control";
      m_traWorldControl = new DxvkSpirvShader(shader, tra_world_control);
      shader.patchVertexCount = 0u;
      shader.debugName = "TRA world tessellation evaluation";
      m_traWorldEvaluation = new DxvkSpirvShader(shader, tra_world_evaluation);
    }

    // One nonblocking pipeline statistics query per pass for runtime validation.
    static const bool trace = [] {
      wchar_t value[2]{};
      return GetEnvironmentVariableW(L"TRA_WORLD_TESSELLATION_TRACE", value, std::size(value)) == 1u
          && value[0] == L'1';
    }();
    Rc<DxvkQuery> query;
    if (trace && m_dxvkDevice->features().core.features.pipelineStatisticsQuery) {
      auto& pending = m_traWorldQueries.at(variant - 1u);
      auto& completed = m_traWorldQueryComplete.at(variant - 1u);
      if (pending) {
        DxvkQueryData data = {};
        if (pending->getData(data) == DxvkGpuQueryStatus::Available) {
          Logger::info(str::format("TRA Vulkan terrain GPU: ", variant == 2u ? "depth" : "color",
            ", patches=", data.statistic.tcsPatches, ", tess_vertices=", data.statistic.tesInvocations,
            ", raster_primitives=", data.statistic.clipInvocations, ", fragments=", data.statistic.fsInvocations));
          pending = nullptr;
          completed = true;
        }
      } else if (!completed) {
        const auto base = reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr));
        if (*reinterpret_cast<const uint32_t*>(base + 0x438838) == 1u) {
          pending = m_dxvkDevice->createGpuQuery(VK_QUERY_TYPE_PIPELINE_STATISTICS, 0u, 0u);
          query = pending;
        }
      }
    }

    EmitCs([control = m_traWorldControl, evaluation = m_traWorldEvaluation, draw,
            query = std::move(query)](DxvkContext* ctx) mutable {
      DxvkInputAssemblyState patchState(VK_PRIMITIVE_TOPOLOGY_PATCH_LIST, false);
      patchState.setPatchVertexCount(3u);
      ctx->setInputAssemblyState(patchState);
      ctx->bindShader<VK_SHADER_STAGE_TESSELLATION_CONTROL_BIT>(std::move(control));
      ctx->bindShader<VK_SHADER_STAGE_TESSELLATION_EVALUATION_BIT>(std::move(evaluation));
      if (query)
        ctx->beginQuery(query);
      ctx->drawIndexed(1u, &draw);
      if (query)
        ctx->endQuery(query);
      ctx->bindShader<VK_SHADER_STAGE_TESSELLATION_EVALUATION_BIT>(nullptr);
      ctx->bindShader<VK_SHADER_STAGE_TESSELLATION_CONTROL_BIT>(nullptr);
      ctx->setInputAssemblyState(DecodeInputAssemblyState(D3DPT_TRIANGLELIST));
    });

    if (!(m_traWorldReportedVariants & (1u << variant))) {
      m_traWorldReportedVariants |= 1u << variant;
      Logger::info(str::format("TRA Vulkan terrain: ", variant == 2u ? "depth" : "color",
        ", edge level ", options.level, ", relief ", options.relief, ", source patches ", draw.indexCount / 3u));
    }
    return true;
  }

}
