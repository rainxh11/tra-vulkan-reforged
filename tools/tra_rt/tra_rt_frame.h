#pragma once

#include "dxvk_buffer.h"
#include "../util/util_matrix.h"
#include <memory>
#include <vector>
#include <array>

namespace dxvk {
  struct TraRtDynamic {
    std::vector<std::array<float, 3>> vertices;
    std::vector<uint32_t> indices;
  };

  struct TraRtMesh : RcObject {
    Rc<DxvkBuffer> vertices, indices;
    uint32_t vertexCount = 0, indexCount = 0;
  };

  struct TraRtFrame {
    Rc<DxvkBuffer> hierarchy;
    Matrix4 sceneFromClip;
    Rc<TraRtMesh> mesh;
    std::shared_ptr<TraRtDynamic> dynamic;
    std::array<float, 4> mirrorPlane = {};
    std::vector<std::array<float, 4>> mirrorTriangles;
  };

}
