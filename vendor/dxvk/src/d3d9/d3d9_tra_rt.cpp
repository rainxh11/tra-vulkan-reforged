#include "d3d9_device.h"
#include "d3d9_buffer.h"
#include "d3d9_swapchain.h"
#include "d3d9_texture.h"
#include "tra_rt_bvh.h"
#include "../dxvk/dxvk_tra_imgui.h"
#include "../util/util_env.h"

#include <cmath>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <unordered_set>

namespace dxvk {

  void D3D9DeviceEx::CaptureTraGameLights() {
    if (!m_traRtFrame.hierarchy)
      return;
    const Matrix4 clipFromWorld =
      m_state.transforms[GetTransformIndex(D3DTS_PROJECTION)] *
      m_state.transforms[GetTransformIndex(D3DTS_VIEW)];
    const Matrix4& sceneFromClip = m_traRtFrame.sceneFromClip;

    auto toScene = [&](const Vector4& clip, float* xyz, bool direction) {
      const Vector4 p = sceneFromClip * clip;
      float w = direction ? 0.0f : p.w;
      if (!std::isfinite(p.x) || !std::isfinite(p.y) || !std::isfinite(p.z) ||
          (!direction && std::abs(w) < 0.000001f))
        return false;
      float inv = direction ? 1.0f : 1.0f / w;
      xyz[0] = p.x * inv;
      xyz[1] = p.y * inv;
      xyz[2] = p.z * inv;
      const float len = std::sqrt(xyz[0] * xyz[0] + xyz[1] * xyz[1] + xyz[2] * xyz[2]);
      if (!(len > 0.000001f) || !std::isfinite(len))
        return false;
      if (direction) {
        xyz[0] /= len;
        xyz[1] /= len;
        xyz[2] /= len;
      }
      return true;
    };

    bool hasSun = false;
    float sunDir[3] = { }, sunColor[3] = { };
    TraCapturedLight points[7] = { };
    uint32_t count = 0;
    for (const auto& slot : m_state.lights) {
      if (!slot.isValid || !slot.isEnabled)
        continue;
      const auto& light = slot.light;
      if (light.Type == D3DLIGHT_DIRECTIONAL) {
        if (hasSun)
          continue;
        const Vector4 clip = clipFromWorld *
          Vector4(light.Direction.x, light.Direction.y, light.Direction.z, 0.0f);
        if (!toScene(clip, sunDir, true))
          continue;
        sunColor[0] = light.Diffuse.r;
        sunColor[1] = light.Diffuse.g;
        sunColor[2] = light.Diffuse.b;
        hasSun = true;
      } else if ((light.Type == D3DLIGHT_POINT || light.Type == D3DLIGHT_SPOT) && count < 7u) {
        auto& point = points[count];
        const Vector4 world(light.Position.x, light.Position.y, light.Position.z, 1.0f);
        float pos[3];
        {
          const Vector4 clip = clipFromWorld * world;
          const Vector4 p = sceneFromClip * clip;
          if (!std::isfinite(p.x) || !std::isfinite(p.y) || !std::isfinite(p.z) ||
              std::abs(p.w) < 0.000001f)
            continue;
          pos[0] = p.x / p.w;
          pos[1] = p.y / p.w;
          pos[2] = p.z / p.w;
        }
        float dir[3] = { 0.0f, 0.0f, 0.0f };
        if (light.Type == D3DLIGHT_SPOT) {
          const Vector4 clip = clipFromWorld *
            Vector4(light.Direction.x, light.Direction.y, light.Direction.z, 0.0f);
          if (!toScene(clip, dir, true))
            continue;
        }
        point.px = pos[0];
        point.py = pos[1];
        point.pz = pos[2];
        point.range = light.Range > 0.0f ? light.Range : 1e9f;
        point.dx = dir[0];
        point.dy = dir[1];
        point.dz = dir[2];
        point.cosOuter = std::cos(light.Phi * 0.5f);
        point.cr = light.Diffuse.r;
        point.cg = light.Diffuse.g;
        point.cb = light.Diffuse.b;
        point.falloff = light.Falloff;
        point.a0 = light.Attenuation0;
        point.a1 = light.Attenuation1;
        point.a2 = light.Attenuation2;
        point.spot = light.Type == D3DLIGHT_SPOT ? 1.0f : 0.0f;
        count++;
      }
    }

    const DWORD ambient = m_state.renderStates[D3DRS_AMBIENT];
    float ambientRgb[3] = {
      float((ambient >> 16) & 0xff) / 255.0f,
      float((ambient >> 8) & 0xff) / 255.0f,
      float(ambient & 0xff) / 255.0f,
    };
    const bool lightingOn = m_state.renderStates[D3DRS_LIGHTING] != 0;
    TraCapturedLights::instance().store(
      lightingOn, hasSun, sunDir, sunColor, ambientRgb, points, count);
  }

  void D3D9DeviceEx::CaptureTraDynamic(const void* data, uint32_t count,
    const uint16_t* indices, uint32_t indexCount) {
    static const bool enabled = env::getEnvVar("TRA_RT_BRIXELIZER") == "1";
    if (!enabled || !m_implicitSwapchain || !m_state.renderTargets[0] ||
        m_state.renderTargets[0]->GetCommonTexture()->GetImage() !=
          m_implicitSwapchain->GetBackBuffer(0)->GetCommonTexture()->GetImage() ||
        !count || !indexCount || indexCount % 3 ||
        indexCount > 200000 - m_traDynamicClip.size() ||
        indexCount > 600000 - m_traDynamicIndices.size())
      return;
    const auto* c = m_state.vsConsts->fConsts;
    const Matrix4 clipFromMesh = transpose(Matrix4(c[0], c[1], c[2], c[3]));
    const auto* bytes = static_cast<const uint8_t*>(data);
    const auto base = uint32_t(m_traDynamicClip.size());
    const auto previousIndices = m_traDynamicIndices.size();
    std::vector<uint32_t> remap(count, UINT32_MAX);
    for (uint32_t i = 0; i < indexCount; i++) {
      const auto index = indices[i];
      if (index >= count) {
        m_traDynamicClip.resize(base);
        m_traDynamicIndices.resize(previousIndices);
        return;
      }
      if (remap[index] == UINT32_MAX) {
        std::array<float, 3> position;
        std::memcpy(position.data(), bytes + index * 24, sizeof(position));
        const auto clip = clipFromMesh * Vector4(position[0], position[1], position[2], 1);
        if (!std::isfinite(clip.x) || !std::isfinite(clip.y) ||
            !std::isfinite(clip.z) || !std::isfinite(clip.w)) {
          m_traDynamicClip.resize(base);
          m_traDynamicIndices.resize(previousIndices);
          return;
        }
        remap[index] = uint32_t(m_traDynamicClip.size());
        m_traDynamicClip.push_back({clip.x, clip.y, clip.z, clip.w});
      }
      m_traDynamicIndices.push_back(remap[index]);
    }
  }

  void D3D9DeviceEx::FinishTraDynamic() {
    if (m_traRtFrame.mesh && !m_traDynamicIndices.empty()) {
      auto geometry = std::make_shared<TraRtDynamic>();
      geometry->vertices.reserve(m_traDynamicClip.size());
      for (const auto& clip : m_traDynamicClip) {
        const auto point = m_traRtFrame.sceneFromClip * Vector4(clip[0], clip[1], clip[2], clip[3]);
        if (!std::isfinite(point.w) || std::abs(point.w) < 0.000001f)
          break;
        geometry->vertices.push_back({point.x / point.w, point.y / point.w, point.z / point.w});
      }
      if (geometry->vertices.size() == m_traDynamicClip.size()) {
        geometry->indices = std::move(m_traDynamicIndices);
        m_traRtFrame.dynamic = std::move(geometry);
      }
    }
    m_traDynamicClip.clear();
    m_traDynamicIndices.clear();
  }

  static bool traCameraMatches(const Matrix4& a, const Matrix4& b) {
    for (size_t column = 0; column < 4; column++) {
      for (size_t row = 0; row < 4; row++) {
        const float scale = std::max({1.0f, std::abs(a[column][row]), std::abs(b[column][row])});
        if (!(std::abs(a[column][row] - b[column][row]) <= 0.001f * scale))
          return false;
      }
    }
    return true;
  }

  bool D3D9DeviceEx::IsMirrorWaterDraw(D3DPRIMITIVETYPE type, UINT primCount) {
    // Confirmed pool sheets: SHORT4 world terrain, SRCALPHA/INVSRCALPHA,
    // no depth write. Small 6/12-index sheets are valid water surfaces.
    if (m_state.vertexBuffers[0].stride != 20 || !m_implicitSwapchain || !m_state.renderTargets[0] ||
        m_state.renderTargets[0]->GetCommonTexture()->GetImage() !=
          m_implicitSwapchain->GetBackBuffer(0)->GetCommonTexture()->GetImage())
      return false;
    const bool blended = m_state.renderStates[D3DRS_ALPHABLENDENABLE] != 0;
    auto* tex0 = blended ? GetCommonTexture(m_state.textures[0]) : nullptr;
    // Pool material observed in the world renderer: textured alpha blend,
    // SRCALPHA / INVSRCALPHA, no depth write. A pool can be a two-triangle
    // quad; primitive count is not a material identifier. Geometry validation
    // below rejects nonplanar effects and records the actual surface plane.
    return type == D3DPT_TRIANGLELIST && primCount >= 2 && tex0 &&
      m_state.renderStates[D3DRS_SRCBLEND] == D3DBLEND_SRCALPHA &&
      m_state.renderStates[D3DRS_DESTBLEND] == D3DBLEND_INVSRCALPHA &&
      m_state.renderStates[D3DRS_COLORWRITEENABLE] == 15 &&
      !m_state.renderStates[D3DRS_ZWRITEENABLE];
  }

  bool D3D9DeviceEx::CaptureTraMirrorPlane(INT base, UINT first, UINT count) {
    // Water has ZWRITE disabled: opaque depth describes the pool floor.
    // Recover its actual plane from the indexed SHORT4 terrain geometry.
    const auto& stream = m_state.vertexBuffers[0];
    const auto* vb = GetCommonBuffer(stream.vertexBuffer);
    const auto* ib = GetCommonBuffer(m_state.indices);
    const auto& elements = m_state.vertexDecl->GetElements();
    const bool packedWorld = stream.stride == 20 && !elements.empty() && elements[0].Type == D3DDECLTYPE_SHORT4;
    const bool floatSurface = stream.stride == 32 && !elements.empty() && elements[0].Type == D3DDECLTYPE_FLOAT3;
    if (!m_traRtFrame.hierarchy || !m_state.vertexShader || (!packedWorld && !floatSurface) ||
        elements.empty() || elements[0].Stream != 0 || elements[0].Offset != 0 || !vb || !ib ||
        ib->Desc()->Format != D3D9Format::INDEX16 || count < 3 || count > 100000 ||
        (uint64_t(first) + count) * 2 > ib->Desc()->Size ||
        !vb->GetMappedSlice() || !ib->GetMappedSlice())
      return false;
    const auto* vertices = static_cast<const uint8_t*>(vb->GetMappedSlice()->mapPtr());
    const auto* indices = static_cast<const uint8_t*>(ib->GetMappedSlice()->mapPtr());
    if (!vertices || !indices)
      return false;
    const auto* c = m_state.vsConsts->fConsts;
    const Matrix4 transform = m_traRtFrame.sceneFromClip * transpose(Matrix4(c[0], c[1], c[2], c[3]));
    std::vector<std::array<float, 3>> points;
    points.reserve(count);
    for (UINT i = 0; i < count; ++i) {
      uint16_t index;
      std::memcpy(&index, indices + (uint64_t(first) + i) * 2, 2);
      const int64_t vertex = int64_t(base) + index;
      const uint64_t offset = stream.offset + uint64_t(vertex) * stream.stride;
      if (vertex < 0 || offset + (packedWorld ? 8 : 12) > vb->Desc()->Size)
        return false;
      Vector4 position;
      if (packedWorld) {
        std::array<int16_t, 4> raw;
        std::memcpy(raw.data(), vertices + offset, 8);
        position = Vector4(float(raw[0]), float(raw[1]), float(raw[2]), float(raw[3]));
      } else {
        std::array<float,3> raw;
        std::memcpy(raw.data(), vertices + offset, 12);
        position = Vector4(raw[0],raw[1],raw[2],1.f);
      }
      const auto v = transform * position;
      if (!std::isfinite(v.w) || std::abs(v.w) < 1e-6f)
        return false;
      std::array<float, 3> point{v.x / v.w, v.y / v.w, v.z / v.w};
      for (float value : point)
        if (!std::isfinite(value)) return false;
      points.push_back(point);
    }
    std::array<float, 4> plane{};
    for (UINT i = 0; i + 2 < count; i += 3) {
      const auto &a = points[i], &b = points[i+1], &c = points[i+2];
      const float ux=b[0]-a[0], uy=b[1]-a[1], uz=b[2]-a[2];
      const float vx=c[0]-a[0], vy=c[1]-a[1], vz=c[2]-a[2];
      float nx=uy*vz-uz*vy, ny=uz*vx-ux*vz, nz=ux*vy-uy*vx;
      const float length=std::sqrt(nx*nx+ny*ny+nz*nz);
      if (!(length > 0.001f)) continue;
      nx/=length; ny/=length; nz/=length;
      plane={nx,ny,nz,-(nx*a[0]+ny*a[1]+nz*a[2])};
      break;
    }
    if (plane[0]*plane[0]+plane[1]*plane[1]+plane[2]*plane[2] < 0.5f)
      return false;
    for (const auto& point : points)
      if (std::abs(plane[0]*point[0]+plane[1]*point[1]+plane[2]*point[2]+plane[3]) > 0.5f)
        return false;
    const auto& previous=m_traRtFrame.mirrorPlane;
    if (previous[0]*previous[0]+previous[1]*previous[1]+previous[2]*previous[2] > 0.5f) {
      const float sign = previous[0]*plane[0]+previous[1]*plane[1]+previous[2]*plane[2] < 0 ? -1.f : 1.f;
      for (size_t i=0; i<4; ++i)
        if (std::abs(previous[i]-plane[i]*sign) > (i==3 ? 0.5f : 0.001f)) return false;
    }
    if (m_traRtFrame.mirrorTriangles.size() + points.size() > 1536)
      return false;
    m_traRtFrame.mirrorPlane=plane;
    for (const auto& point : points)
      m_traRtFrame.mirrorTriangles.push_back({point[0],point[1],point[2],1.f});
    static std::unordered_set<std::string> reportedPlanes;
    const auto signature=str::format("stride ",stream.stride," indices ",count," plane ",plane[0]," ",plane[1]," ",plane[2]," ",plane[3]);
    if (reportedPlanes.size()<4 && reportedPlanes.insert(signature).second)
      Logger::info(str::format("TRA mirror: planar surface captured ",signature));
    return true;
  }

  bool D3D9DeviceEx::UseTraRtAlbedo() {
    // Baked-removal is reverted: the engine lights nothing through D3D
    // (SetLight count is always zero; all mood lives in pre-lit vertices),
    // so stripping the baked term left the composite nothing to relight
    // from and washed the image out. The composite now enhances the baked
    // base (occlusion, bounced GI, specular) instead of replacing it, so
    // the original shading and fog are always kept.
    return false;
  }

  void D3D9DeviceEx::AuditTraRtMaterial(uintptr_t caller) {
    static std::unordered_set<std::string> seen;
    if (!m_state.vertexShader || m_state.viewport.Width < 1280 || seen.size() >= 128)
      return;

    const auto* pixelShader = GetCommonShader(m_state.pixelShader);
    auto signature = str::format(std::hex, caller, std::dec, " stride ", m_state.vertexBuffers[0].stride,
      " ", GetCommonShader(m_state.vertexShader)->GetName(), " / ",
      pixelShader ? pixelShader->GetName() : "fixed-function",
      " blend=", m_state.renderStates[D3DRS_ALPHABLENDENABLE], "/", m_state.renderStates[D3DRS_SRCBLEND],
      "/", m_state.renderStates[D3DRS_DESTBLEND], " mask=", m_state.renderStates[D3DRS_COLORWRITEENABLE],
      " zwrite=", m_state.renderStates[D3DRS_ZWRITEENABLE]);
    for (uint32_t stage = 0; stage < 4; stage++) {
      const auto& state = m_state.textureStages[stage];
      signature += str::format(" stage", stage, "=", bool(m_state.textures[stage]), "/",
        state[DXVK_TSS_COLOROP], "/", state[DXVK_TSS_COLORARG1], "/",
        state[DXVK_TSS_COLORARG2], "/", state[DXVK_TSS_TEXCOORDINDEX]);
    }
    if (seen.insert(signature).second)
      Logger::info(str::format("TRA RT material: ", signature));
  }

  void D3D9DeviceEx::CaptureTraRtDraw(const VkDrawIndexedIndirectCommand& draw) {
    static const bool enabled = env::getEnvVar("TRA_RT_SCENE_CAPTURE") == "1";
    static const bool trace = [] {
      const auto view = env::getEnvVar("TRA_RT_VIEW");
      return view == "ao" || view == "lighting" || view == "pathtrace" ||
        !env::getEnvVar("TRA_RT_SCENE_FILE").empty();
    }();
    auto& scene = m_traRtScene;
    if (!enabled || !trace || scene.failed || m_traRtFrame.hierarchy || !m_state.vertexShader || !m_state.depthStencil ||
        draw.instanceCount != 1 || !draw.indexCount || draw.indexCount % 3 ||
        GetCommonShader(m_state.vertexShader)->GetTraWorldVariant() != 1 ||
        m_state.renderStates[D3DRS_ALPHABLENDENABLE])
      return;

    constexpr uint32_t maxIndices = 300000u * 3u;
    if (draw.indexCount > maxIndices - scene.indices.size())
      return;

    constexpr D3DVERTEXELEMENT9 layout[] = {
      {0, 0, D3DDECLTYPE_SHORT4, D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_POSITION, 0},
      {0, 8, D3DDECLTYPE_D3DCOLOR, D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_COLOR, 0},
      {0, 12, D3DDECLTYPE_SHORT2, D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_TEXCOORD, 0},
      {0, 16, D3DDECLTYPE_SHORT2, D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_TEXCOORD, 1}
    };
    const auto& elements = m_state.vertexDecl->GetElements();
    const auto& stream = m_state.vertexBuffers[0];
    const auto* vb = GetCommonBuffer(stream.vertexBuffer);
    const auto* ib = GetCommonBuffer(m_state.indices);
    if (stream.stride != 20 || elements.size() != std::size(layout) ||
        std::memcmp(elements.data(), layout, sizeof(layout)) || !vb || !ib ||
        stream.offset >= vb->Desc()->Size ||
        ib->Desc()->Format != D3D9Format::INDEX16 ||
        (uint64_t(draw.firstIndex) + draw.indexCount) * sizeof(uint16_t) > ib->Desc()->Size)
      return;

    const auto& vp = m_state.viewport;
    const auto* c = m_state.vsConsts->fConsts;
    const Matrix4 clipFromMesh = transpose(Matrix4(c[0], c[1], c[2], c[3]));
    const auto depth = m_state.depthStencil->GetCommonTexture()->GetImage();
    if (vp.X || vp.Y || vp.Width != depth->info().extent.width || vp.Height != depth->info().extent.height)
      return;
    const auto vertices = vb->GetMappedSlice();
    const auto indices = ib->GetMappedSlice();
    if (!vertices || !indices || !vertices->mapPtr() || !indices->mapPtr())
      return;

    const auto* vbBytes = static_cast<const uint8_t*>(vertices->mapPtr());
    const auto* ibBytes = static_cast<const uint8_t*>(indices->mapPtr()) + draw.firstIndex * sizeof(uint16_t);
    const auto fingerprint = [&] {
      uint64_t hash = (14695981039346656037ull ^ draw.indexCount) * 1099511628211ull;
      const uint32_t samples = std::min(draw.indexCount, 12u);
      for (uint32_t i = 0; i < samples; i++) {
        uint16_t index;
        const auto sample = i * (draw.indexCount - 1) / (samples - 1);
        std::memcpy(&index, ibBytes + sizeof(index) * sample, sizeof(index));
        const int64_t vertex = int64_t(draw.vertexOffset) + index;
        const uint64_t offset = stream.offset + uint64_t(vertex) * stream.stride;
        if (vertex < 0 || offset + 8 > vb->Desc()->Size)
          return uint64_t(0);
        for (uint32_t j = 0; j < 8; j++)
          hash = (hash ^ vbBytes[offset + j]) * 1099511628211ull;
      }
      return hash;
    };

    if (scene.hierarchy) {
      if (vp.Width != scene.viewport.Width || vp.Height != scene.viewport.Height ||
          vp.MinZ != scene.viewport.MinZ || vp.MaxZ != scene.viewport.MaxZ)
        return;
      const auto hash = fingerprint();
      const auto anchor = scene.anchors.find(hash);
      if (anchor == scene.anchors.end() || anchor->second.ambiguous)
        return;
      if (hash == scene.anchorFingerprint) {
        if (const auto inverse = tryInverse(clipFromMesh))
          m_traRtFrame = {scene.hierarchy, *inverse, scene.mesh};
        return;
      }
      // Two distinct anchors must agree before a replacement drives the camera.
      const auto camera = clipFromMesh * anchor->second.meshFromScene;
      if (scene.candidateFingerprint && hash != scene.candidateFingerprint &&
          traCameraMatches(camera, scene.candidateCamera)) {
        if (const auto inverse = tryInverse(camera)) {
          m_traRtFrame = {scene.hierarchy, *inverse, scene.mesh};
          if (!scene.alternateAnchorReported) {
            Logger::info("TRA RT: camera tracking confirmed by two captured terrain anchors");
            scene.alternateAnchorReported = true;
            TraOverlayStats::instance().tracking = true;
          }
        }
      }
      scene.candidateFingerprint = hash;
      scene.candidateCamera = camera;
      return;
    }

    if (scene.indices.empty()) {
      const auto inverse = tryInverse(clipFromMesh);
      const auto hash = fingerprint();
      if (!inverse || !vp.Width || !vp.Height || !hash)
        return;
      scene.sceneFromClip = *inverse;
      scene.clipFromScene = clipFromMesh;
      scene.viewport = vp;
      scene.anchorFingerprint = hash;
    }
    if (scene.viewport.Width != vp.Width || scene.viewport.Height != vp.Height ||
        scene.viewport.X != vp.X || scene.viewport.Y != vp.Y)
      return;

    // Normalize all mesh-local positions to the first draw's coordinate
    // system. Reject alternate projections that produce projective transforms.
    const auto sceneFromMesh = scene.sceneFromClip * clipFromMesh;
    if (std::abs(sceneFromMesh[0][3]) > 0.001f || std::abs(sceneFromMesh[1][3]) > 0.001f ||
        std::abs(sceneFromMesh[2][3]) > 0.001f || std::abs(sceneFromMesh[3][3] - 1.0f) > 0.001f)
      return;

    const size_t priorVertices = scene.vertices.size();
    const size_t priorIndices = scene.indices.size();
    scene.remap.clear();
    for (uint32_t i = 0; i < draw.indexCount; i++) {
      uint16_t index;
      std::memcpy(&index, ibBytes + sizeof(index) * i, sizeof(index));
      if (const auto known = scene.remap.find(index); known != scene.remap.end()) {
        scene.indices.push_back(known->second);
        continue;
      }

      const int64_t vertex = int64_t(draw.vertexOffset) + index;
      const uint64_t offset = stream.offset + uint64_t(vertex) * stream.stride;
      if (vertex < 0 || offset + 12 > vb->Desc()->Size)
        break;

      std::array<int16_t, 4> raw;
      std::memcpy(raw.data(), vbBytes + offset, sizeof(raw));
      const auto p = sceneFromMesh * Vector4(float(raw[0]), float(raw[1]), float(raw[2]), float(raw[3]));
      if (!std::isfinite(p.x) || !std::isfinite(p.y) || !std::isfinite(p.z) ||
          !std::isfinite(p.w) || std::abs(p.w) < 0.000001f)
        break;
      const auto output = uint32_t(scene.vertices.size());
      scene.vertices.push_back({p.x / p.w, p.y / p.w, p.z / p.w});
      uint32_t bgra;
      std::memcpy(&bgra, vbBytes + offset + 8, sizeof(bgra));
      const uint32_t rgba = (bgra & 0xff00ff00u) | ((bgra >> 16) & 0xffu) | ((bgra & 0xffu) << 16);
      scene.colors.push_back(rgba);
      scene.remap.emplace(index, output);
      scene.indices.push_back(output);
    }
    if (scene.indices.size() - priorIndices != draw.indexCount) {
      scene.indices.resize(priorIndices);
      scene.vertices.resize(priorVertices);
      scene.colors.resize(priorVertices);
      return;
    }
    if (const auto hash = fingerprint()) {
      if (const auto meshFromScene = tryInverse(sceneFromMesh)) {
        const auto [entry, inserted] = scene.anchors.try_emplace(hash, TraRtScene::Anchor{*meshFromScene});
        if (!inserted && !traCameraMatches(entry->second.meshFromScene, *meshFromScene))
          entry->second.ambiguous = true;
      }
    }
    scene.draws++;
  }

  void D3D9DeviceEx::FinishTraRtFrame() {
    auto& scene = m_traRtScene;
    if (scene.hierarchy) {
      scene.candidateFingerprint = 0;
      if (m_traRtFrame.hierarchy)
        scene.missedFrames = 0;
      else if (++scene.missedFrames >= 3) {
        scene.hierarchy = nullptr;
        scene.mesh = nullptr;
        scene.anchors.clear();
        scene.missedFrames = 0;
      }
      return;
    }
    if (scene.failed || scene.indices.empty())
      return;
    if (scene.indices.size() >= 384) {
      const auto vertexBytes = scene.vertices.size() * sizeof(scene.vertices[0]);
      try {
        const tra::Bvh bvh(scene.vertices, scene.indices, &scene.colors);
        if (!bvh.words().empty()) {
          DxvkBufferCreateInfo info = {};
          info.size = bvh.words().size() * sizeof(tra::BvhWord);
          info.usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;
          info.stages = VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT;
          info.access = VK_ACCESS_SHADER_READ_BIT;
          info.debugName = "TRA static world ray tracing BVH";
          auto buffer = m_dxvkDevice->createBuffer(info, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
            VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
          auto* data = buffer->mapPtr(0);
          if (!data)
            throw DxvkError("TRA: BVH upload buffer is unmapped");
          std::memcpy(data, bvh.words().data(), info.size);
          scene.hierarchy = std::move(buffer);
          if (env::getEnvVar("TRA_RT_BACKEND") == "radeon") {
            try {
              const auto upload = [this] (const void* data, size_t size, const char* name) {
                DxvkBufferCreateInfo info = {};
                info.size = size;
                info.usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;
                info.stages = VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT;
                info.access = VK_ACCESS_SHADER_READ_BIT;
                info.debugName = name;
                auto buffer = m_dxvkDevice->createBuffer(info,
                  VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
                if (!buffer->mapPtr(0))
                  throw DxvkError("TRA: Radeon Rays mesh buffer is unmapped");
                std::memcpy(buffer->mapPtr(0), data, size);
                return buffer;
              };
              Rc<TraRtMesh> mesh = new TraRtMesh();
              mesh->vertexCount = uint32_t(scene.vertices.size());
              mesh->indexCount = uint32_t(scene.indices.size());
              mesh->vertices = upload(scene.vertices.data(), vertexBytes, "TRA Radeon mesh vertices");
              mesh->indices = upload(scene.indices.data(), scene.indices.size() * sizeof(uint32_t), "TRA Radeon mesh indices");
              scene.mesh = std::move(mesh);
            } catch (const DxvkError& error) {
              Logger::warn(error.message());
            }
          }
          m_traRtFrame = {scene.hierarchy, scene.sceneFromClip, scene.mesh};
          if (!scene.reported) {
            Logger::info(str::format("TRA RT BVH: ", scene.draws, " draws, ", bvh.faceCount(),
              " triangles, ", info.size, " Vulkan buffer bytes"));
            scene.reported = true;
            auto& overlay = TraOverlayStats::instance();
            overlay.bvhDraws = scene.draws;
            overlay.bvhTris = bvh.faceCount();
            overlay.bvhBytes = info.size;
          }
        }

        const auto output = env::getEnvVar("TRA_RT_SCENE_FILE");
        if (!output.empty() && !scene.exported) {
          scene.exported = true;
          std::ofstream file(std::filesystem::u8path(output), std::ios::binary | std::ios::trunc);
          const std::array<uint32_t, 4> counts = {
            uint32_t(scene.vertices.size()), uint32_t(scene.indices.size()), scene.viewport.Width, scene.viewport.Height
          };
          file.write("TRASCNE1", 8);
          file.write(reinterpret_cast<const char*>(counts.data()), sizeof(counts));
          file.write(reinterpret_cast<const char*>(&scene.clipFromScene), sizeof(Matrix4));
          file.write(reinterpret_cast<const char*>(scene.vertices.data()), vertexBytes);
          file.write(reinterpret_cast<const char*>(scene.indices.data()), scene.indices.size() * sizeof(uint32_t));
          if (!file)
            Logger::warn("TRA: Could not write the ray tracing scene export");
        }
      } catch (const DxvkError& error) {
        scene.failed = true;
        scene.hierarchy = nullptr;
        m_traRtFrame = {};
        Logger::warn(error.message());
      } catch (const std::bad_alloc&) {
        scene.failed = true;
        scene.hierarchy = nullptr;
        m_traRtFrame = {};
        Logger::warn("TRA: Could not allocate static world ray tracing BVH");
      }
    }
    scene.vertices.clear();
    scene.colors.clear();
    scene.indices.clear();
    scene.remap.clear();
    if (!scene.hierarchy)
      scene.anchors.clear();
    scene.draws = 0;
  }

}

