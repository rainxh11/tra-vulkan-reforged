#pragma once

#include "dxvk_fence.h"
#include "tra_rt_frame.h"
#include "tra_gi_exchange.h"
#include <filesystem>

namespace dxvk {
  class DxvkCommandList;

  class TraGiWorker : public RcObject {
  public:
    explicit TraGiWorker(DxvkDevice* device);
    ~TraGiWorker();
    void initialize(DxvkDevice* device, const TraRtMesh& mesh, VkExtent2D extent, const Matrix4& sceneFromClip);
    // Starts the worker process before any scene is captured so Vulkan init
    // and context creation overlap level loading. The worker waits for the
    // scene file; hand it over with initializeScene once captured.
    static Rc<TraGiWorker> prelaunch(DxvkDevice* device, VkExtent2D extent);
    void initializeScene(const TraRtMesh& mesh, const Matrix4& sceneFromClip, VkExtent2D extent);
    uint64_t pixels() const { return m_pixels; }
    bool beginFrame(const Rc<DxvkCommandList>& ctx, const Matrix4& clipFromScene);
    void dispatch(const Rc<DxvkCommandList>& ctx, const Matrix4& sceneFromClip, const Matrix4& clipFromScene, const TraRtDynamic* geometry);
    const Rc<DxvkBuffer>& input() const { return m_input; }
    Rc<DxvkBuffer> result() const { return m_returned ? m_result : Rc<DxvkBuffer>(); }
    bool reprojecting(const Matrix4& sceneFromClip) const { return m_returned && !(m_resultCamera == sceneFromClip); }

  private:
    void setupExchange(DxvkDevice* device, VkExtent2D extent);
    void writeScene(const TraRtMesh& mesh, const Matrix4& sceneFromClip, VkExtent2D extent);
    void spawnWorker(DxvkDevice* device);
    void ownership(const Rc<DxvkCommandList>& ctx, bool acquire);
    Rc<vk::DeviceFn> m_vk;
    Rc<DxvkFence> m_timeline;
    Rc<DxvkBuffer> m_input, m_result;
    VkBuffer m_shared = VK_NULL_HANDLE;
    VkDeviceMemory m_memory = VK_NULL_HANDLE;
    uint32_t m_family = 0;
    uint64_t m_pixels = 0;
    uint64_t m_submitted = 0;
    bool m_pending = false, m_returned = false;
    Matrix4 m_submittedCamera, m_resultCamera, m_submittedClip;
    HANDLE m_process = nullptr;
    HANDLE m_mapping = nullptr;
    HANDLE m_memoryHandle = nullptr;
    HANDLE m_timelineHandle = nullptr;
    tra_gi::Control* m_control = nullptr;
    std::filesystem::path m_sceneFile;
    uint32_t m_memoryIndex = 0;
    VkDeviceSize m_requirementsSize = 0;
  };
}
