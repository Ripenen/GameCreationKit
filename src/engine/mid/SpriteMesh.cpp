#include "mid/SpriteMesh.hpp"

#include <mapbox/earcut.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <unordered_map>
#include <utility>
#include <vector>

namespace gck {
namespace {

using Point2 = std::array<float, 2>;
using Ring = std::vector<Point2>;

SpriteMesh BuildQuadMesh() {
    return {
        .vertices = {{0.0f, 0.0f}, {1.0f, 0.0f}, {0.0f, 1.0f}, {1.0f, 1.0f}},
        .indices = {0, 1, 2, 2, 1, 3},
    };
}

constexpr std::uint64_t PackGridPoint(std::uint32_t x, std::uint32_t y) noexcept {
    return (static_cast<std::uint64_t>(y) << 32) | static_cast<std::uint64_t>(x);
}

constexpr std::uint32_t UnpackX(std::uint64_t packed) noexcept {
    return static_cast<std::uint32_t>(packed & 0xFFFFFFFFu);
}

constexpr std::uint32_t UnpackY(std::uint64_t packed) noexcept {
    return static_cast<std::uint32_t>(packed >> 32);
}

double SignedArea2(const Ring& ring) noexcept {
    const std::size_t n = ring.size();
    if (n < 3) {
        return 0.0;
    }
    double area2 = 0.0;
    for (std::size_t i = 0; i < n; ++i) {
        const Point2& a = ring[i];
        const Point2& b = ring[(i + 1) % n];
        area2 += static_cast<double>(a[0]) * b[1] - static_cast<double>(b[0]) * a[1];
    }
    return area2;
}

float DistSquared(const Point2& a, const Point2& b) noexcept {
    const float dx = a[0] - b[0];
    const float dy = a[1] - b[1];
    return dx * dx + dy * dy;
}

// Signed distance metric from p to directed segment a->b in +X right, +Y down.
// Solid interior is on the RIGHT (cross > 0), empty exterior is on the LEFT (cross < 0).
struct SegmentDeviation {
    float distSq;
    bool clipsSolid;
};

SegmentDeviation EvaluateDeviation(const Point2& p, const Point2& a, const Point2& b) noexcept {
    const float vx = b[0] - a[0];
    const float vy = b[1] - a[1];
    const float wx = p[0] - a[0];
    const float wy = p[1] - a[1];
    const float lenSq = vx * vx + vy * vy;
    if (lenSq <= 1e-12f) {
        return {wx * wx + wy * wy, true};
    }
    const float t = std::clamp((wx * vx + wy * vy) / lenSq, 0.0f, 1.0f);
    const float projX = a[0] + t * vx;
    const float projY = a[1] + t * vy;
    const float dx = p[0] - projX;
    const float dy = p[1] - projY;
    const float cross = vx * wy - vy * wx;
    // If p lies on the LEFT (empty side, cross < 0), replacing chain with chord a->b shifts the boundary
    // into the solid region and clips p.
    return {dx * dx + dy * dy, cross < -1e-5f};
}

Ring CleanRing(const Ring& input) {
    Ring dedup;
    dedup.reserve(input.size());
    for (const Point2& p : input) {
        if (dedup.empty() || DistSquared(dedup.back(), p) > 1e-8f) {
            dedup.push_back(p);
        }
    }
    while (dedup.size() > 1 && DistSquared(dedup.front(), dedup.back()) <= 1e-8f) {
        dedup.pop_back();
    }
    if (dedup.size() < 3) {
        return dedup;
    }

    // Collapse collinear vertices along straight edges without changing geometry.
    Ring current = std::move(dedup);
    Ring next;
    next.reserve(current.size());
    bool changed = true;
    while (changed && current.size() >= 3) {
        changed = false;
        next.clear();
        const std::size_t n = current.size();
        for (std::size_t i = 0; i < n; ++i) {
            const Point2& prev = current[(i + n - 1) % n];
            const Point2& curr = current[i];
            const Point2& succ = current[(i + 1) % n];
            const float abx = curr[0] - prev[0];
            const float aby = curr[1] - prev[1];
            const float bcx = succ[0] - curr[0];
            const float bcy = succ[1] - curr[1];
            const float cross = std::abs(abx * bcy - aby * bcx);
            const float dot = abx * bcx + aby * bcy;
            if (cross <= 1e-5f && dot >= 0.0f) {
                changed = true;
                continue;
            }
            next.push_back(curr);
        }
        current.swap(next);
    }
    return current;
}

void SimplifyOpenChain(const std::vector<Point2>& chain, float expandEpsilonSq, float clipEpsilonSq,
    std::vector<Point2>& out) {
    const std::size_t n = chain.size();
    if (n <= 2) {
        out.insert(out.end(), chain.begin(), chain.end());
        return;
    }

    std::vector<std::uint8_t> keep(n, 0);
    keep.front() = 1;
    keep.back() = 1;

    std::vector<std::pair<std::size_t, std::size_t>> stack;
    stack.emplace_back(0, n - 1);
    while (!stack.empty()) {
        const auto [first, last] = stack.back();
        stack.pop_back();
        if (last <= first + 1) {
            continue;
        }

        float worstScore = 0.0f;
        std::size_t split = first;
        for (std::size_t i = first + 1; i < last; ++i) {
            const auto dev = EvaluateDeviation(chain[i], chain[first], chain[last]);
            const float limitSq = dev.clipsSolid ? clipEpsilonSq : expandEpsilonSq;
            if (dev.distSq > limitSq) {
                // Prioritize violations by normalized excess so clipping pixels are always resolved first.
                const float score = dev.distSq / std::max(limitSq, 1e-6f);
                if (score > worstScore) {
                    worstScore = score;
                    split = i;
                }
            }
        }
        if (worstScore > 0.0f) {
            keep[split] = 1;
            stack.emplace_back(first, split);
            stack.emplace_back(split, last);
        }
    }

    for (std::size_t i = 0; i < n; ++i) {
        if (keep[i]) {
            out.push_back(chain[i]);
        }
    }
}

Ring SimplifyClosedPolygon(const Ring& ring, float epsilon) {
    const std::size_t n = ring.size();
    if (n <= 3 || epsilon <= 0.0f) {
        return ring;
    }

    // Pick a stable diameter chord (A, B) so closed-loop RDP does not depend on index 0.
    std::size_t idxA = 0;
    float bestDist = -1.0f;
    for (std::size_t i = 1; i < n; ++i) {
        const float d = DistSquared(ring[0], ring[i]);
        if (d > bestDist) {
            bestDist = d;
            idxA = i;
        }
    }
    std::size_t idxB = idxA;
    bestDist = -1.0f;
    for (std::size_t i = 0; i < n; ++i) {
        const float d = DistSquared(ring[idxA], ring[i]);
        if (d > bestDist) {
            bestDist = d;
            idxB = i;
        }
    }
    if (idxA == idxB) {
        return ring;
    }

    std::vector<Point2> chain1;
    for (std::size_t i = idxA;; i = (i + 1) % n) {
        chain1.push_back(ring[i]);
        if (i == idxB) {
            break;
        }
    }

    std::vector<Point2> chain2;
    for (std::size_t i = idxB;; i = (i + 1) % n) {
        chain2.push_back(ring[i]);
        if (i == idxA) {
            break;
        }
    }

    // Conservative RDP: allow full epsilon expansion into transparent space, while keeping inward clipping
    // tightly bounded (<= 0.25 px, well outside texel centers at +0.5 px) so opaque pixels are never cut off.
    const float expandEpsilonSq = epsilon * epsilon;
    const float clipEpsilon = std::min(epsilon, 0.25f);
    const float clipEpsilonSq = clipEpsilon * clipEpsilon;

    std::vector<Point2> simp1;
    std::vector<Point2> simp2;
    simp1.reserve(chain1.size());
    simp2.reserve(chain2.size());
    SimplifyOpenChain(chain1, expandEpsilonSq, clipEpsilonSq, simp1);
    SimplifyOpenChain(chain2, expandEpsilonSq, clipEpsilonSq, simp2);

    Ring merged;
    merged.reserve(simp1.size() + simp2.size());
    merged.insert(merged.end(), simp1.begin(), simp1.end());
    if (simp2.size() > 2) {
        merged.insert(merged.end(), simp2.begin() + 1, simp2.end() - 1);
    }
    return CleanRing(merged);
}

bool PointInRing(const Point2& p, const Ring& ring) noexcept {
    bool inside = false;
    const std::size_t n = ring.size();
    for (std::size_t i = 0, j = n - 1; i < n; j = i++) {
        const float xi = ring[i][0], yi = ring[i][1];
        const float xj = ring[j][0], yj = ring[j][1];
        const bool intersects = ((yi > p[1]) != (yj > p[1])) &&
            (p[0] < (xj - xi) * (p[1] - yi) / (yj - yi) + xi);
        if (intersects) {
            inside = !inside;
        }
    }
    return inside;
}

bool RingStrictlyInside(const Ring& inner, const Ring& outer) noexcept {
    for (const Point2& p : inner) {
        if (!PointInRing(p, outer)) {
            return false;
        }
    }
    return true;
}

// Directions on the exact integer texel-boundary grid (+X right, +Y down):
// 0 = Right (+1, 0), 1 = Down (0, +1), 2 = Left (-1, 0), 3 = Up (0, -1).
struct OutgoingEdges {
    std::uint8_t count = 0;
    std::uint8_t dirs[2]{};
};

constexpr int DirDx[4] = {1, 0, -1, 0};
constexpr int DirDy[4] = {0, 1, 0, -1};

void AddBoundaryEdge(std::unordered_map<std::uint64_t, OutgoingEdges>& graph, std::uint32_t x, std::uint32_t y,
    std::uint8_t dir) {
    auto& entry = graph[PackGridPoint(x, y)];
    entry.dirs[entry.count++] = dir;
}

// Choose the next outgoing edge at a vertex. At saddle vertices (count == 2), prefer turning right
// (relative to incoming direction) to keep solid on the right without crossing loops.
std::uint8_t TakeOutgoingDir(std::unordered_map<std::uint64_t, OutgoingEdges>& graph,
    std::unordered_map<std::uint64_t, OutgoingEdges>::iterator it, int incomingDir) {
    auto& entry = it->second;
    std::uint8_t chosenIdx = 0;
    if (entry.count == 2 && incomingDir >= 0) {
        const std::uint8_t rightTurn = static_cast<std::uint8_t>((incomingDir + 1) & 3);
        if (entry.dirs[1] == rightTurn) {
            chosenIdx = 1;
        }
    }
    const std::uint8_t dir = entry.dirs[chosenIdx];
    if (entry.count == 2) {
        entry.dirs[0] = entry.dirs[1 - chosenIdx];
        entry.count = 1;
    } else {
        graph.erase(it);
    }
    return dir;
}

struct PolygonWithHoles {
    Ring outer;
    double area = 0.0;
    std::vector<Ring> holes;
};

} // namespace

SpriteMesh BuildSpriteMesh(std::uint16_t width, std::uint16_t height, std::span<const std::uint8_t> rgba,
    const SpriteMeshOptions& options) {
    if (width == 0 || height == 0) {
        return {};
    }
    if (!options.tightMesh) {
        return BuildQuadMesh();
    }

    const std::size_t pixelCount = static_cast<std::size_t>(width) * height;
    if (rgba.size() < pixelCount * 4) {
        return BuildQuadMesh();
    }

    std::vector<std::uint8_t> mask(pixelCount, 0);
    std::size_t opaqueCount = 0;
    for (std::size_t i = 0; i < pixelCount; ++i) {
        if (rgba[i * 4 + 3] > options.alphaThreshold) {
            mask[i] = 1;
            ++opaqueCount;
        }
    }
    if (opaqueCount == 0) {
        return {};
    }
    if (opaqueCount == pixelCount) {
        return BuildQuadMesh();
    }

    // Optional separable 1D+1D morphological dilation clamped to [0, width) x [0, height).
    const int pad = static_cast<int>(options.paddingPixels);
    if (pad > 0) {
        const int w = static_cast<int>(width);
        const int h = static_cast<int>(height);
        std::vector<std::uint8_t> horiz(pixelCount, 0);
        for (int y = 0; y < h; ++y) {
            const std::uint8_t* src = mask.data() + static_cast<std::size_t>(y) * w;
            std::uint8_t* dst = horiz.data() + static_cast<std::size_t>(y) * w;
            int count = 0;
            for (int kx = 0; kx <= std::min(pad, w - 1); ++kx) {
                count += src[kx];
            }
            for (int x = 0; x < w; ++x) {
                dst[x] = count > 0 ? 1 : 0;
                if (x - pad >= 0) {
                    count -= src[x - pad];
                }
                if (x + pad + 1 < w) {
                    count += src[x + pad + 1];
                }
            }
        }
        std::size_t filledCount = 0;
        for (int x = 0; x < w; ++x) {
            int count = 0;
            for (int ky = 0; ky <= std::min(pad, h - 1); ++ky) {
                count += horiz[static_cast<std::size_t>(ky) * w + x];
            }
            for (int y = 0; y < h; ++y) {
                const std::uint8_t value = count > 0 ? 1 : 0;
                mask[static_cast<std::size_t>(y) * w + x] = value;
                filledCount += value;
                if (y - pad >= 0) {
                    count -= horiz[static_cast<std::size_t>(y - pad) * w + x];
                }
                if (y + pad + 1 < h) {
                    count += horiz[static_cast<std::size_t>(y + pad + 1) * w + x];
                }
            }
        }
        if (filledCount == pixelCount) {
            return BuildQuadMesh();
        }
    }

    // Build exact directed texel-boundary edges (solid=1 on the RIGHT in +X right, +Y down).
    // Each opaque pixel (x, y) occupies the exact unit square [x, x + 1] x [y, y + 1].
    std::unordered_map<std::uint64_t, OutgoingEdges> graph;
    graph.reserve(static_cast<std::size_t>(width + height) * 4);
    const auto isSolid = [&](int x, int y) noexcept -> bool {
        if (x < 0 || y < 0 || x >= static_cast<int>(width) || y >= static_cast<int>(height)) {
            return false;
        }
        return mask[static_cast<std::size_t>(y) * width + x] != 0;
    };

    for (std::uint32_t y = 0; y < height; ++y) {
        const std::uint8_t* row = mask.data() + static_cast<std::size_t>(y) * width;
        for (std::uint32_t x = 0; x < width; ++x) {
            if (!row[x]) {
                continue;
            }
            const int ix = static_cast<int>(x);
            const int iy = static_cast<int>(y);
            if (!isSolid(ix, iy - 1)) AddBoundaryEdge(graph, x, y, 0);         // Top: (x, y) -> (x+1, y)
            if (!isSolid(ix + 1, iy)) AddBoundaryEdge(graph, x + 1, y, 1);     // Right: (x+1, y) -> (x+1, y+1)
            if (!isSolid(ix, iy + 1)) AddBoundaryEdge(graph, x + 1, y + 1, 2); // Bottom: (x+1, y+1) -> (x, y+1)
            if (!isSolid(ix - 1, iy)) AddBoundaryEdge(graph, x, y + 1, 3);     // Left: (x, y+1) -> (x, y)
        }
    }

    // Trace all directed edges into guaranteed-simple closed rings (splitting any pinched figure-8 vertices).
    std::vector<Ring> rawRings;
    std::vector<std::uint64_t> pathKeys;
    std::unordered_map<std::uint64_t, std::size_t> visitedIndex;
    while (!graph.empty()) {
        const std::uint64_t start = graph.begin()->first;
        pathKeys.clear();
        visitedIndex.clear();
        std::uint64_t current = start;
        int incomingDir = -1;

        for (;;) {
            const auto it = graph.find(current);
            if (it == graph.end()) {
                break;
            }
            if (const auto vis = visitedIndex.find(current); vis != visitedIndex.end()) {
                // Split off pinched sub-loop cleanly so every emitted ring is strictly simple.
                Ring sub;
                sub.reserve(pathKeys.size() - vis->second);
                for (std::size_t i = vis->second; i < pathKeys.size(); ++i) {
                    sub.push_back({static_cast<float>(UnpackX(pathKeys[i])),
                        static_cast<float>(UnpackY(pathKeys[i]))});
                    visitedIndex.erase(pathKeys[i]);
                }
                pathKeys.resize(vis->second);
                rawRings.push_back(std::move(sub));
            }
            visitedIndex.emplace(current, pathKeys.size());
            pathKeys.push_back(current);

            const std::uint8_t dir = TakeOutgoingDir(graph, it, incomingDir);
            const auto nx = static_cast<std::uint32_t>(static_cast<int>(UnpackX(current)) + DirDx[dir]);
            const auto ny = static_cast<std::uint32_t>(static_cast<int>(UnpackY(current)) + DirDy[dir]);
            current = PackGridPoint(nx, ny);
            incomingDir = dir;
            if (current == start) {
                break;
            }
        }

        if (pathKeys.size() >= 3) {
            Ring ring;
            ring.reserve(pathKeys.size());
            for (const std::uint64_t key : pathKeys) {
                ring.push_back({static_cast<float>(UnpackX(key)), static_cast<float>(UnpackY(key))});
            }
            rawRings.push_back(std::move(ring));
        }
    }

    std::vector<PolygonWithHoles> polygons;
    struct HoleCandidate {
        Ring simplified;
        Ring original;
        double absArea = 0.0;
    };
    std::vector<HoleCandidate> holes;

    for (const Ring& raw : rawRings) {
        Ring cleaned = CleanRing(raw);
        if (cleaned.size() < 3) {
            continue;
        }
        const double area2 = SignedArea2(cleaned);
        if (std::abs(area2) <= 1e-4) {
            continue;
        }

        Ring simplified = SimplifyClosedPolygon(cleaned, options.rdpEpsilon);
        if (area2 > 0.0) {
            if (simplified.size() < 3 || SignedArea2(simplified) <= 1e-4) {
                simplified = std::move(cleaned);
            }
            const double finalArea = SignedArea2(simplified) * 0.5;
            if (finalArea > 1e-4) {
                polygons.push_back({std::move(simplified), finalArea, {}});
            }
        } else {
            if (simplified.size() >= 3 && SignedArea2(simplified) < -1e-4) {
                holes.push_back({std::move(simplified), std::move(cleaned), std::abs(area2) * 0.5});
            }
        }
    }

    if (polygons.empty()) {
        return BuildQuadMesh();
    }

    // Sort outer polygons by ascending area so each hole attaches to its innermost containing island.
    std::sort(polygons.begin(), polygons.end(),
        [](const PolygonWithHoles& a, const PolygonWithHoles& b) { return a.area < b.area; });

    for (auto& hole : holes) {
        for (auto& poly : polygons) {
            if (poly.area <= hole.absArea) {
                continue;
            }
            if (PointInRing(hole.original.front(), poly.outer)) {
                if (RingStrictlyInside(hole.simplified, poly.outer)) {
                    poly.holes.push_back(std::move(hole.simplified));
                } else if (RingStrictlyInside(hole.original, poly.outer)) {
                    poly.holes.push_back(std::move(hole.original));
                }
                break;
            }
        }
    }

    // Triangulate each island + its holes via mapbox/earcut.hpp.
    SpriteMesh result;
    const float invW = 1.0f / static_cast<float>(width);
    const float invH = 1.0f / static_cast<float>(height);
    for (const auto& poly : polygons) {
        std::vector<Ring> earcutInput;
        earcutInput.reserve(1 + poly.holes.size());
        earcutInput.push_back(poly.outer);
        for (const auto& hole : poly.holes) {
            earcutInput.push_back(hole);
        }

        const std::vector<std::uint32_t> localIndices = mapbox::earcut<std::uint32_t>(earcutInput);
        if (localIndices.empty()) {
            continue;
        }

        const auto baseVertex = static_cast<std::uint32_t>(result.vertices.size());
        for (const auto& ring : earcutInput) {
            for (const Point2& pt : ring) {
                result.vertices.push_back({std::clamp(pt[0] * invW, 0.0f, 1.0f),
                    std::clamp(pt[1] * invH, 0.0f, 1.0f)});
            }
        }
        result.indices.reserve(result.indices.size() + localIndices.size());
        for (const std::uint32_t index : localIndices) {
            result.indices.push_back(baseVertex + index);
        }
    }

    if (result.indices.empty()) {
        return BuildQuadMesh();
    }
    return result;
}

} // namespace gck
