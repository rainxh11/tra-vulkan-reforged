#pragma once
#include <cstdint>

namespace tra_gi {
  constexpr uint32_t maxDynamicVertices = 200000;
  constexpr uint32_t maxDynamicIndices = 600000;
  // One in-flight frame. Odd timeline values hand ownership to the worker;
  // the next even value returns both GI planes to the game.
  struct Control {
    uint32_t width, height;
    volatile long status; // 0 starting, 1 ready, -1 failed
    volatile long stop;
    float sceneFromClip[16];
    uint32_t dynamicVertices, dynamicIndices;
    float vertices[maxDynamicVertices][3];
    uint32_t indices[maxDynamicIndices];
  };

  constexpr uint64_t depthOffset(uint64_t) { return 0; }
  constexpr uint64_t normalOffset(uint64_t pixels) { return pixels * 4; }
  constexpr uint64_t colorOffset(uint64_t pixels) { return pixels * 8; }
  constexpr uint64_t motionOffset(uint64_t pixels) { return pixels * 16; }
  constexpr uint64_t inputSize(uint64_t pixels) { return pixels * 24; }
  constexpr uint64_t diffuseOffset(uint64_t pixels) { return inputSize(pixels); }
  constexpr uint64_t specularOffset(uint64_t pixels) { return pixels * 32; }
  constexpr uint64_t shadowOffset(uint64_t pixels) { return pixels * 40; }
  constexpr uint64_t byteSize(uint64_t pixels) { return pixels * 44; }
  constexpr uint64_t outputSize(uint64_t pixels) { return pixels * 28; }
  constexpr uint64_t matrixSize = 16 * sizeof(float);
  static_assert(sizeof(Control) == 88 + maxDynamicVertices * 12 + maxDynamicIndices * 4);
}
