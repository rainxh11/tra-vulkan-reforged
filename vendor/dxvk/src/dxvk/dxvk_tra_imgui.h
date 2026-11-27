#pragma once

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstring>
#include <mutex>
#include <string>
#include <unordered_map>

#include "dxvk_device.h"

namespace dxvk {

  /// Game lights captured from D3D9 state (world space, transformed to ray
  /// scene space once per present). Fed to the path-traced composite so the
  /// game's own sun, torches and pickups light the scene instead of the
  /// baked test sun. Single-producer (present thread) / single-consumer.
  struct TraCapturedLight {
    float px = 0.0f, py = 0.0f, pz = 0.0f, range = 0.0f;
    float dx = 0.0f, dy = 0.0f, dz = 0.0f, cosOuter = 0.0f;
    float cr = 0.0f, cg = 0.0f, cb = 0.0f, falloff = 0.0f;
    float a0 = 1.0f, a1 = 0.0f, a2 = 0.0f, spot = 0.0f;
  };

  struct TraCapturedLights {
    static TraCapturedLights& instance();

    void store(bool lightingOn, bool hasSun,
      const float* sunDir, const float* sunColor, const float* ambient,
      const TraCapturedLight* points, uint32_t pointCount);

    struct Snapshot {
      bool lightingOn = false;
      bool hasSun = false;
      float sunDir[3] = { };
      float sunColor[3] = { };
      float ambient[3] = { };
      uint32_t pointCount = 0;
      TraCapturedLight points[7] = { };
      uint64_t version = 0;
    };

    Snapshot load();

    void noteSetLight() { setLightCalls++; }
    void noteLightEnable() { lightEnableCalls++; }

    std::atomic<uint64_t> setLightCalls { 0 };
    std::atomic<uint64_t> lightEnableCalls { 0 };

  private:
    TraCapturedLights() = default;
    std::mutex m_mutex;
    Snapshot m_data;
  };

  /// Live counters fed by the ray tracing capture, Radeon bridge and GI
  /// worker code paths. Written once per relevant event, read every frame
  /// by the debug overlay. Plain atomics: present runs on one thread.
  struct TraOverlayStats {
    static TraOverlayStats& instance();

    std::atomic<uint32_t> bvhDraws { 0 };
    std::atomic<uint32_t> bvhTris { 0 };
    std::atomic<uint64_t> bvhBytes { 0 };
    std::atomic<uint32_t> gridW { 0 };
    std::atomic<uint32_t> gridH { 0 };
    std::atomic<uint32_t> raysPerFrame { 0 };
    std::atomic<uint32_t> dynamicVerts { 0 };
    std::atomic<uint32_t> dynamicTris { 0 };
    std::atomic<uint32_t> giFrames { 0 };
    std::atomic<bool> pathActive { false };
    std::atomic<bool> radeonOk { false };
    std::atomic<bool> giWorker { false };
    std::atomic<bool> giMotion { false };
    std::atomic<bool> tracking { false };
    std::atomic<bool> denoiseOn { false };

    void setRendererName(const std::string& name) {
      std::lock_guard<std::mutex> lock(m_nameMutex);
      m_rendererName = name;
    }

    std::string rendererName() {
      std::lock_guard<std::mutex> lock(m_nameMutex);
      return m_rendererName;
    }

  private:
    TraOverlayStats() = default;
    std::mutex m_nameMutex;
    std::string m_rendererName;
  };


  /// Immediate-mode debug overlay (Dear ImGui, display only) drawn on top
  /// of the presented frame. Toggled with Shift+F12. Owned by the swapchain
  /// blitter; all work happens inside the present render pass.
  class TraImGui : public RcObject {

  public:

    TraImGui(const Rc<DxvkDevice>& device);
    ~TraImGui();

    /// Builds the overlay frame (outside any render pass) and uploads the
    /// font atlas on first use. Safe to call every present.
    void prepare(
      const Rc<DxvkCommandList>& ctx,
      VkExtent2D                 extent);

    /// Draws the built frame. Must be called inside an active render pass
    /// on dstView.
    void draw(
      const Rc<DxvkCommandList>& ctx,
      const Rc<DxvkImageView>&   dstView);

  private:

    Rc<DxvkDevice> m_device;

    Rc<DxvkImage>       m_fontImage;
    Rc<DxvkImageView>   m_fontView;
    Rc<DxvkSampler>     m_fontSampler;
    uint32_t            m_samplerIndex = 0;

    Rc<DxvkBuffer> m_vertexBuffer;
    Rc<DxvkBuffer> m_indexBuffer;
    VkDeviceSize m_vertexBytes = 0;
    VkDeviceSize m_indexBytes = 0;

    Rc<DxvkBuffer> m_fontUpload;
    bool m_fontUploaded = false;
    bool m_hasFrame = false;
    bool m_lastVisible = true;
    bool m_wasHotkeyDown = false;

    const DxvkPipelineLayout* m_layout = nullptr;
    std::unordered_map<VkFormat, VkPipeline> m_pipelines;

    bool m_contextReady = false;
    bool m_hotkeyArmed = false;
    int64_t m_lastToggleUs = 0;
    int64_t m_lastFrameUs = 0;
    double m_fps = 0.0;
    double m_frameMs = 0.0;

    void ensureContext(double width, double height);
    void pollHotkey();
    void ensureFont();
    void uploadFont(const Rc<DxvkCommandList>& ctx);
    void ensureBuffers(VkDeviceSize vertexBytes, VkDeviceSize indexBytes);
    void ensurePipeline(VkFormat format);

    void buildUi(double width, double height);

    static void hotkeyThread();
    static int64_t nowUs();

  };

}
