#pragma once

#include "tra_rt_frame.h"
#include "dxvk_cmdlist.h"
#include "dxvk_device.h"
#include "tra_radeon_bridge.h"
#include "dxvk_tra_gi_worker.h"

namespace dxvk {

  struct alignas(16) TraAoParameters {
    std::array<float, 6> projection;
    int32_t width, height;
    Matrix4 sceneFromClip;
    int32_t rayStep, diagnostic;
    uint32_t pathPass = 0, pathFrame = 0, linearColor = 0;
    // Mirror debug display mode: 0 off, 1 show mask, 2 trace hit/miss,
    // 3 show fetched reflection color (magenta = trace miss).
    int32_t mirrorMode = 0;
    uint32_t mirrorAvailable = 0;
    uint32_t pad = 0;
  };

  static_assert(offsetof(TraAoParameters, sceneFromClip) == 32 &&
    offsetof(TraAoParameters, pathPass) == 104 && sizeof(TraAoParameters) == 128);

  class TraRadeon : public RcObject {
  public:
    TraRadeon(const Rc<DxvkDevice>& device, const Rc<TraRtMesh>& mesh, VkExtent2D grid, VkExtent2D extent,
      bool pathTrace, const Matrix4& sceneFromClip, Rc<TraGiWorker> prelaunched = nullptr);
    ~TraRadeon();

    bool dispatch(const Rc<DxvkCommandList>& ctx, const Rc<DxvkImageView>& depth,
      const Rc<DxvkImageView>& sceneColor, const TraAoParameters& params);
    bool matches(const Rc<TraRtMesh>& mesh, VkExtent2D grid, bool pathTrace) const {
      return m_mesh == mesh && m_grid == grid && m_pathTrace == pathTrace;
    }
    const Rc<DxvkBuffer>& rays() const { return m_rays; }
    const Rc<DxvkBuffer>& hits() const { return m_hits; }
    const Rc<DxvkBuffer>& filteredLight() const { return m_history[m_pathFrame % 2]; }
    const Rc<DxvkBuffer>& pathSamples() const { return m_paths; }
    const Rc<DxvkBuffer>& gameLights() const { return m_gameLights; }
    Rc<DxvkBuffer> fidelityFxGi() const {
      return m_giWorker ? m_giWorker->result() : Rc<DxvkBuffer>();
    }
    bool reprojectingGi(const Matrix4& transform) const {
      return m_giWorker && m_giWorker->reprojecting(transform);
    }

    void setDynamic(std::shared_ptr<TraRtDynamic> geometry) { m_dynamic = std::move(geometry); }

  private:
    std::shared_ptr<TraRtDynamic> m_dynamic;
    bool dispatchPath(const Rc<DxvkCommandList>& ctx, const Rc<DxvkImageView>& depth,
      const Rc<DxvkImageView>& sceneColor, TraAoParameters params);
    bool trace(const Rc<DxvkCommandList>& ctx);
    void capturePathHistory(const Rc<DxvkCommandList>& ctx, const Rc<DxvkBuffer>& history);
    void captureGiFrame(const Rc<DxvkCommandList>& ctx, const Rc<DxvkImageView>& depth,
      const Rc<DxvkImageView>& color, const Rc<DxvkBuffer>& history, const TraAoParameters& params);

    Rc<vk::DeviceFn> m_vk;
    void* m_context = nullptr;
    const DxvkPipelineLayout* m_layout = nullptr;
    const DxvkPipelineLayout* m_denoiseLayout = nullptr;
    VkPipeline m_pipeline = VK_NULL_HANDLE;
    VkPipeline m_denoisePipeline = VK_NULL_HANDLE;
    const DxvkPipelineLayout* m_giCaptureLayout = nullptr;
    VkPipeline m_giCapturePipeline = VK_NULL_HANDLE;
    Rc<TraRtMesh> m_mesh;
    Rc<DxvkBuffer> m_rays, m_hits, m_hierarchy, m_buildScratch, m_traceScratch;
    Rc<DxvkBuffer> m_paths;
    Rc<DxvkBuffer> m_gameLights;
    std::array<Rc<DxvkBuffer>, 2> m_history;
    Rc<DxvkBuffer> m_pathReadback;
    Rc<DxvkBuffer> m_giCaptureData, m_giCaptureReadback;
    TraAoParameters m_giCaptureParams{};
    VkExtent2D m_grid;
    uint32_t m_rayCount;
    bool m_pathTrace;
    uint32_t m_pathFrame = 0;
    std::optional<Matrix4> m_previousClipFromScene;
    bool m_pathCopyRecorded = false;
    bool m_giCaptureRecorded = false;
    Rc<TraGiWorker> m_giWorker;
    bool m_built = false, m_failed = false;
  };

}
