#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <limits>
#include <optional>
#include <span>
#include <unordered_map>
#include <vector>

namespace tra::geometry {

inline constexpr unsigned max_subdivision_levels = 16;

struct Vertex {
    std::array<float, 3> position, normal;
    std::array<float, 2> uv;
};

struct Mesh {
    std::vector<Vertex> vertices;
    std::vector<std::uint32_t> indices;
};

// Linear subdivision validates topology and attributes before a curved
// replacement path is enabled. Duplicated seam indices stay independent.
inline std::optional<Mesh> subdivide(std::span<const Vertex> vertices,
                                    std::span<const std::uint32_t> indices,
                                    unsigned levels,
                                    std::size_t triangle_budget,
                                    std::size_t vertex_budget) {
    if (levels < 1 || levels > max_subdivision_levels || indices.empty() || indices.size() % 3 != 0 ||
        vertices.size() > vertex_budget ||
        std::any_of(indices.begin(), indices.end(), [&](auto i) { return i >= vertices.size(); }))
        return std::nullopt;
    // Work backward from the limits so 16 levels never require representing
    // a growth factor of 4^16 in a 32-bit size_t.
    auto allowed_triangles = (std::min)(triangle_budget, std::vector<std::uint32_t>{}.max_size() / 3);
    for (unsigned level = 0; level < levels; ++level)
        allowed_triangles /= 4;
    if (indices.size() / 3 > allowed_triangles)
        return std::nullopt;

    Mesh mesh{{vertices.begin(), vertices.end()}, {indices.begin(), indices.end()}};
    for (unsigned level = 0; level < levels; ++level) {
        std::vector<std::uint32_t> next;
        next.reserve(mesh.indices.size() * 4);
        std::unordered_map<std::uint64_t, std::uint32_t> edges;
        const auto midpoint = [&](std::uint32_t a, std::uint32_t b) -> std::optional<std::uint32_t> {
            const auto key = (std::uint64_t{(std::min)(a, b)} << 32) | (std::max)(a, b);
            if (auto found = edges.find(key); found != edges.end())
                return found->second;
            if (mesh.vertices.size() >= vertex_budget ||
                mesh.vertices.size() >= (std::numeric_limits<std::uint32_t>::max)())
                return std::nullopt;
            const auto& left = mesh.vertices[a];
            const auto& right = mesh.vertices[b];
            Vertex result{};
            for (std::size_t i = 0; i < 3; ++i) {
                result.position[i] = (left.position[i] + right.position[i]) * 0.5f;
                result.normal[i] = (left.normal[i] + right.normal[i]) * 0.5f;
            }
            const auto length = std::hypot(result.normal[0], result.normal[1], result.normal[2]);
            if (!(length > 0.0f) || !std::isfinite(length))
                return std::nullopt;
            for (auto& component : result.normal)
                component /= length;
            for (std::size_t i = 0; i < 2; ++i)
                result.uv[i] = (left.uv[i] + right.uv[i]) * 0.5f;
            const auto index = static_cast<std::uint32_t>(mesh.vertices.size());
            mesh.vertices.push_back(result);
            edges.emplace(key, index);
            return index;
        };
        for (std::size_t i = 0; i < mesh.indices.size(); i += 3) {
            const auto a = mesh.indices[i], b = mesh.indices[i+1], c = mesh.indices[i+2];
            if (a == b || b == c || c == a)
                return std::nullopt;
            const auto ab = midpoint(a,b), bc = midpoint(b,c), ca = midpoint(c,a);
            if (!ab || !bc || !ca)
                return std::nullopt;
            const std::uint32_t triangles[] = {a,*ab,*ca, *ab,b,*bc, *ca,*bc,c, *ab,*bc,*ca};
            next.insert(next.end(), std::begin(triangles), std::end(triangles));
        }
        mesh.indices.swap(next);
    }
    return mesh;
}

} // namespace tra::geometry
