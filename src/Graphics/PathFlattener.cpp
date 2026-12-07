#include "Graphics/PathFlattener.hpp"
#include <tesselator.h>
#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <vector>

namespace lambdaui {

namespace {

constexpr float kTwoPi = 6.283185307179586476925286766559f;
constexpr float kPi = 3.14159265358979323846f;
constexpr int kMinArcSegments = 8;
constexpr int kMaxCircleSegments = 192;
constexpr float kDegenerateEdge = 1e-6f;
constexpr float kDegenerateEdgeStroke = 0.001f;
constexpr float kDupPointEpsSq = 1e-4f;

static_assert(sizeof(Point) == 2 * sizeof(float) && alignof(Point) == alignof(float),
              "Point must be tightly packed 2 floats for direct libtess2 contour upload");

int circleSegmentsForRadius(float r) noexcept {
    // Sagitta <= 0.25 px => segments = ceil(2*pi * sqrt(r / 2.0)).
    float const safeR = std::max(r, 1.f);
    int const segs = static_cast<int>(std::ceil(kTwoPi * std::sqrt(safeR * 0.5f)));
    return std::clamp(segs, 16, kMaxCircleSegments);
}

bool nearlySamePoint(const Point& a, const Point& b) {
    float dx = a.x - b.x, dy = a.y - b.y;
    return dx * dx + dy * dy < kDupPointEpsSq;
}

void appendArcSamples(std::vector<Point>& out, float cx, float cy, float r,
                      float a0, float sweep) {
    float const safeR = std::max(r, 1.f);
    int const segments = std::clamp(
        static_cast<int>(std::ceil(std::abs(sweep) * std::sqrt(safeR * 0.5f))),
        kMinArcSegments, kMaxCircleSegments);
    out.reserve(out.size() + static_cast<size_t>(segments));
    float const dAngle = sweep / static_cast<float>(segments);
    float const stepCos = std::cos(dAngle);
    float const stepSin = std::sin(dAngle);
    float rx = std::cos(a0) * r;
    float ry = std::sin(a0) * r;
    for (int i = 1; i < segments; ++i) {
        float const nx = rx * stepCos - ry * stepSin;
        float const ny = rx * stepSin + ry * stepCos;
        rx = nx;
        ry = ny;
        out.push_back({cx + rx, cy + ry});
    }
    float const endA = a0 + sweep;
    out.push_back({cx + std::cos(endA) * r, cy + std::sin(endA) * r});
}

struct ThreadLocalTessArena {
    static constexpr size_t kArenaBytes = 256u * 1024u;
    std::vector<unsigned char> buffer;
    size_t offset = 0;
    std::vector<void*> fallbacks;

    ThreadLocalTessArena() : buffer(kArenaBytes) {}

    ~ThreadLocalTessArena() {
        for (void* p : fallbacks) {
            std::free(p);
        }
    }

    void* alloc(size_t size) {
        size_t const aligned = (offset + 15u) & ~size_t{15u};
        if (aligned + size <= buffer.size()) {
            void* ptr = buffer.data() + aligned;
            offset = aligned + size;
            return ptr;
        }
        void* p = std::malloc(size);
        if (p) {
            fallbacks.push_back(p);
        }
        return p;
    }

    bool owns(void* ptr) const noexcept {
        auto const* p = static_cast<unsigned char const*>(ptr);
        return p >= buffer.data() && p < buffer.data() + buffer.size();
    }

    void freePtr(void* ptr) {
        if (!ptr || owns(ptr)) {
            return;
        }
        auto it = std::find(fallbacks.begin(), fallbacks.end(), ptr);
        if (it != fallbacks.end()) {
            *it = fallbacks.back();
            fallbacks.pop_back();
            std::free(ptr);
        }
    }

    void* reallocPtr(void* ptr, size_t size) {
        if (!ptr) {
            return alloc(size);
        }
        if (owns(ptr)) {
            size_t const ptrOffset = static_cast<size_t>(static_cast<unsigned char*>(ptr) - buffer.data());
            size_t const oldUsed = ptrOffset < offset ? (offset - ptrOffset) : 0u;
            void* next = alloc(size);
            if (next && oldUsed > 0u) {
                size_t const maxCopy = std::min(size, oldUsed);
                std::memmove(next, ptr, maxCopy);
            }
            return next;
        }
        void* next = std::realloc(ptr, size);
        if (next && next != ptr) {
            auto it = std::find(fallbacks.begin(), fallbacks.end(), ptr);
            if (it != fallbacks.end()) {
                *it = next;
            }
        }
        return next;
    }

    void reset() {
        offset = 0;
        if (!fallbacks.empty()) {
            for (void* p : fallbacks) {
                std::free(p);
            }
            fallbacks.clear();
        }
    }

    TESSalloc makeTessAlloc() noexcept {
        TESSalloc a{};
        a.memalloc = [](void* userData, unsigned int size) -> void* {
            return static_cast<ThreadLocalTessArena*>(userData)->alloc(size);
        };
        a.memrealloc = [](void* userData, void* ptr, unsigned int size) -> void* {
            return static_cast<ThreadLocalTessArena*>(userData)->reallocPtr(ptr, size);
        };
        a.memfree = [](void* userData, void* ptr) {
            static_cast<ThreadLocalTessArena*>(userData)->freePtr(ptr);
        };
        a.userData = this;
        a.meshEdgeBucketSize = 64;
        a.meshVertexBucketSize = 64;
        a.meshFaceBucketSize = 64;
        a.dictNodeBucketSize = 64;
        a.regionBucketSize = 64;
        a.extraVertices = 0;
        return a;
    }
};

ThreadLocalTessArena& threadTessArena() {
    static thread_local ThreadLocalTessArena arena;
    return arena;
}

bool isSimpleConvexPolygon(std::vector<Point> const& polyline, size_t& outCount) noexcept {
    size_t n = polyline.size();
    while (n > 1 && nearlySamePoint(polyline[0], polyline[n - 1])) {
        --n;
    }
    if (n < 3) {
        return false;
    }
    int crossSign = 0;
    int prevDxSign = 0;
    int firstDxSign = 0;
    int dxSignChanges = 0;
    int prevDySign = 0;
    int firstDySign = 0;
    int dySignChanges = 0;

    for (size_t i = 0; i < n; ++i) {
        Point const& a = polyline[i];
        Point const& b = polyline[(i + 1) % n];
        Point const& c = polyline[(i + 2) % n];
        float const e1x = b.x - a.x;
        float const e1y = b.y - a.y;
        float const e2x = c.x - b.x;
        float const e2y = c.y - b.y;
        float const cross = e1x * e2y - e1y * e2x;
        if (std::fabs(cross) > 1e-6f) {
            int const s = cross > 0.f ? 1 : -1;
            if (crossSign == 0) {
                crossSign = s;
            } else if (crossSign != s) {
                return false;
            }
        }
        int const dxS = e1x > 1e-6f ? 1 : (e1x < -1e-6f ? -1 : 0);
        if (dxS != 0) {
            if (firstDxSign == 0) {
                firstDxSign = dxS;
            } else if (prevDxSign != dxS) {
                if (++dxSignChanges > 2) {
                    return false;
                }
            }
            prevDxSign = dxS;
        }
        int const dyS = e1y > 1e-6f ? 1 : (e1y < -1e-6f ? -1 : 0);
        if (dyS != 0) {
            if (firstDySign == 0) {
                firstDySign = dyS;
            } else if (prevDySign != dyS) {
                if (++dySignChanges > 2) {
                    return false;
                }
            }
            prevDySign = dyS;
        }
    }
    if (firstDxSign != 0 && prevDxSign != firstDxSign) {
        ++dxSignChanges;
    }
    if (firstDySign != 0 && prevDySign != firstDySign) {
        ++dySignChanges;
    }
    if (crossSign == 0 || dxSignChanges > 2 || dySignChanges > 2) {
        return false;
    }
    outCount = n;
    return true;
}

TessellatedPath emitConvexFan(std::vector<Point> const& polyline, size_t n,
                              Color const& color) {
    TessellatedPath result;
    result.vertices.reserve((n - 2) * 3);
    auto makeVert = [&](Point const& p) {
        PathVertex v{};
        v.x = p.x;
        v.y = p.y;
        v.color[0] = color.r;
        v.color[1] = color.g;
        v.color[2] = color.b;
        v.color[3] = color.a;
        return v;
    };
    PathVertex const v0 = makeVert(polyline[0]);
    for (size_t i = 1; i + 1 < n; ++i) {
        result.vertices.push_back(v0);
        result.vertices.push_back(makeVert(polyline[i]));
        result.vertices.push_back(makeVert(polyline[i + 1]));
    }
    return result;
}

CornerRadius clampedCornerRadii(float w, float h, CornerRadius r) {
    if (w <= 0.f || h <= 0.f) {
        return {};
    }

    const float maxR = std::min(w, h) * 0.5f;
    r.topLeft = std::clamp(r.topLeft, 0.f, maxR);
    r.topRight = std::clamp(r.topRight, 0.f, maxR);
    r.bottomRight = std::clamp(r.bottomRight, 0.f, maxR);
    r.bottomLeft = std::clamp(r.bottomLeft, 0.f, maxR);

    auto fixEdge = [](float& a, float& b, float len) {
        if (a + b > len && len > 0.f) {
            float const scale = len / (a + b);
            a *= scale;
            b *= scale;
        }
    };
    fixEdge(r.topLeft, r.topRight, w);
    fixEdge(r.bottomLeft, r.bottomRight, w);
    fixEdge(r.topLeft, r.bottomLeft, h);
    fixEdge(r.topRight, r.bottomRight, h);
    return r;
}

std::vector<Point> flattenedRect(Rect r, CornerRadius cr) {
    std::vector<Point> contour;
    if (r.width <= 0.f || r.height <= 0.f) {
        return contour;
    }

    cr = clampedCornerRadii(r.width, r.height, cr);
    float const x0 = r.x;
    float const y0 = r.y;
    float const x1 = r.x + r.width;
    float const y1 = r.y + r.height;

    if (cr.isZero()) {
        return {
            {x0, y0},
            {x1, y0},
            {x1, y1},
            {x0, y1},
            {x0, y0},
        };
    }

    contour.push_back({x0 + cr.topLeft, y0});
    contour.push_back({x1 - cr.topRight, y0});
    if (cr.topRight > 0.f) {
        appendArcSamples(contour, x1 - cr.topRight, y0 + cr.topRight, cr.topRight,
                         -kPi * 0.5f, kPi * 0.5f);
    } else {
        contour.push_back({x1, y0});
    }

    contour.push_back({x1, y1 - cr.bottomRight});
    if (cr.bottomRight > 0.f) {
        appendArcSamples(contour, x1 - cr.bottomRight, y1 - cr.bottomRight, cr.bottomRight,
                         0.f, kPi * 0.5f);
    } else {
        contour.push_back({x1, y1});
    }

    contour.push_back({x0 + cr.bottomLeft, y1});
    if (cr.bottomLeft > 0.f) {
        appendArcSamples(contour, x0 + cr.bottomLeft, y1 - cr.bottomLeft, cr.bottomLeft,
                         kPi * 0.5f, kPi * 0.5f);
    } else {
        contour.push_back({x0, y1});
    }

    contour.push_back({x0, y0 + cr.topLeft});
    if (cr.topLeft > 0.f) {
        appendArcSamples(contour, x0 + cr.topLeft, y0 + cr.topLeft, cr.topLeft,
                         kPi, kPi * 0.5f);
    } else {
        contour.push_back({x0, y0});
    }

    if (!nearlySamePoint(contour.front(), contour.back())) {
        contour.push_back(contour.front());
    }
    return contour;
}

/** Signed sweep from start to end angle matching canvas-style arc direction. */
float sweepForArc(float a0, float a1, bool clockwise) {
    float d = a1 - a0;
    if (!clockwise) {
        while (d < 0) d += kTwoPi;
        while (d >= kTwoPi) d -= kTwoPi;
        if (std::abs(d) < 1e-7f) d = kTwoPi;
    } else {
        while (d > 0) d -= kTwoPi;
        while (d <= -kTwoPi) d += kTwoPi;
        if (std::abs(d) < 1e-7f) d = -kTwoPi;
    }
    return d;
}

/**
 * Canvas-style arcTo: tangent to (current→p1) and (p1→p2), with given corner radius.
 * Updates current point to the end of the arc (on the ray toward p2).
 */
void flattenArcTo(std::vector<Point>& current, float& curX, float& curY,
                  float x1, float y1, float x2, float y2, float radius) {
    if (radius <= 0.f) {
        curX = x1;
        curY = y1;
        current.push_back({x1, y1});
        return;
    }
    float x0 = curX, y0 = curY;
    float ux0 = x0 - x1, uy0 = y0 - y1;
    float ux1 = x2 - x1, uy1 = y2 - y1;
    float len0 = std::sqrt(ux0 * ux0 + uy0 * uy0);
    float len1 = std::sqrt(ux1 * ux1 + uy1 * uy1);
    if (len0 < kDegenerateEdge || len1 < kDegenerateEdge) {
        curX = x1;
        curY = y1;
        current.push_back({x1, y1});
        return;
    }
    ux0 /= len0;
    uy0 /= len0;
    ux1 /= len1;
    uy1 /= len1;
    float cross = ux0 * uy1 - uy0 * ux1;
    float dot = ux0 * ux1 + uy0 * uy1;
    float theta = std::atan2(cross, dot);
    if (std::abs(theta) < 1e-7f) {
        curX = x1;
        curY = y1;
        current.push_back({x1, y1});
        return;
    }
    float half = std::abs(theta) * 0.5f;
    float t = radius / std::tan(half);
    float maxAlong = std::min(len0, len1);
    if (t > maxAlong) {
        t = maxAlong;
        radius = t * std::tan(half);
    }
    float sx = x1 + ux0 * t;
    float sy = y1 + uy0 * t;
    float ex = x1 + ux1 * t;
    float ey = y1 + uy1 * t;

    float dx = curX - sx, dy = curY - sy;
    if (dx * dx + dy * dy > kDupPointEpsSq) {
        current.push_back({sx, sy});
        curX = sx;
        curY = sy;
    }

    float chord = std::hypot(ex - sx, ey - sy);
    if (chord < kDegenerateEdge || radius <= 0.f) {
        curX = ex;
        curY = ey;
        current.push_back({ex, ey});
        return;
    }
    float mx = (sx + ex) * 0.5f, my = (sy + ey) * 0.5f;
    float halfChord = chord * 0.5f;
    float h = std::sqrt(std::max(0.f, radius * radius - halfChord * halfChord));
    float px = -(ey - sy);
    float py = ex - sx;
    float plen = std::sqrt(px * px + py * py);
    if (plen < kDegenerateEdge) {
        curX = ex;
        curY = ey;
        current.push_back({ex, ey});
        return;
    }
    px /= plen;
    py /= plen;
    float vx = x1 - mx, vy = y1 - my;
    float sign = (vx * px + vy * py) >= 0.f ? 1.f : -1.f;
    float cx = mx + px * h * sign;
    float cy = my + py * h * sign;

    float aS = std::atan2(sy - cy, sx - cx);
    float aE = std::atan2(ey - cy, ex - cx);
    float sweep = aE - aS;
    if (theta > 0.f) {
        while (sweep <= 0.f) sweep += kTwoPi;
        while (sweep > kTwoPi) sweep -= kTwoPi;
    } else {
        while (sweep >= 0.f) sweep -= kTwoPi;
        while (sweep < -kTwoPi) sweep += kTwoPi;
    }
    appendArcSamples(current, cx, cy, radius, aS, sweep);
    curX = ex;
    curY = ey;
}

void edgeNormalOpenPoly(const std::vector<Point>& polyline, size_t i, float& nx, float& ny) {
    const size_t n = polyline.size();
    if (i + 1 < n) {
        float dx = polyline[i + 1].x - polyline[i].x;
        float dy = polyline[i + 1].y - polyline[i].y;
        float len = std::sqrt(dx * dx + dy * dy);
        if (len < kDegenerateEdgeStroke) {
            nx = 0;
            ny = 1;
        } else {
            nx = -dy / len;
            ny = dx / len;
        }
    } else {
        float dx = polyline[i].x - polyline[i - 1].x;
        float dy = polyline[i].y - polyline[i - 1].y;
        float len = std::sqrt(dx * dx + dy * dy);
        if (len < kDegenerateEdgeStroke) {
            nx = 0;
            ny = 1;
        } else {
            nx = -dy / len;
            ny = dx / len;
        }
    }
}

/** Miter join at vertex p with neighbors; left normals of incoming/outgoing edges (open-chain stroke). */
void miterOffset(const Point& pPrev, const Point& p, const Point& pNext, float hw,
                 float& outX, float& outY, float& inX, float& inY) {
    float e0x = p.x - pPrev.x, e0y = p.y - pPrev.y;
    float e1x = pNext.x - p.x, e1y = pNext.y - p.y;
    float len0 = std::sqrt(e0x * e0x + e0y * e0y);
    float len1 = std::sqrt(e1x * e1x + e1y * e1y);
    if (len0 < 1e-6f || len1 < 1e-6f) {
        float nx = (len0 >= 1e-6f) ? (-e0y / len0) : 0.0f;
        float ny = (len0 >= 1e-6f) ? (e0x / len0) : 1.0f;
        outX = p.x + nx * hw;
        outY = p.y + ny * hw;
        inX = p.x - nx * hw;
        inY = p.y - ny * hw;
        return;
    }
    float n0x = -e0y / len0, n0y = e0x / len0;
    float n1x = -e1y / len1, n1y = e1x / len1;
    float mx = n0x + n1x, my = n0y + n1y;
    float mlen = std::sqrt(mx * mx + my * my);
    if (mlen < 1e-6f) {
        outX = p.x + n0x * hw;
        outY = p.y + n0y * hw;
        inX = p.x - n0x * hw;
        inY = p.y - n0y * hw;
        return;
    }
    mx /= mlen;
    my /= mlen;
    float denom = mx * n0x + my * n0y;
    if (std::fabs(denom) < 1e-6f) {
        outX = p.x + n0x * hw;
        outY = p.y + n0y * hw;
        inX = p.x - n0x * hw;
        inY = p.y - n0y * hw;
        return;
    }
    float scale = hw / denom;
    const float maxScale = hw * 8.0f;
    if (scale > maxScale) scale = maxScale;
    if (scale < -maxScale) scale = -maxScale;
    outX = p.x + mx * scale;
    outY = p.y + my * scale;
    inX = p.x - mx * scale;
    inY = p.y - my * scale;
}

TessellatedPath tessellateStrokeClosedRing(const std::vector<Point>& pts, float hw,
                                           const Color& color) {
    TessellatedPath result;
    const size_t n = pts.size();
    if (n < 3) return result;

    std::vector<Point> expanded(n * 2 + 1);
    for (size_t i = 0; i < n; i++) {
        const Point& pPrev = pts[(i + n - 1) % n];
        const Point& p = pts[i];
        const Point& pNext = pts[(i + 1) % n];
        float ox, oy, ix, iy;
        miterOffset(pPrev, p, pNext, hw, ox, oy, ix, iy);
        expanded[i] = {ox, oy};
        expanded[n * 2 - 1 - i] = {ix, iy};
    }
    expanded[n * 2] = expanded[0];

    return PathFlattener::tessellateFill(expanded, color);
}

void perpLUnit(float dx, float dy, float& nx, float& ny) {
    float len = std::sqrt(dx * dx + dy * dy);
    if (len < kDegenerateEdgeStroke) {
        nx = 0.f;
        ny = 1.f;
        return;
    }
    nx = -dy / len;
    ny = dx / len;
}

/** Pick circular arc sweep (±2π) so the arc midpoint is closest to hint angle `am`. */
float pickRoundJoinSweep(float a0, float a1, float am) {
    auto shortestDelta = [](float d) {
        while (d <= -kPi)
            d += kTwoPi;
        while (d > kPi)
            d -= kTwoPi;
        return d;
    };
    float sweep1 = shortestDelta(a1 - a0);
    float mid1 = a0 + sweep1 * 0.5f;
    float err1 = std::abs(shortestDelta(mid1 - am));
    float sweep2 = sweep1 > 0 ? sweep1 - kTwoPi : sweep1 + kTwoPi;
    float mid2 = a0 + sweep2 * 0.5f;
    float err2 = std::abs(shortestDelta(mid2 - am));
    return err2 < err1 ? sweep2 : sweep1;
}

/** Direction toward the outer round-join arc midpoint (robust when miter is clamped). */
float outerRoundJoinHint(float nInx, float nIny, float nOutx, float nOuty, float vx, float vy, float miterOx,
                         float miterOy) {
    float bx = nInx + nOutx, by = nIny + nOuty;
    float blen = std::sqrt(bx * bx + by * by);
    if (blen > 1e-4f)
        return std::atan2(by / blen, bx / blen);
    return std::atan2(miterOy - vy, miterOx - vx);
}

/** Direction toward the inner round-join arc midpoint. */
float innerRoundJoinHint(float nInx, float nIny, float nOutx, float nOuty, float vx, float vy, float miterIx,
                         float miterIy) {
    float bx = -nInx - nOutx, by = -nIny - nOuty;
    float blen = std::sqrt(bx * bx + by * by);
    if (blen > 1e-4f)
        return std::atan2(by / blen, bx / blen);
    return std::atan2(miterIy - vy, miterIx - vx);
}

TessellatedPath tessellateStrokeRoundJoinRoundCap(const std::vector<Point>& pl, float hw,
                                                  const Color& color) {
    TessellatedPath result;
    const size_t n = pl.size();
    if (n < 2) return result;

    std::vector<Point> ring;
    ring.reserve(n * 24);

    if (n == 2) {
        float dx = pl[1].x - pl[0].x, dy = pl[1].y - pl[0].y;
        float nlx, nly;
        perpLUnit(dx, dy, nlx, nly);
        float a0 = std::atan2(nly, nlx);
        ring.push_back({pl[0].x + nlx * hw, pl[0].y + nly * hw});
        ring.push_back({pl[1].x + nlx * hw, pl[1].y + nly * hw});
        appendArcSamples(ring, pl[1].x, pl[1].y, hw, a0, kPi);
        ring.push_back({pl[0].x - nlx * hw, pl[0].y - nly * hw});
        appendArcSamples(ring, pl[0].x, pl[0].y, hw, a0 + kPi, kPi);
        ring.push_back(ring.front());
        return PathFlattener::tessellateFill(ring, color);
    }

    float e0x = pl[1].x - pl[0].x, e0y = pl[1].y - pl[0].y;
    float nl0x, nl0y;
    perpLUnit(e0x, e0y, nl0x, nl0y);
    ring.push_back({pl[0].x + nl0x * hw, pl[0].y + nl0y * hw});
    ring.push_back({pl[1].x + nl0x * hw, pl[1].y + nl0y * hw});

    for (size_t j = 1; j + 1 < n; ++j) {
        float eInx = pl[j].x - pl[j - 1].x, eIny = pl[j].y - pl[j - 1].y;
        float eOutx = pl[j + 1].x - pl[j].x, eOuty = pl[j + 1].y - pl[j].y;
        float nInx, nIny, nOutx, nOuty;
        perpLUnit(eInx, eIny, nInx, nIny);
        perpLUnit(eOutx, eOuty, nOutx, nOuty);
        float a0 = std::atan2(nIny, nInx);
        float a1 = std::atan2(nOuty, nOutx);
        float ox, oy, ix, iy;
        miterOffset(pl[j - 1], pl[j], pl[j + 1], hw, ox, oy, ix, iy);
        float am = outerRoundJoinHint(nInx, nIny, nOutx, nOuty, pl[j].x, pl[j].y, ox, oy);
        float sweep = pickRoundJoinSweep(a0, a1, am);
        appendArcSamples(ring, pl[j].x, pl[j].y, hw, a0, sweep);
        ring.push_back({pl[j + 1].x + nOutx * hw, pl[j + 1].y + nOuty * hw});
    }

    float eEx = pl[n - 1].x - pl[n - 2].x, eEy = pl[n - 1].y - pl[n - 2].y;
    float nlEx, nlEy;
    perpLUnit(eEx, eEy, nlEx, nlEy);
    float aE = std::atan2(nlEy, nlEx);
    appendArcSamples(ring, pl[n - 1].x, pl[n - 1].y, hw, aE, kPi);

    std::vector<Point> innerFwd;
    innerFwd.reserve(n * 16);
    innerFwd.push_back({pl[0].x - nl0x * hw, pl[0].y - nl0y * hw});
    innerFwd.push_back({pl[1].x - nl0x * hw, pl[1].y - nl0y * hw});
    for (size_t j = 1; j + 1 < n; ++j) {
        float eInx = pl[j].x - pl[j - 1].x, eIny = pl[j].y - pl[j - 1].y;
        float eOutx = pl[j + 1].x - pl[j].x, eOuty = pl[j + 1].y - pl[j].y;
        float nInx, nIny, nOutx, nOuty;
        perpLUnit(eInx, eIny, nInx, nIny);
        perpLUnit(eOutx, eOuty, nOutx, nOuty);
        float a0 = std::atan2(-nIny, -nInx);
        float a1 = std::atan2(-nOuty, -nOutx);
        float ox, oy, ix, iy;
        miterOffset(pl[j - 1], pl[j], pl[j + 1], hw, ox, oy, ix, iy);
        float am = innerRoundJoinHint(nInx, nIny, nOutx, nOuty, pl[j].x, pl[j].y, ix, iy);
        float sweep = pickRoundJoinSweep(a0, a1, am);
        appendArcSamples(innerFwd, pl[j].x, pl[j].y, hw, a0, sweep);
        innerFwd.push_back({pl[j + 1].x - nOutx * hw, pl[j + 1].y - nOuty * hw});
    }

    if (innerFwd.size() >= 2) {
        for (int i = static_cast<int>(innerFwd.size()) - 2; i >= 0; --i)
            ring.push_back(innerFwd[static_cast<size_t>(i)]);
    }

    appendArcSamples(ring, pl[0].x, pl[0].y, hw, std::atan2(-nl0y, -nl0x), kPi);
    ring.push_back(ring.front());

    return PathFlattener::tessellateFill(ring, color);
}

} // namespace

std::vector<Point> PathFlattener::flatten(const Path& path, float tolerance) {
    auto subpaths = flattenSubpaths(path, tolerance);
    std::vector<Point> out;
    for (const auto& sub : subpaths)
        out.insert(out.end(), sub.begin(), sub.end());
    return out;
}

std::vector<std::vector<Point>> PathFlattener::flattenSubpaths(const Path& path, float tolerance) {
    std::vector<std::vector<Point>> result;
    std::vector<Point> current;
    float curX = 0, curY = 0;
    float startX = 0, startY = 0;

    auto startSubpath = [&](float x, float y) {
        if (!current.empty()) {
            result.push_back(std::move(current));
            current.clear();
        }
        curX = x;
        curY = y;
        startX = x;
        startY = y;
        current.push_back({x, y});
    };

    for (size_t ci = 0; ci < path.commandCount(); ++ci) {
        auto cv = path.command(ci);
        switch (cv.type) {
            case Path::CommandType::SetWinding:
                break;

            case Path::CommandType::MoveTo:
                startSubpath(cv.data[0], cv.data[1]);
                break;

            case Path::CommandType::LineTo:
                curX = cv.data[0];
                curY = cv.data[1];
                current.push_back({curX, curY});
                break;

            case Path::CommandType::QuadTo: {
                float cx = cv.data[0], cy = cv.data[1];
                float ex = cv.data[2], ey = cv.data[3];
                flattenQuad(current, curX, curY, cx, cy, ex, ey, tolerance, 0);
                curX = ex;
                curY = ey;
                break;
            }

            case Path::CommandType::BezierTo: {
                float c1x = cv.data[0], c1y = cv.data[1];
                float c2x = cv.data[2], c2y = cv.data[3];
                float ex = cv.data[4], ey = cv.data[5];
                flattenCubic(current, curX, curY, c1x, c1y, c2x, c2y, ex, ey, tolerance, 0);
                curX = ex;
                curY = ey;
                break;
            }

            case Path::CommandType::ArcTo: {
                if (cv.dataCount < 5) break;
                flattenArcTo(current, curX, curY, cv.data[0], cv.data[1], cv.data[2], cv.data[3],
                             cv.data[4]);
                break;
            }

            case Path::CommandType::Arc: {
                if (cv.dataCount < 6) break;
                float cx = cv.data[0], cy = cv.data[1], r = cv.data[2];
                float a0 = cv.data[3], a1 = cv.data[4];
                bool cw = cv.data[5] > 0.5f;
                if (r <= 0.f) break;

                float sx = cx + std::cos(a0) * r;
                float sy = cy + std::sin(a0) * r;
                if (current.empty()) {
                    startSubpath(sx, sy);
                } else {
                    float dx = curX - sx, dy = curY - sy;
                    if (dx * dx + dy * dy > kDupPointEpsSq) {
                        current.push_back({sx, sy});
                        curX = sx;
                        curY = sy;
                    }
                }
                float sweep = sweepForArc(a0, a1, cw);
                appendArcSamples(current, cx, cy, r, a0, sweep);
                float endA = a0 + sweep;
                curX = cx + std::cos(endA) * r;
                curY = cy + std::sin(endA) * r;
                break;
            }

            case Path::CommandType::Rect: {
                if (cv.dataCount >= 4) {
                    if (!current.empty()) {
                        result.push_back(std::move(current));
                        current.clear();
                    }
                    Rect r{cv.data[0], cv.data[1], cv.data[2], cv.data[3]};
                    CornerRadius cr{};
                    if (cv.dataCount >= 8) {
                        cr = CornerRadius{cv.data[4], cv.data[5], cv.data[6], cv.data[7]};
                    }
                    auto contour = flattenedRect(r, cr);
                    if (!contour.empty()) {
                        result.push_back(std::move(contour));
                    }
                }
                break;
            }

            case Path::CommandType::Circle: {
                if (!current.empty()) {
                    result.push_back(std::move(current));
                    current.clear();
                }
                float cx = cv.data[0], cy = cv.data[1], r = cv.data[2];
                int const segments = circleSegmentsForRadius(r);
                current.reserve(static_cast<size_t>(segments) + 1u);
                float const dAngle = kTwoPi / static_cast<float>(segments);
                float const stepCos = std::cos(dAngle);
                float const stepSin = std::sin(dAngle);
                float rx = r;
                float ry = 0.f;
                current.push_back({cx + r, cy});
                for (int i = 1; i < segments; ++i) {
                    float const nx = rx * stepCos - ry * stepSin;
                    float const ny = rx * stepSin + ry * stepCos;
                    rx = nx;
                    ry = ny;
                    current.push_back({cx + rx, cy + ry});
                }
                current.push_back({cx + r, cy});
                result.push_back(std::move(current));
                current.clear();
                curX = cx + r;
                curY = cy;
                break;
            }

            case Path::CommandType::Ellipse: {
                if (!current.empty()) {
                    result.push_back(std::move(current));
                    current.clear();
                }
                float cx = cv.data[0], cy = cv.data[1];
                float rx = cv.data[2], ry = cv.data[3];
                float maxR = std::max(rx, ry);
                int const segments = circleSegmentsForRadius(maxR);
                current.reserve(static_cast<size_t>(segments) + 1u);
                float const dAngle = kTwoPi / static_cast<float>(segments);
                float const stepCos = std::cos(dAngle);
                float const stepSin = std::sin(dAngle);
                float ux = 1.f;
                float uy = 0.f;
                current.push_back({cx + rx, cy});
                for (int i = 1; i < segments; ++i) {
                    float const nx = ux * stepCos - uy * stepSin;
                    float const ny = ux * stepSin + uy * stepCos;
                    ux = nx;
                    uy = ny;
                    current.push_back({cx + ux * rx, cy + uy * ry});
                }
                current.push_back({cx + rx, cy});
                result.push_back(std::move(current));
                current.clear();
                curX = cx + rx;
                curY = cy;
                break;
            }

            case Path::CommandType::Close:
                if (!current.empty()) current.push_back({startX, startY});
                curX = startX;
                curY = startY;
                break;

            default:
                break;
        }
    }
    if (!current.empty())
        result.push_back(std::move(current));
    return result;
}

void PathFlattener::flattenCubic(std::vector<Point>& out, float x0, float y0, float x1, float y1,
                                 float x2, float y2, float x3, float y3, float tol, int depth) {
    if (depth > 10) {
        out.push_back({x3, y3});
        return;
    }
    float dx = x3 - x0, dy = y3 - y0;
    float d = std::abs((x1 - x3) * dy - (y1 - y3) * dx) + std::abs((x2 - x3) * dy - (y2 - y3) * dx);
    if (d * d < tol * tol * (dx * dx + dy * dy)) {
        out.push_back({x3, y3});
        return;
    }
    float x01 = (x0 + x1) * 0.5f, y01 = (y0 + y1) * 0.5f;
    float x12 = (x1 + x2) * 0.5f, y12 = (y1 + y2) * 0.5f;
    float x23 = (x2 + x3) * 0.5f, y23 = (y2 + y3) * 0.5f;
    float x012 = (x01 + x12) * 0.5f, y012 = (y01 + y12) * 0.5f;
    float x123 = (x12 + x23) * 0.5f, y123 = (y12 + y23) * 0.5f;
    float x0123 = (x012 + x123) * 0.5f, y0123 = (y012 + y123) * 0.5f;
    flattenCubic(out, x0, y0, x01, y01, x012, y012, x0123, y0123, tol, depth + 1);
    flattenCubic(out, x0123, y0123, x123, y123, x23, y23, x3, y3, tol, depth + 1);
}

void PathFlattener::flattenQuad(std::vector<Point>& out, float x0, float y0, float cx, float cy,
                                float x1, float y1, float tol, int depth) {
    if (depth > 10) {
        out.push_back({x1, y1});
        return;
    }
    float dx = x1 - x0, dy = y1 - y0;
    float d = std::abs((cx - x1) * dy - (cy - y1) * dx);
    if (d * d < tol * tol * (dx * dx + dy * dy)) {
        out.push_back({x1, y1});
        return;
    }
    float x01 = (x0 + cx) * 0.5f, y01 = (y0 + cy) * 0.5f;
    float xc1 = (cx + x1) * 0.5f, yc1 = (cy + y1) * 0.5f;
    float xm = (x01 + xc1) * 0.5f, ym = (y01 + yc1) * 0.5f;
    flattenQuad(out, x0, y0, x01, y01, xm, ym, tol, depth + 1);
    flattenQuad(out, xm, ym, xc1, yc1, x1, y1, tol, depth + 1);
}

TessellatedPath PathFlattener::tessellateFill(const std::vector<Point>& polyline, const Color& color) {
    TessellatedPath result;
    if (polyline.size() < 3) return result;

    size_t convexCount = 0;
    if (isSimpleConvexPolygon(polyline, convexCount)) {
        return emitConvexFan(polyline, convexCount, color);
    }

    auto& arena = threadTessArena();
    arena.reset();
    TESSalloc alloc = arena.makeTessAlloc();
    TESStesselator* tess = tessNewTess(&alloc);
    if (!tess) {
        arena.reset();
        return result;
    }

    tessAddContour(tess, 2, polyline.data(), sizeof(Point), static_cast<int>(polyline.size()));

    if (!tessTesselate(tess, TESS_WINDING_NONZERO, TESS_POLYGONS, 3, 2, nullptr)) {
        arena.reset();
        return result;
    }

    const float* verts = tessGetVertices(tess);
    const int* elems = tessGetElements(tess);
    int nelems = tessGetElementCount(tess);

    result.vertices.reserve(static_cast<size_t>(nelems) * 3);
    for (int i = 0; i < nelems; i++) {
        int const i0 = elems[i * 3 + 0];
        int const i1 = elems[i * 3 + 1];
        int const i2 = elems[i * 3 + 2];
        if (i0 == TESS_UNDEF || i1 == TESS_UNDEF || i2 == TESS_UNDEF) {
            continue;
        }
        int const tri[3] = {i0, i1, i2};
        for (int idx : tri) {
            PathVertex v{};
            v.x = verts[idx * 2];
            v.y = verts[idx * 2 + 1];
            v.color[0] = color.r;
            v.color[1] = color.g;
            v.color[2] = color.b;
            v.color[3] = color.a;
            result.vertices.push_back(v);
        }
    }

    arena.reset();
    return result;
}

TessellatedPath PathFlattener::tessellateFillContours(const std::vector<std::vector<Point>>& contours,
                                                      const Color& color,
                                                      int tessWindingRule) {
    TessellatedPath result;
    if (contours.empty()) return result;

    if (contours.size() == 1) {
        size_t convexCount = 0;
        if (isSimpleConvexPolygon(contours[0], convexCount)) {
            return emitConvexFan(contours[0], convexCount, color);
        }
    }

    auto& arena = threadTessArena();
    arena.reset();
    TESSalloc alloc = arena.makeTessAlloc();
    TESStesselator* tess = tessNewTess(&alloc);
    if (!tess) {
        arena.reset();
        return result;
    }

    for (const auto& polyline : contours) {
        if (polyline.size() < 3) continue;
        tessAddContour(tess, 2, polyline.data(), sizeof(Point), static_cast<int>(polyline.size()));
    }

    if (!tessTesselate(tess, tessWindingRule, TESS_POLYGONS, 3, 2, nullptr)) {
        arena.reset();
        return result;
    }

    const float* verts = tessGetVertices(tess);
    const int* elems = tessGetElements(tess);
    int nelems = tessGetElementCount(tess);

    result.vertices.reserve(static_cast<size_t>(nelems) * 3);
    for (int i = 0; i < nelems; i++) {
        int const i0 = elems[i * 3 + 0];
        int const i1 = elems[i * 3 + 1];
        int const i2 = elems[i * 3 + 2];
        if (i0 == TESS_UNDEF || i1 == TESS_UNDEF || i2 == TESS_UNDEF) {
            continue;
        }
        int const tri[3] = {i0, i1, i2};
        for (int idx : tri) {
            PathVertex v{};
            v.x = verts[idx * 2];
            v.y = verts[idx * 2 + 1];
            v.color[0] = color.r;
            v.color[1] = color.g;
            v.color[2] = color.b;
            v.color[3] = color.a;
            result.vertices.push_back(v);
        }
    }

    arena.reset();
    return result;
}

TessellatedPath PathFlattener::tessellateStroke(const std::vector<Point>& polyline, float strokeWidth,
                                                const Color& color,
                                                StrokeJoin join, StrokeCap cap) {
    TessellatedPath result;
    if (polyline.size() < 2) return result;

    float hw = strokeWidth * 0.5f;

    std::vector<Point> pts(polyline.begin(), polyline.end());
    bool closed = false;
    if (pts.size() >= 2 && nearlySamePoint(pts.front(), pts.back())) {
        pts.pop_back();
        closed = true;
    }
    if (pts.size() < 2) return result;
    if (closed && pts.size() >= 3)
        return tessellateStrokeClosedRing(pts, hw, color);

    if (join == StrokeJoin::Round && cap == StrokeCap::Round)
        return tessellateStrokeRoundJoinRoundCap(pts, hw, color);

    std::vector<Point> const& pl = pts;
    size_t const n = pl.size();

    // Expand an open polyline to a closed polygon: outer strip, then inner strip (reversed).
    // Interior joints must use a miter between incoming and outgoing edges; using only the
    // outgoing normal at each vertex (previous implementation) made stroke width collapse on the
    // short leg of bends (e.g. a ✓ drawn as one 3-point chain).
    std::vector<Point> expanded(n * 2 + 1);
    for (size_t i = 0; i < n; ++i) {
        if (i == 0 || i + 1 == n) {
            float nx, ny;
            edgeNormalOpenPoly(pl, i, nx, ny);
            expanded[i] = {pl[i].x + nx * hw, pl[i].y + ny * hw};
            expanded[n * 2 - 1 - i] = {pl[i].x - nx * hw, pl[i].y - ny * hw};
        } else {
            float ox, oy, ix, iy;
            miterOffset(pl[i - 1], pl[i], pl[i + 1], hw, ox, oy, ix, iy);
            expanded[i] = {ox, oy};
            expanded[n * 2 - 1 - i] = {ix, iy};
        }
    }
    expanded[n * 2] = expanded[0];

    return tessellateFill(expanded, color);
}

int PathFlattener::tessWindingFromFillRule(FillRule rule) {
  return rule == FillRule::EvenOdd ? TESS_WINDING_ODD : TESS_WINDING_NONZERO;
}

} // namespace lambdaui
