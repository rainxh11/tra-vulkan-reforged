#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <vector>

namespace tra::character {

struct Position {
    float x, y, z;
    Position operator+(Position r) const { return {x+r.x, y+r.y, z+r.z}; }
    Position operator-(Position r) const { return {x-r.x, y-r.y, z-r.z}; }
    Position operator*(float s) const { return {x*s, y*s, z*s}; }
};

inline float dot(Position a, Position b) {
    return a.x*b.x + a.y*b.y + a.z*b.z;
}

inline Position cross(Position a, Position b) {
    return {a.y*b.z - a.z*b.y, a.z*b.x - a.x*b.z, a.x*b.y - a.y*b.x};
}

struct Vertex {
    Position p;
    uint32_t color;
    float u, v;
};
static_assert(sizeof(Vertex) == 24);

inline bool tagged(float value) {
    float magnitude = std::abs(value);
    uint32_t bits;
    std::memcpy(&bits, &value, sizeof(bits));
    return ((magnitude >= 64 && magnitude <= 524288) || value == 1048576) && !(bits & 0xffff);
}

inline float decode(float value) {
    return value == 1048576 ? 0 : value * (1.f / 65536.f);
}

inline uint32_t average_color(uint32_t a, uint32_t b, uint32_t c, unsigned count) {
    if (a == b && (count == 2 || b == c))
        return a;
    uint32_t result = 0;
    for (unsigned shift = 0; shift < 32; shift += 8) {
        const auto sum = ((a >> shift) & 255) + ((b >> shift) & 255) + ((c >> shift) & 255);
        result |= ((sum + count / 2) / count) << shift;
    }
    return result;
}

inline Vertex midpoint(const Vertex& a, const Vertex& b) {
    return {(a.p+b.p)*.5f, average_color(a.color,b.color,0,2), (a.u+b.u)*.5f, (a.v+b.v)*.5f};
}

struct Edge {
    uint32_t a, b, slot;
    uint32_t key() const { return (a << 16) | b; }
};

// Cached topology uses local vertex indices. Repeated skinned draws need only
// update positions and colors before copying vertices to the upload buffer.
struct Topology {
    struct EdgeMidpoint {
        uint16_t a, b;
        bool shared;
    };

    std::vector<uint16_t> input;
    std::vector<uint16_t> originals;
    std::vector<EdgeMidpoint> edges;
    std::vector<std::array<uint16_t, 3>> faces;
    std::vector<uint16_t> indices;
    uint32_t sourceVertices = 0;
    uint64_t lastUsed = 0;

    bool build(const Vertex* source, uint32_t vertexCount, const uint16_t* inputFaces, uint32_t count) {
        input.clear();
        originals.clear();
        indices.clear();
        edges.clear();

        std::vector<uint16_t> remap(vertexCount, UINT16_MAX);
        std::vector<Edge> sorted;
        std::vector<uint16_t> midpoints(size_t(count) * 3);
        faces.resize(count);
        sorted.reserve(midpoints.size());
        for (uint32_t i = 0; i < count; ++i) {
            const auto* face = inputFaces + 3 * i;
            for (unsigned j = 0; j < 3; ++j) {
                const auto id = face[j];
                if (id >= vertexCount)
                    return false;
                if (remap[id] == UINT16_MAX) {
                    if (!tagged(source[id].u) || !tagged(source[id].v))
                        return false;
                    remap[id] = static_cast<uint16_t>(originals.size());
                    originals.push_back(id);
                }
                faces[i][j] = remap[id];
            }
            for (unsigned j = 0; j < 3; ++j) {
                const auto id = faces[i][j];
                const auto adjacent = faces[i][(j + 1) % 3];
                sorted.push_back({(std::min)(id, adjacent), (std::max)(id, adjacent), 3 * i + j});
            }
        }

        std::sort(sorted.begin(), sorted.end(), [](const Edge& a, const Edge& b) { return a.key() < b.key(); });
        for (size_t i = 0; i < sorted.size();) {
            const auto& edge = sorted[i];
            size_t end = i + 1;
            while (end < sorted.size() && sorted[end].key() == edge.key())
                ++end;
            const auto vertex = static_cast<uint16_t>(originals.size() + edges.size());
            edges.push_back({static_cast<uint16_t>(edge.a), static_cast<uint16_t>(edge.b), end == i + 2});
            for (; i < end; ++i)
                midpoints[sorted[i].slot] = vertex;
        }

        indices.reserve(size_t(count) * 24);
        const auto interiors = originals.size() + edges.size();
        for (uint32_t i = 0; i < count; ++i) {
            const auto [a, b, c] = faces[i];
            const auto ab = midpoints[3 * i], bc = midpoints[3 * i + 1], ca = midpoints[3 * i + 2];
            const auto center = static_cast<uint16_t>(interiors + 2 * i);
            const auto inner = static_cast<uint16_t>(center + 1);
            const std::array<uint16_t, 24> triangles{
                center, inner, ab, inner, a, ab, center, ab, b, center, b, bc,
                center, bc, c, center, c, ca, center, ca, inner, inner, ca, a
            };
            indices.insert(indices.end(), triangles.begin(), triangles.end());
        }
        input.assign(inputFaces, inputFaces + 3 * count);
        sourceVertices = vertexCount;
        return true;
    }
};

struct Refinement {
    std::vector<Vertex> vertices;
    const std::vector<uint16_t>* indices = nullptr;

    bool build(const Vertex* source, uint32_t vertexCount, const uint16_t* faces, uint32_t count) {
        // At worst there are 3 original vertices, 3 edge midpoints and 2
        // interior vertices per independent triangle.
        if (!count || count > UINT16_MAX / 8 || !vertexCount || vertexCount > 21845)
            return false;
        auto* topology = find_topology(source, vertexCount, faces, count);
        if (!topology)
            return false;

        indices = &topology->indices;
        const auto originals = topology->originals.size();
        const auto interiors = originals + topology->edges.size();
        vertices.resize(interiors + 2 * count);
        normals.assign(originals, {});
        for (size_t i = 0; i < originals; ++i) {
            auto v = source[topology->originals[i]];
            v.u = decode(v.u);
            v.v = decode(v.v);
            vertices[i] = v;
        }
        for (const auto& [a, b, c] : topology->faces) {
            const auto p = vertices[a].p;
            const auto normal = cross(vertices[b].p - p, vertices[c].p - p);
            normals[a] = normals[a] + normal;
            normals[b] = normals[b] + normal;
            normals[c] = normals[c] + normal;
        }
        for (auto& normal : normals) {
            const float length = std::sqrt(dot(normal, normal));
            normal = length > 0 && std::isfinite(length) ? normal * (1.f / length) : Position{};
        }

        // Curve interior edges while leaving draw and material boundaries
        // linear. Adjacent faces in the batch share the same edge vertex.
        for (size_t i = 0; i < topology->edges.size(); ++i) {
            const auto& [ia, ib, shared] = topology->edges[i];
            const auto& a = vertices[ia];
            const auto& b = vertices[ib];
            auto m = midpoint(a, b);
            const auto n1 = normals[ia], n2 = normals[ib];
            if (shared && dot(n1, n2) > .65f) {
                const auto d = b.p - a.p;
                m.p = m.p + (n2 * dot(d, n2) - n1 * dot(d, n1)) * .075f;
            }
            vertices[originals + i] = m;
        }
        for (uint32_t i = 0; i < count; ++i) {
            const auto [a, b, c] = topology->faces[i];
            const auto* triangles = topology->indices.data() + size_t(i) * 24;
            const auto& va = vertices[a];
            const auto& vb = vertices[b];
            const auto& vc = vertices[c];
            const Vertex center{
                (vertices[triangles[2]].p + vertices[triangles[13]].p + vertices[triangles[17]].p) * (1.f / 3.f),
                average_color(va.color, vb.color, vc.color, 3),
                (va.u + vb.u + vc.u) * (1.f / 3.f), (va.v + vb.v + vc.v) * (1.f / 3.f)
            };
            vertices[interiors + 2 * i] = center;
            vertices[interiors + 2 * i + 1] = midpoint(center, va);
        }
        return true;
    }

private:
    std::array<Topology, 48> cache;
    std::vector<Position> normals;
    uint64_t serial = 0;

    Topology* find_topology(const Vertex* source, uint32_t vertexCount, const uint16_t* faces, uint32_t count) {
        const size_t indexCount = size_t(count) * 3;
        auto* oldest = &cache.front();
        for (auto& entry : cache) {
            if (entry.input.size() == indexCount && entry.sourceVertices == vertexCount &&
                !std::memcmp(entry.input.data(), faces, indexCount * sizeof(*faces))) {
                entry.lastUsed = ++serial;
                return &entry;
            }
            if (entry.lastUsed < oldest->lastUsed)
                oldest = &entry;
        }
        if (!oldest->build(source, vertexCount, faces, count)) {
            oldest->lastUsed = 0;
            return nullptr;
        }
        oldest->lastUsed = ++serial;
        return oldest;
    }
};

} // namespace tra::character
