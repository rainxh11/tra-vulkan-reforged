#pragma once

#include <algorithm>
#include <array>
#include <cstring>
#include <cstdint>
#include <limits>
#include <vector>

namespace dxvk::tra {

  using Position = std::array<float, 3>;
  using BvhWord = std::array<uint32_t, 4>;

  class Bvh {
    struct Face {
      std::array<uint32_t, 3> corners;
      Position low, high, center;
    };

    const std::vector<Position>& m_positions;
    const std::vector<uint32_t>* m_colors;
    std::vector<Face> m_faces;
    std::vector<BvhWord> m_words;

    uint32_t build(std::vector<Face>::iterator begin, std::vector<Face>::iterator end) {
      constexpr float inf = std::numeric_limits<float>::infinity();
      Position low{inf, inf, inf}, high{-inf, -inf, -inf};
      Position centerLow = low, centerHigh = high;
      for (auto it = begin; it != end; it++) {
        const auto& face = *it;
        for (uint32_t axis = 0; axis < 3; axis++) {
          low[axis] = std::min(low[axis], face.low[axis]);
          high[axis] = std::max(high[axis], face.high[axis]);
          centerLow[axis] = std::min(centerLow[axis], face.center[axis]);
          centerHigh[axis] = std::max(centerHigh[axis], face.center[axis]);
        }
      }

      const auto index = uint32_t(m_words.size());
      m_words.resize(size_t(index) + 2);
      uint32_t first, second;
      if (end - begin <= 6) {
        first = uint32_t(m_words.size()) | 0x80000000u;
        second = uint32_t(end - begin);
        for (auto it = begin; it != end; it++) {
          for (auto i : it->corners) {
            const auto& p = m_positions[i];
            m_words.push_back(word(p, m_colors ? (*m_colors)[i] : 0xffffffffu));
          }
        }
      } else {
        uint32_t axis = 0;
        for (uint32_t candidate = 1; candidate < 3; candidate++) {
          if (centerHigh[candidate] - centerLow[candidate] > centerHigh[axis] - centerLow[axis])
            axis = candidate;
        }
        const auto middle = begin + (end - begin) / 2;
        std::nth_element(begin, middle, end,
          [axis] (const Face& a, const Face& b) { return a.center[axis] < b.center[axis]; });
        first = build(begin, middle);
        second = build(middle, end);
      }
      m_words[index] = word(low, first);
      m_words[index + 1] = word(high, second);
      return index;
    }

    static BvhWord word(const Position& p, uint32_t value) {
      BvhWord result{};
      std::memcpy(result.data(), p.data(), 3 * sizeof(float));
      result[3] = value;
      return result;
    }

  public:
    Bvh(const std::vector<Position>& positions, const std::vector<uint32_t>& indices,
        const std::vector<uint32_t>* colors = nullptr)
    : m_positions(positions), m_colors(colors && colors->size() == positions.size() ? colors : nullptr) {
      m_faces.reserve(indices.size() / 3);
      for (size_t i = 0; i + 2 < indices.size(); i += 3) {
        Face face = {};
        std::copy_n(indices.begin() + i, 3, face.corners.begin());
        const auto& a = positions[face.corners[0]];
        const auto& b = positions[face.corners[1]];
        const auto& c = positions[face.corners[2]];
        Position ab, ac;
        for (uint32_t axis = 0; axis < 3; axis++) {
          ab[axis] = b[axis] - a[axis];
          ac[axis] = c[axis] - a[axis];
          face.low[axis] = std::min({a[axis], b[axis], c[axis]});
          face.high[axis] = std::max({a[axis], b[axis], c[axis]});
          face.center[axis] = face.low[axis] * 0.5f + face.high[axis] * 0.5f;
        }
        const Position normal{ab[1]*ac[2] - ab[2]*ac[1], ab[2]*ac[0] - ab[0]*ac[2], ab[0]*ac[1] - ab[1]*ac[0]};
        if (normal[0] || normal[1] || normal[2])
          m_faces.push_back(face);
      }
      if (!m_faces.empty()) {
        m_words.reserve(m_faces.size() * 4);
        build(m_faces.begin(), m_faces.end());
      }
    }

    const std::vector<BvhWord>& words() const { return m_words; }
    size_t faceCount() const { return m_faces.size(); }
  };

}
