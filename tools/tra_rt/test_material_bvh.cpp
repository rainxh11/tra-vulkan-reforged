#include <cassert>
#include <cmath>
#include <iostream>
#include "tra_rt_bvh.h"

int main() {
  std::vector<dxvk::tra::Position> positions;
  std::vector<uint32_t> indices, colors;
  for (uint32_t t=0; t<19; ++t) {
    const float x=float((t*7)%19)*10.f;
    for (auto p : {dxvk::tra::Position{x,0,0}, {x+1,0,0}, {x,1,0}}) {
      indices.push_back(uint32_t(positions.size()));
      positions.push_back(p);
      colors.push_back(0xff000000u | uint32_t(x));
    }
  }
  // Degenerate geometry must not create payloads or disturb index correspondence.
  indices.insert(indices.end(), {0,0,0});
  dxvk::tra::Bvh bvh(positions, indices, &colors);
  assert(bvh.faceCount()==19);
  const auto& words=bvh.words();
  std::vector<uint32_t> stack{0};
  uint32_t count=0;
  while (!stack.empty()) {
    auto node=stack.back(); stack.pop_back();
    if (!(words[node][3]&0x80000000u)) {
      stack.push_back(words[node][3]); stack.push_back(words[node+1][3]); continue;
    }
    uint32_t first=words[node][3]&0x7fffffffu;
    for (uint32_t t=0;t<words[node+1][3];++t) {
      float x;
      std::memcpy(&x,words[first+t*3].data(),sizeof(x));
      const auto expected=0xff000000u | uint32_t(std::round(x));
      for (uint32_t k=0;k<3;++k) assert(words[first+t*3+k][3]==expected);
      ++count;
    }
  }
  assert(count==19);
  std::vector<dxvk::tra::Position> triangle{{0,0,0},{1,0,0},{0,1,0}};
  std::vector<uint32_t> triangleIndices{0,1,2}, wrongColors{1};
  dxvk::tra::Bvh fallback(triangle,triangleIndices,&wrongColors);
  assert(fallback.words()[2][3]==0xffffffffu);
  std::cout << "PASS: reordered triangle colors, degenerate exclusion, missing-color fallback\n";
}
