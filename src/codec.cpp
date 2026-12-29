// SPDX-License-Identifier: MIT
#include "windsplat/codec.hpp"
#ifdef WINDSPLAT_COMPUTE
#include "../metal/input.hpp"
#endif
#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <limits>
#include <numeric>
#include <stdexcept>
#include <string>
#include <type_traits>
#include <unordered_map>
#include <vector>
#include <zstd.h>
#ifdef __ARM_FEATURE_CRC32
#include <arm_acle.h>
#endif

namespace windsplat {
namespace {
using namespace std;
inline void check(bool ok, const char* why) {
    if (!ok)
        throw runtime_error(why);
}
struct Point {
    uint16_t x, y, z;
    uint8_t dx, dy, major, minor, angle, thickness, r, g, b, a;
};

static_assert(sizeof(Point) == 16 && sizeof(float) == 4 && numeric_limits<float>::is_iec559);
constexpr unsigned header = 40, row = 64, limit = 1048576;
void validate(const Options& o) {
    uint32_t test = 1;
    check(*(const uint8_t*)&test == 1, "Requires little-endian host");
    check(o.stride == 16 || (o.stride == 32 && !o.lattice), "Record width");
    check(!o.plan || (o.lattice && o.group <= 4), "Planning requires lattice and group <= 4");
    check(o.width > 0 && o.width <= 4096 && o.height > 0 && o.height <= 4096,
          "Invalid registration grid");
    check(o.fps_num && o.fps_den && o.group >= 1 && o.group <= 64 && o.level >= 1 && o.level <= 19,
          "Invalid options");
}
void timing(const Timing& e, const Entry* prev) {
    check(e.hold && uint64_t(e.frame) + e.hold <= UINT32_MAX, "Invalid duration");
    check(!prev || e.frame == prev->frame + prev->hold, "Non-contiguous timeline");
    for (float a : e.lens)
        check(isfinite(a), "Invalid lens");
}
inline uint32_t checksum(const void* src, size_t len) {
#ifdef __ARM_FEATURE_CRC32
    const auto* p = (const uint8_t*)src;
    unsigned s = ~0u;
    while (len >= 8) {
        uint64_t v;
        memcpy(&v, p, 8);
        s = __crc32d(s, v);
        p += 8;
        len -= 8;
    }
    while (len-- > 0)
        s = __crc32b(s, *p++);
    return ~s;
#else
    static const auto table = []() {
        array<uint32_t, 256> t{};
        for (uint32_t i = 0; i < 256; i++) {
            unsigned v = i;
            for (int b = 0; b < 8; ++b)
                v = (v >> 1) ^ ((v & 1) ? 0xedb88320 : 0);
            t[i] = v;
        }
        return t;
    }();
    auto p = (const uint8_t*)src;
    unsigned s = ~0u;
    for (size_t i = 0; i < len; i++)
        s = (s >> 8) ^ table[(s ^ p[i]) & 255];
    return ~s;
#endif
}
inline uint32_t word(const uint8_t* p) {
    uint32_t x;
    memcpy(&x, p, 4);
    return x;
}
// Tile addresses are stable across poses. The fitter visits 8x8 blocks, then
// quadtree children in Morton order. Single-pixel refinements follow in rows.

struct Grid {
    unsigned width, height, grid;
    Grid(const Options& o)
        : width((o.width + 7) & ~7u), height((o.height + 7) & ~7u), grid(width * height) {}
    inline unsigned address(Point g) const {
        unsigned x = g.x / 16, y = g.y / 16;
        if (g.major == 12)
            return grid * 4 + y * width + x;
        unsigned m = (x & 1) + 2 * (y & 1) + 2 * (x & 2) + 4 * (y & 2) + 4 * (x & 4) + 8 * (y & 4);
        unsigned power = (g.x & 8) ? 0 : (g.x & 16) ? 1 : (g.x & 32) ? 2 : 3;
        return ((y / 8 * (width / 8) + x / 8) * 64 + m) * 4 + power;
    }
    inline void center(unsigned k, Point& g) const {
        if (k >= grid * 4) {
            k -= grid * 4;
            g.x = (k % width) * 16 + 8;
            g.y = (k / width) * 16 + 8;
            return;
        }
        static constexpr auto offsets = []() {
            array<uint16_t, 256> lut{};
            for (int i = 0; i < 256; i++) {
                int m = i >> 2, adjust = (i & 3) ? 0 : 8;
                int x = (m & 1) + ((m >> 1) & 2) + ((m >> 2) & 4);
                int y = ((m >> 1) & 1) + ((m >> 2) & 2) + ((m >> 3) & 4);
                lut[i] = ((y * 16 + adjust) << 8) | (x * 16 + adjust);
            }
            return lut;
        }();
        unsigned t = k >> 8, cols = width / 8;
        auto off = offsets[k & 255];
        g.x = (t % cols) * 128 + (off & 255);
        g.y = (t / cols) * 128 + (off >> 8);
    }
};
struct Site {
    uint32_t id;
    Point p;
    uint8_t group;
};
using Frame = vector<Site>;
inline uint32_t bucket(const Site& s) { return (unsigned(s.group) << 16) + (65535 - s.p.z); }
inline void drawOrder(const Frame& a, vector<uint32_t>& dst) {
    // Counting sort is stable. Never approximate order with an unstable
    // sort or an ordering by the final radii, which changed at the contours.
    unsigned m = 0;
    for (auto& s : a)
        m = max(m, bucket(s));
    check(m < 8 * 65536, "Depth groups");
    vector<uint32_t> start(m + 1);
    for (auto& s : a)
        ++start[bucket(s)];
    uint32_t at = 0;
    for (auto& v : start) {
        uint32_t n = v;
        v = at;
        at += n;
    }
    dst.resize(a.size());
    for (unsigned i = 0; i < a.size(); ++i)
        dst[start[bucket(a[i])]++] = i;
}
inline void decorrelate(Point& p) {
    p.r -= p.g;
    p.b -= p.g;
}
inline void correlate(Point& p) {
    p.r += p.g;
    p.b += p.g;
}

void put(Bytes& buf, uint32_t v) {
    size_t i = buf.size();
    buf.resize(i + 4);
    memcpy(buf.data() + i, &v, 4);
}
void set(Bytes& buf, size_t i, uint32_t v) { memcpy(buf.data() + i, &v, 4); }
struct Compressor {
    unique_ptr<ZSTD_CCtx, decltype(&ZSTD_freeCCtx)> ctx{ZSTD_createCCtx(), ZSTD_freeCCtx};
    Bytes scratch;
    size_t price(const uint8_t* p, size_t length, int level = 1) {
        check(bool(ctx), "Missing compression context");
        scratch.resize(ZSTD_compressBound(length));
        auto n = ZSTD_compressCCtx(ctx.get(), scratch.data(), scratch.size(), p, length, level);
        check(!ZSTD_isError(n), "Compression failed");
        return n;
    }
    Bytes pack(const Bytes& b, int level) {
        auto n = price(b.data(), b.size(), level);
        return Bytes(scratch.begin(), scratch.begin() + n);
    }
};
// The ordered path treats fields as bytes. This preserves NaN payloads,
// quaternions, alpha, arbitrary order, births and deaths without remeshing.
// Delta-code the bit patterns as whole 32-bit words where carries matter.
// The first six words of an ordinary splat are floats. No float arithmetic
// is involved, even for subnormals, infinities or signed zero.
Bytes wordTrial(const Bytes& in, const Bytes& base, const Bytes& lanes, Compressor& z, int level) {
    unsigned n = in.size() / 32;
    Bytes wordPlanes(4 * n), choice(lanes);
    uint32_t modes = 0;
    for (unsigned k = 0; k < 6; ++k) {
        auto start = 8 + n * 4 * k;
        uint32_t first = word(in.data() + 4 * k);
        unsigned j = 1;
        while (j < n && word(in.data() + j * 32 + 4 * k) == first)
            ++j;
        if (j == n)
            continue;
        auto best = z.price(lanes.data() + start, n * 4);
        unsigned selected = 0;
        for (unsigned m = 1; m < (base.empty() ? 4 : 8); ++m) {
            uint32_t last[3] = {};
            for (unsigned i = 0, at = k * 4; i < n; ++i, at += 32) {
                uint32_t v = word(in.data() + at);
                if ((m & 4) && at < base.size())
                    v -= word(base.data() + at);
                for (unsigned l = 0; l < (m & 3); ++l) {
                    auto x = v;
                    v -= last[l];
                    last[l] = x;
                }
                for (unsigned l = 0; l < 4; ++l)
                    wordPlanes[i + l * n] = v >> (8 * l);
            }
            auto price = z.price(wordPlanes.data(), wordPlanes.size());
            if (price < best) {
                best = price;
                selected = m;
                memcpy(choice.data() + start, wordPlanes.data(), wordPlanes.size());
            }
        }
        if (selected) {
            uint32_t keep = ~(15u << (k * 4));
            set(choice, 0, word(choice.data()) & keep);
            set(choice, 4, (word(choice.data() + 4) & keep) | ((selected & 4) ? ~keep : 0u));
            modes |= selected << (k * 4);
        }
    }
    if (!modes || (!base.empty() && !word(choice.data() + 4)))
        return {};
    put(choice, modes);
    return z.pack(choice, level);
}
Bytes ordered(const Bytes& in, const Bytes& base, unsigned w, Compressor& z, int level) {
    unsigned n = in.size() / w;
    Bytes a(n), b(n), c(n), d(n), buf(8 + in.size());
    unsigned predict = 0, temporal = 0;
    for (unsigned l = 0; l < w; ++l) {
        uint8_t last = 0, prev = 0;
        for (unsigned i = 0, j = l; i < n; i++, j += w) {
            a[i] = in[j];
            b[i] = a[i] - last;
            last = a[i];
            c[i] = a[i] - (j < base.size() ? base[j] : 0);
            d[i] = c[i] - prev;
            prev = c[i];
        }
        const Bytes* candidates[] = {&a, &b, &c, &d};
        unsigned best = 0;
        size_t cost = n + 1000;
        for (unsigned k = 0; k < (base.empty() ? 2 : 4); ++k) {
            auto size = z.price(candidates[k]->data(), n);
            if (size < cost) {
                best = k;
                cost = size;
            }
        }
        if (best & 1)
            predict |= 1u << l;
        if (best & 2)
            temporal |= 1u << l;
        memcpy(buf.data() + 8 + l * n, candidates[best]->data(), n);
    }
    set(buf, 0, predict);
    set(buf, 4, temporal);
    auto plain = z.pack(buf, level);
    if (w == 32 && n >= 32 && level >= 3) {
        auto alt = wordTrial(in, base, buf, z, level);
        if (!alt.empty() && alt.size() < plain.size())
            return alt;
    }
    return plain;
}
void undoOrdered(const Bytes& data, const Bytes& base, Bytes& out, unsigned w) {
    unsigned n = (data.size() - 8) / w;
    unsigned modes = data.size() == 12 + n * w ? word(data.data() + 8 + n * w) : 0;
    check(!(modes & 0xff888888u), "Unknown word predictor");
    unsigned predict = word(data.data()), temporal = word(data.data() + 4);
    check((temporal != 0) == (!base.empty()) && (w == 32 || !((predict | temporal) >> 16)),
          "Invalid ordered mode");
    out.resize(n * w);
    for (unsigned l = 0; l < w; ++l) {
        unsigned mode = (modes >> ((l / 4) * 4)) & 7;
        if (mode) {
            check(l % 4 == 0 && !(predict & (15u << l)) &&
                      ((temporal >> l) & 15) == ((mode & 4) ? 15 : 0),
                  "Inconsistent word masks");
            uint32_t last[3] = {};
            auto start = data.data() + 8 + n * l;
            for (unsigned i = 0, j = l; i < n; ++i, j += w) {
                uint32_t v = 0;
                for (unsigned b = 0; b < 4; ++b)
                    v |= uint32_t(start[i + b * n]) << (8 * b);
                for (int b = int(mode & 3) - 1; b >= 0; --b) {
                    v += last[b];
                    last[b] = v;
                }
                if ((mode & 4) && j < base.size())
                    v += word(base.data() + j);
                set(out, j, v);
            }
            l += 3;
            continue;
        }
        bool diff = (predict >> l) & 1, ref = (temporal >> l) & 1;
        uint8_t val = 0;
        for (unsigned i = 0, j = l; i < n; ++i, j += w) {
            val = data[8 + l * n + i] + (diff ? val : 0);
            out[j] = val + (ref && j < base.size() ? base[j] : 0);
        }
    }
}

// Smooth surfaces carry a slope. Extrapolate from the last site in 1/16
// pixel units, using integer arithmetic so decompression agrees across CPUs.
uint16_t plane(const Point& p, const Point& prev) {
    int dot = (int(p.x) - prev.x) * (prev.dx - 128) + (int(p.y) - prev.y) * (prev.dy - 128);
    return prev.z + dot * 3 / 50;
}
unsigned zig(uint16_t d) { return ((d << 1) & 65535) ^ (d >= 32768 ? 65535 : 0); }
uint16_t unzig(unsigned d) { return (d >> 1) ^ -(d & 1u); }
struct Pose {
    Frame sites;
    Bytes bytes;
    bool spatial = false;
#ifdef WINDSPLAT_INSPECT
    // Optional educational viewer data. No stream changes or release-build cost.
    Bytes unsorted_guide, guide;
#endif
};
struct Candidate {
    Bytes key, delta;
};
// Only use the reversible grid transform if every center can be recovered.
// Unknown layouts, long depth-order runs and arbitrary splats stay ordered.
bool registerPose(const Bytes& raw, const Grid& grid, Frame& f, Bytes& patches) {
    if (grid.grid * 5 > 1u << 24)
        return false;
    unsigned n = raw.size() / 16;
    f.resize(n);
    vector<unsigned> indices(n), inverse(n), order;
    iota(indices.begin(), indices.end(), 0);
    unsigned group = 0;
    for (unsigned i = 0; i < n; ++i) {
        auto& s = f[i];
        auto& p = s.p;
        memcpy(&p, raw.data() + 16 * i, 16);
        if (p.x / 16 >= grid.width || p.y / 16 >= grid.height)
            return false;
        s.id = grid.address(p);
        Point test{};
        grid.center(s.id, test);
        if (p.x != test.x || p.y != test.y)
            return false;
        if (i && p.z > f[i - 1].p.z)
            ++group;
        if (group >= 8)
            return false;
        s.group = group;
        decorrelate(p);
    }
    stable_sort(indices.begin(), indices.end(), [&](auto a, auto b) { return f[a].id < f[b].id; });
    Frame temp(n);
    for (unsigned i = 0; i < n; ++i) {
        temp[i] = f[indices[i]];
        inverse[indices[i]] = i;
    }
    f.swap(temp);
    drawOrder(f, order);
    for (unsigned i = 0; i < n; ++i)
        if (order[i] != inverse[i]) {
            put(patches, i);
            put(patches, inverse[i]);
        }
    return patches.size() <= n * 2;
}
// Screen-space block matching for drawings that move between captures.
// The encoder searches, the player only performs a table lookup. The
// last sample in a pixel (usually an edge refinement) wins ties.
struct Motion {
    unsigned width, height, cols, count;
    const Frame& ref;
    vector<int> raster;
    Motion(const Grid& grid, const Frame& f)
        : width(grid.width), height(grid.height), cols((width + 31) / 32),
          count(cols * ((height + 31) / 32)), ref(f), raster(width * height, -1) {
        for (unsigned i = 0; i < f.size(); ++i) {
            auto& p = f[i].p;
            raster[(p.y / 16) * width + p.x / 16] = i;
        }
    }
    unsigned tile(const Point& p) const { return p.x / 512 + (p.y / 512) * cols; }
    const Point* get(const Point& p, int dx, int dy) const {
        unsigned x = p.x / 16 + dx, y = p.y / 16 + dy;
        if (x >= width || y >= height)
            return nullptr;
        int i = raster[x + y * width];
        return i < 0 ? nullptr : &ref[i].p;
    }
    const Point* at(const Point& p, const uint8_t* v) const {
        auto t = tile(p);
        return get(p, int(v[t]) - 128, int(v[count + t]) - 128);
    }
    Bytes estimate(const Frame& frame) const {
        vector<vector<unsigned>> bins(count);
        for (unsigned i = 0; i < frame.size(); ++i)
            bins[tile(frame[i].p)].push_back(i);
        Bytes field(count * 2, 128);
        for (unsigned t = 0; t < count; ++t) {
            auto& b = bins[t];
            if (b.empty())
                continue;
            unsigned best = UINT32_MAX;
            int x = 0, y = 0;
            auto score = [&](int dx, int dy) {
                if (abs(dx) > 127 || abs(dy) > 127)
                    return;
                unsigned loss = abs(dx) + abs(dy);
                for (unsigned j = 0; j < b.size(); j += (b.size() + 31) / 32) {
                    auto& p = frame[b[j]].p;
                    auto q = get(p, dx, dy);
                    if (!q)
                        loss += 128;
                    else {
                        int gray = abs(p.g - q->g) * 2;
                        int normal = abs(p.dx - q->dx) + abs(p.dy - q->dy);
                        loss +=
                            min(128, gray + normal + abs(p.major - q->major) + abs(p.a - q->a) / 4);
                    }
                    if (loss >= best)
                        return;
                }
                best = loss;
                x = dx;
                y = dy;
            };
            score(0, 0);
            auto seed = [&](unsigned k) {
                score(int(field[k]) - 128, int(field[k + count]) - 128);
            };
            if (t % cols)
                seed(t - 1);
            if (t >= cols)
                seed(t - cols);
            for (int step = 32; step; step /= 2) {
                int a = x, c = y;
                for (int u = -step; u <= step; u += step)
                    for (int v = -step; v <= step; v += step)
                        if (u || v)
                            score(a + u, c + v);
            }
            field[t] = 128 + x;
            field[t + count] = 128 + y;
        }
        return field;
    }
};
constexpr unsigned flow = 1u << 16;
constexpr unsigned slope = 1 << 12, fold = 1 << 13;
Candidate spatial(bool motion, const Grid& grid, const Frame& frame, const Frame& prev,
                  const Bytes& patches, Compressor& z, int level) {
    unsigned n = frame.size();
    Bytes buf(4 + n * 16), inter(4 + n * 16), depth(n * 2), normal(n * 2);
    unsigned lastKey = 0, pr = 0;
    Point last{};
    for (unsigned j = 0; j < n; ++j) {
        const auto& s = frame[j];
        const auto& p = s.p;
        unsigned diff = s.id - lastKey;
        lastKey = s.id;
        auto b = buf.data() + 4 + j;
        b[0] = diff;
        b[n] = diff >> 8;
        b[n * 2] = diff >> 16;
        b[n * 3] = s.group;
        Point r = last;
        r.major = r.minor = r.angle = r.thickness = r.a = 0;
        while (pr < prev.size() && prev[pr].id < s.id)
            ++pr;
        Point base = r;
        if (pr < prev.size() && prev[pr].id == s.id)
            base = prev[pr++].p;
        auto emit = [&](uint8_t* row, const Point& predicted) {
            uint16_t v = p.z - predicted.z;
            row[n * 4] = v;
            row[n * 5] = v >> 8;
            for (int l = 6; l < 16; l++)
                row[n * l] = ((const uint8_t*)&p)[l] - ((const uint8_t*)&predicted)[l];
        };
        emit(b, r);
        emit(inter.data() + 4 + j, base);
        uint16_t v = p.z - plane(p, last);
        depth[j] = v;
        depth[n + j] = v >> 8;
        for (int k = 0; k < 2; k++)
            normal[j + n * k] = ((const uint8_t*)&p)[6 + k];
        last = p;
    }
    buf.insert(buf.end(), patches.begin(), patches.end());
    auto dst = buf.data() + 4;
    auto dz = dst + n * 4;
    Bytes standard(dz, dz + n * 2);
    auto cost = z.price(dz, n * 2);
    unsigned mode = 0;
    // Trial prices use a fast setting, followed by one full packet comparison.
    for (unsigned flag : {slope, fold, slope | fold}) {
        auto src = (flag & slope) ? depth.data() : standard.data();
        Bytes alt(src, src + 2 * n);
        if (flag & fold)
            for (unsigned i = 0; i < n; i++) {
                unsigned x = zig(src[i] + 256 * src[i + n]);
                alt[i] = x;
                alt[i + n] = x >> 8;
            }
        auto price = z.price(alt.data(), n * 2);
        if (price < cost) {
            mode = flag;
            cost = price;
            memcpy(dz, alt.data(), n * 2);
        }
    }
    for (int k = 0; k < 2; ++k) {
        auto a = normal.data() + n * k, b = dst + n * (6 + k);
        if (z.price(a, n) < z.price(b, n)) {
            mode |= 1u << (14 + k);
            memcpy(b, a, n);
        }
    }
    set(buf, 0, mode);
    Candidate result;
    result.key = z.pack(buf, level);
    if (!prev.empty()) {
        auto trial = [&](const Bytes& residual, const Bytes& field) {
            Bytes choice = buf;
            auto target = choice.data() + 4;
            unsigned flags = mode, mask = 0;
            for (unsigned l = 0; l < 12; l += (l ? 1 : 2)) {
                unsigned length = n * (l ? 1 : 2);
                auto a = target + n * (4 + l);
                auto b = residual.data() + 4 + n * (4 + l);
                if (z.price(b, length) < z.price(a, length)) {
                    mask |= 1u << l;
                    memcpy(a, b, length);
                    if (l == 0)
                        flags &= ~(slope | fold);
                    if (l == 2 || l == 3)
                        flags &= ~(1u << (12 + l));
                }
            }
            if (mask) {
                set(choice, 0, flags | mask | (field.empty() ? 0 : flow));
                choice.insert(choice.end(), field.begin(), field.end());
                auto compressed = z.pack(choice, level);
                if (result.delta.empty() || compressed.size() < result.delta.size())
                    result.delta = std::move(compressed);
            }
        };
        trial(inter, {});
        if (motion && n >= 1024) {
            Motion m(grid, prev);
            auto field = m.estimate(frame);
            Point prior{};
            for (unsigned j = 0; j < n; ++j) {
                const auto& p = frame[j].p;
                const Point* base = m.at(p, field.data());
                prior.major = prior.minor = prior.angle = prior.thickness = prior.a = 0;
                if (!base)
                    base = &prior;
                auto row = inter.data() + 4 + j;
                uint16_t v = p.z - base->z;
                row[n * 4] = v;
                row[n * 5] = v >> 8;
                for (unsigned l = 6; l < 16; ++l)
                    row[n * l] = ((const uint8_t*)&p)[l] - ((const uint8_t*)base)[l];
                prior = p;
            }
            trial(inter, field);
        }
    }
    return result;
}
void scatter(Pose& pose, const Bytes& data, size_t first, size_t end,
             vector<unsigned>* scratch = nullptr) {
    auto& f = pose.sites;
    unsigned n = f.size();
    // Stable counting sort directly into the destination. Painter-order
    // replacements are last-writer-wins and apply to the same sorted source.
    unsigned m = 0;
    for (const auto& q : f)
        m = max(m, bucket(q));
    check(m < 8 * 65536, "Depth groups");
    vector<unsigned> local;
    auto& start = scratch ? *scratch : local;
    start.assign(m + 1, 0);
    for (const auto& q : f)
        ++start[bucket(q)];
    unsigned base = 0;
    for (auto& v : start) {
        unsigned count = v;
        v = base;
        base += count;
    }
    pose.bytes.resize(n * 16);
#ifdef WINDSPLAT_INSPECT
    const bool inspect = pose.unsorted_guide.size() == n * 4u;
    pose.guide.resize(inspect ? n * 4u : 0);
#endif
    auto emit = [&](unsigned at, const Site& site) {
        auto p = site.p;
        correlate(p);
        memcpy(pose.bytes.data() + 16 * at, &p, 16);
#ifdef WINDSPLAT_INSPECT
        if (inspect)
            memcpy(pose.guide.data() + 4 * at, pose.unsorted_guide.data() + 4 * (&site - f.data()), 4);
#endif
    };
    for (const auto& q : f)
        emit(start[bucket(q)]++, q);
    for (size_t i = first; i < end; i += 8) {
        unsigned at = word(&data[i]), from = word(&data[i + 4]);
        check(at < n && from < n, "Invalid permutation");
        emit(at, f[from]);
    }
}
void undoSpatial(const Bytes& data, unsigned n, const Grid& g, const Frame& previous, Pose& pose) {
    unsigned mode = word(data.data());
    check(!(mode & ~0x1fffdu) && bool(mode & 0xffd) == !previous.empty(), "Invalid spatial mode");
    unique_ptr<Motion> motion;
    size_t end = data.size();
    if (mode & flow) {
        check(!previous.empty(), "Motion without reference");
        motion = make_unique<Motion>(g, previous);
        check(end >= 4 + 16 * n + motion->count * 2, "Missing motion vectors");
        end -= motion->count * 2;
    }
    check(end <= 4 + 18 * n && !((end - 4) % 8), "Invalid patch length");
    auto& f = pose.sites;
    f.resize(n);
    unsigned key = 0, pr = 0;
    Point last{};
    for (unsigned i = 0; i < n; ++i) {
        auto b = data.data() + 4 + i;
        key += b[0] + (b[n] << 8) + (b[n * 2] << 16);
        check(key < g.grid * 5, "Site outside grid");
        auto& s = f[i];
        s.id = key;
        auto& p = s.p;
        g.center(key, p);
        const Point* ref = nullptr;
        if (motion)
            ref = motion->at(p, data.data() + end);
        else {
            while (pr < previous.size() && previous[pr].id < key)
                ++pr;
            if (pr < previous.size() && previous[pr].id == key)
                ref = &previous[pr++].p;
        }
        uint16_t d = b[n * 4] + (b[n * 5] << 8);
        if (mode & fold)
            d = unzig(d);
        p.z = d + ((ref && (mode & 1)) ? ref->z : (mode & slope) ? plane(p, last) : last.z);
        for (int l = 2; l < 12; ++l) {
            uint8_t r = 0;
            if (ref && (mode & (1u << l)))
                r = ((const uint8_t*)ref)[4 + l];
            else if (((l == 2 || l == 3) && !(mode & (1u << (12 + l)))) || (l >= 8 && l <= 10))
                r = ((const uint8_t*)&last)[4 + l];
            ((uint8_t*)&p)[l + 4] = uint8_t(b[n * (4 + l)] + r);
        }
        s.group = b[n * 3];
        check(s.group < 8, "Invalid layer");
        last = p;
    }
    scatter(pose, data, 4 + 16 * n, end);
}

#include "lattice.inc"

Bytes directory(const Options& o, const vector<Entry>& toc, bool tracked = false, bool tree = false,
                bool fast = false) {
    Bytes b{'W', 'S', 'P',
            uint8_t(fast        ? '6'
                    : tree      ? '5'
                    : tracked   ? '4'
                    : o.lattice ? '3'
                                : '2')};
    for (unsigned x :
         {unsigned(toc.size()), o.stride, o.fps_num, o.fps_den, o.width, o.height, o.group, 0u, 0u})
        put(b, x);
    for (auto& e : toc) {
        put(b, e.frame);
        put(b, e.hold);
        put(b, e.count);
        put(b, e.key);
        put(b, e.offset);
        put(b, e.offset >> 32);
        put(b, e.bytes);
        put(b, e.raw);
        put(b, e.crc);
        put(b, e.packet_crc);
        put(b, e.lattice ? 2 : e.spatial);
        put(b, e.coding);
        for (auto f : e.lens) {
            uint32_t u;
            memcpy(&u, &f, 4);
            put(b, u);
        }
    }
    set(b, 36, checksum(b.data(), b.size()));
    return b;
}
} // namespace
using namespace std;
Stats encode(ostream& out, const Options& o, unsigned count,
             const function<Drawing(unsigned)>& source) {
    validate(o);
    check(count && count <= 1000000, "Drawing count out of range");
    Grid grid(o);
    Stats stats;
    Compressor z;
    vector<Entry> toc(count);
    stats.encoded = stats.intra = header + row * count;
    Bytes blank(stats.encoded);
    out.write((const char*)blank.data(), blank.size());
    Pose anchor;
    unsigned key = 0;
    lattice::Planner planner;
    auto emit = [&](unsigned i, unsigned anchorIndex, const Bytes& packet) {
        auto& e = toc[i];
        // Higher levels may shrink one packet and expand another. Sweep
        // after planning so the extra work is only paid on selected data.
        Bytes smaller;
        if (o.tight) {
            Bytes raw(ZSTD_getFrameContentSize(packet.data(), packet.size()));
            check(ZSTD_decompress(raw.data(), raw.size(), packet.data(), packet.size()) ==
                      raw.size(),
                  "Cannot re-open selected packet");
            for (int level : {19, 22}) {
                if (level == o.level || level > ZSTD_maxCLevel())
                    continue;
                auto test = z.pack(raw, level);
                if (test.size() < (smaller.empty() ? packet.size() : smaller.size()))
                    smaller = std::move(test);
            }
        }
        const auto& best = smaller.empty() ? packet : smaller;
        e.offset = stats.encoded;
        e.key = anchorIndex;
        stats.keys += i == anchorIndex;
        e.raw = ZSTD_getFrameContentSize(best.data(), best.size());
        e.bytes = best.size();
        e.packet_crc = checksum(best.data(), best.size());
        stats.encoded += e.bytes;
        stats.records += e.count;
        stats.uncompressed += e.count * o.stride;
        check(bool(out.write((const char*)best.data(), e.bytes)), "Packet write failed");
    };
    for (unsigned i = 0; i < count; i++) {
        auto a = source(i);
        auto& e = toc[i];
        static_cast<Timing&>(e) = a;
        timing(e, i ? &toc[i - 1] : nullptr);
        check(!a.records.empty() && a.records.size() % o.stride == 0 &&
                  a.records.size() / o.stride <= limit,
              "Record count out of range");
        e.count = a.records.size() / o.stride;
        e.crc = checksum(a.records.data(), a.records.size());
        Pose current;
        Bytes patches;
        current.spatial = e.spatial =
            o.stride == 16 && registerPose(a.records, grid, current.sites, patches);
        lattice::Layout layout(grid, current.sites);
        e.lattice = e.spatial && o.lattice && layout.prepare(current.sites);
        if (e.spatial)
            stats.spatial++;
        bool scheduled = o.plan && e.lattice;
        if (!scheduled || a.cut || planner.full())
            planner.flush(emit);
        bool trial = i && !a.cut && i - key < o.group && anchor.spatial == e.spatial &&
                     toc[key].lattice == e.lattice;
        Candidate v;
        if (e.lattice) {
            v.key = lattice::packet(layout, layout.raw, {}, patches, z, o.level);
            if (scheduled) {
                stats.intra += v.key.size();
                planner.append(o, z, i, std::move(v.key), std::move(current.sites), layout,
                               patches);
                key = i; // End the legacy prediction group on entry to planned data.
                continue;
            }
            if (trial)
                v.delta = lattice::delta(o, layout, current.sites, anchor.sites, patches, z);
        } else if (e.spatial) {
            const Frame empty;
            v = spatial(o.motion, grid, current.sites, trial ? anchor.sites : empty, patches, z,
                        o.level);
        } else {
            current.sites.clear();
            v.key = ordered(a.records, {}, o.stride, z, o.level);
            if (trial)
                v.delta = ordered(a.records, anchor.bytes, o.stride, z, o.level);
        }
        bool use = trial && !v.delta.empty() && v.delta.size() + 16 < v.key.size();
        if (!use) {
            key = i;
            if (!e.spatial)
                current.bytes = std::move(a.records);
            anchor = std::move(current);
        }
        auto& best = use ? v.delta : v.key;
        stats.intra += v.key.size();
        emit(i, key, best);
    }
    planner.flush(emit);
    auto index = directory(o, toc);
    out.seekp(0);
    out.write((const char*)index.data(), index.size());
    out.seekp(stats.encoded);
    out.flush();
    check(out.good(), "Directory write failed");
    return stats;
}
struct Decoder::State {
    ifstream file;
    unsigned version = 0;
    Options o;
    vector<Entry> toc;
    Bytes packet, raw;
    Pose anchor, working;
    unique_ptr<lattice::Lookup> reference;
    lattice::Workspace scratch;
    unsigned keyCount = 0, deltaCount = 0, packetPeak = 0, rawPeak = 0;
    unique_ptr<lattice::forest::Map> tree;
    unsigned cached = UINT32_MAX;
    unique_ptr<ZSTD_DCtx, decltype(&ZSTD_freeDCtx)> ctx{ZSTD_createDCtx(), ZSTD_freeDCtx};
    State(const string& path) : file(path, ios::binary | ios::ate) {
        check(bool(ctx) && file.good(), "Cannot open stream");
        auto length = file.tellg();
        file.seekg(0);
        Bytes b(header);
        check(file.read((char*)b.data(), header) && !memcmp(b.data(), "WSP", 3) &&
                  (b[3] >= '2' && b[3] <= '6'),
              "Invalid WSP header");
        version = b[3] - '0';
        o.lattice = version >= 3;
        auto get = [&](size_t i) { return word(b.data() + i); };
        unsigned n = get(4);
        check(n && n <= 1000000 && length >= streamoff(header + row * n) && !get(32),
              "Invalid directory size");
        o.stride = get(8);
        o.fps_num = get(12);
        o.fps_den = get(16);
        o.width = get(20);
        o.height = get(24);
        o.group = get(28);
        validate(o);
        b.resize(header + row * n);
        auto crc = get(36);
        set(b, 36, 0);
        check(file.read((char*)b.data() + header, row * n) && checksum(b.data(), b.size()) == crc,
              "Invalid directory checksum");
        uint64_t end = b.size();
        toc.resize(n);
        for (unsigned i = 0; i < n; ++i) {
            size_t j = header + row * i;
            auto& e = toc[i];
            e.frame = get(j);
            e.hold = get(j + 4);
            e.count = get(j + 8);
            e.key = get(j + 12);
            e.offset = get(j + 16) | (uint64_t(get(j + 20)) << 32);
            e.bytes = get(j + 24);
            e.raw = get(j + 28);
            e.crc = get(j + 32);
            e.packet_crc = get(j + 36);
            e.spatial = get(j + 40) != 0;
            e.lattice = get(j + 40) == 2;
            e.coding = get(j + 44);
            check(get(j + 40) <= (o.lattice ? 2u : 1u) &&
                      (!e.coding ||
                       (version >= 4 && e.lattice && (e.coding & 1) &&
                        (e.key != i || !(e.coding & 10)) &&
                        (e.coding <= 3 || (version >= 5 && e.coding < (version == 6 ? 64u : 32u) &&
                                           (e.coding & 4))))),
                  "Unknown transform");
            memcpy(e.lens.data(), b.data() + j + 48, 16);
            timing(e, i ? &toc[i - 1] : nullptr);
            check(e.count && e.count <= limit && e.offset == end && e.bytes, "Packet bounds");
            if (e.coding) {
                unsigned minimum =
                    e.coding & 16 ? lattice::context::expanded : lattice::context::minimum;
                unsigned prefix = 28 + minimum;
                unsigned size = prefix + ((e.coding & 4) ? 8 + 2 * e.count : 5 * e.count);
                unsigned span = e.coding & 2 ? 16 : 32;
                unsigned field =
                    e.key == i ? 0
                               : 3 * ((o.width + span - 1) / span) * ((o.height + span - 1) / span);
                check(Grid(o).grid * 5 <= 1u << 24 && e.raw >= size + field &&
                          e.raw <= prefix + ((e.coding & 4) ? 4 : 0) + 5 * 256 * 4 + 23 * e.count +
                                       field,
                      "Context size");
            } else if (e.lattice) {
                unsigned size = 28 + 10 * e.count;
                check(Grid(o).grid * 5 <= 1u << 24 && e.raw >= size &&
                          e.raw <= size + 5 * 256 * 4 + lattice::paint::headerBytes + 8 * e.count +
                                       3 * ((o.width + 31) / 32) * ((o.height + 31) / 32),
                      "Lattice size");
            } else if (e.spatial) {
                check(o.stride == 16 && Grid(o).grid * 5 <= 1u << 24 && e.raw >= 4 + 16 * e.count &&
                          e.raw <=
                              4 + 18 * e.count + 2 * ((o.width + 31) / 32) * ((o.height + 31) / 32),
                      "Spatial size");
            } else
                check(e.raw == 8 + o.stride * e.count ||
                          (o.stride == 32 && e.raw == 12 + 32 * e.count),
                      "Ordered size");
            check(e.bytes <= ZSTD_compressBound(e.raw), "Packet too large");
            if (e.lattice) {
                auto& maxCount = e.key == i ? keyCount : deltaCount;
                maxCount = max(maxCount, e.count);
                packetPeak = max(packetPeak, e.bytes);
                rawPeak = max(rawPeak, e.raw);
            }
            check(e.key == i ||
                      (i && e.key == toc[i - 1].key && i - e.key < o.group &&
                       toc[e.key].spatial == e.spatial && toc[e.key].lattice == e.lattice),
                  "Illegal dependency");
            end += e.bytes;
        }
        check(streamoff(end) == length, "Incorrect file length");
    }
    void inflate(unsigned i) {
        auto& e = toc.at(i);
        if (e.lattice) {
            packet.reserve(packetPeak);
            raw.reserve(rawPeak);
            scratch.residual.reserve(13 * max(keyCount, deltaCount));
        }
        packet.resize(e.bytes);
        file.clear();
        file.seekg(e.offset);
        check(file.read((char*)packet.data(), packet.size()) &&
                  checksum(packet.data(), packet.size()) == e.packet_crc,
              "Corrupt packet");
        check(ZSTD_getFrameContentSize(packet.data(), packet.size()) == e.raw &&
                  ZSTD_findFrameCompressedSize(packet.data(), packet.size()) == e.bytes,
              "Zstd frame size");
        raw.resize(e.raw);
        check(ZSTD_decompressDCtx(ctx.get(), raw.data(), raw.size(), packet.data(),
                                  packet.size()) == e.raw,
              "Invalid Zstd packet");
        if (e.key == i) {
            if (!e.lattice)
                reference.reset();
            if (tree)
                scratch.keyNodes = std::move(tree->tree);
            tree.reset();
        }
    }
    void read(unsigned i, Pose& target, const Pose& base) {
        auto& e = toc.at(i);
        // The directory is validated before any of these allocations.
        // Avoid geometric growth when successive drawings get slightly larger.
        if (e.lattice) {
            const unsigned capacity = e.key == i ? keyCount : deltaCount;
            target.sites.reserve(capacity);
            target.bytes.reserve(capacity * 16);
        }
        inflate(i);
#ifdef WINDSPLAT_INSPECT
        target.unsorted_guide.clear();
        target.guide.clear();
#endif
        if (e.lattice)
            lattice::unpack(raw, e.count, Grid(o), reference, e.key == i, target, e.coding, tree,
                            scratch);
        else if (e.spatial)
            undoSpatial(raw, e.count, Grid(o), base.sites, target);
        else
            undoOrdered(raw, base.bytes, target.bytes, o.stride);
        check(checksum(target.bytes.data(), target.bytes.size()) == e.crc,
              "Decoded checksum mismatch");
    }
};
#ifdef WINDSPLAT_COMPUTE
#include "compute.inc"
#endif
TrackStats track(ostream& out, const string& input, const TrackOptions& opt) {
    Decoder d(input);
    check(d.version() == 3 && opt.level >= 1 && opt.level <= 19,
          "Tracking requires WSP3 and level 1..19");
    auto toc = d.index();
    auto cuts = opt.cuts;
    sort(cuts.begin(), cuts.end());
    for (auto tick : cuts) {
        auto i = d.find(tick);
        check(toc[i].frame == tick && toc[i].key == i, "Cut must start a key drawing");
    }
    Grid grid(d.options());
    TrackStats stats;
    Compressor z;
    auto& stream = *d.state;
    lattice::Tracking tracking;
    Frame previous;
    stats.input = stats.control = stats.unlinked = stats.pairwise = stats.output =
        header + row * toc.size();
    Bytes blank(stats.output);
    check(bool(out.write((const char*)blank.data(), blank.size())), "Cannot reserve directory");
    for (unsigned i = 0; i < toc.size(); ++i) {
        auto& e = toc[i];
        d.decode(i);
        const auto& raw = stream.raw;
        stats.input += e.bytes;
        Bytes best = stream.packet;
        uint64_t control = best.size(), unlinked = control, pairwise = control;
        bool key = e.key == i;
        if (!e.lattice) {
            tracking.reset();
            previous.clear();
        } else {
            auto& f = key ? stream.anchor.sites : stream.working.sites;
            auto split = word(raw.data());
            unsigned at = 8;
            for (int k = 0; k < 5; ++k)
                at += 4 + 4 * word(raw.data() + at);
            lattice::Field field(grid);
            if (!key) {
                memcpy(field.data.data(), raw.data() + at, field.data.size());
                at += field.data.size();
            }
            unsigned end = at + 10 * e.count;
            auto encoded = word(raw.data() + 4);
            end += encoded ? encoded : 3 * e.count;
            check(end <= raw.size(), "Bad patch offset");
            Bytes patches(raw.begin() + end, raw.end());
            // The original shape ranks are reconstructed canonically even
            // for repeated addresses. Keep the original permutation exactly.
            lattice::Layout l(grid, f);
            check(l.prepare(f) && l.split == split, "Inconsistent lattice");
            auto discover = [&](const lattice::Lookup& past) {
                lattice::Search search(f, past, l);
                lattice::Votes votes(past.f);
                for (unsigned t = 0; t < search.field.count; ++t) {
                    auto v = search.bins[t].size() >= 4 ? search.motion(t, votes) : lattice::Vec{};
                    search.field.putVector(t, v, 0);
                }
                return std::move(search.field);
            };
            lattice::Field coarse(grid);
            if (previous.empty() || binary_search(cuts.begin(), cuts.end(), e.frame)) {
                tracking.first(f, i);
                stats.longest = max(1u, stats.longest);
            } else {
                lattice::Lookup past(grid, previous);
                for (unsigned j = 0; j < previous.size(); ++j)
                    past.add(j);
                coarse = discover(past);
                auto& prior = !key && e.key == i - 1 ? field : coarse;
                tracking.advance(f, i, past, prior, coarse, stats, toc[i - 1].hold,
                                 i > 1 ? toc[i - 2].hold : 1);
            }
            if (key)
                tracking.markKey();
            if (opt.observe) {
                vector<TrackPoint> observation(f.size());
                for (unsigned j = 0; j < f.size(); j++) {
                    const auto& t = tracking.tracks[j];
                    observation[j] = {t.id, t.life, f[j].p.x, f[j].p.y};
                }
                opt.observe(e.frame, observation);
            }
            auto tryField = [&](const lattice::Field& test, unsigned coding) {
                Bytes data;
                if (!key)
                    data = lattice::residuals(f, l, *stream.reference, test);
                static const Bytes empty;
                auto packet = lattice::recode(l, key ? l.raw : data, key ? empty : test.data,
                                              patches, z, opt);
                if (packet.size() < best.size()) {
                    best = std::move(packet);
                    e.coding = coding;
                }
            };
            tryField(field, 1);
            pairwise = unlinked = control = best.size();
            if (!key) {
                // Ablations include the same 32- and 16-pixel candidates.
                // Keep each intermediate winner. Long tracks must beat the
                // direct pairwise match, including actual field bytes.
                lattice::Tracking pair;
                pair.first(stream.anchor.sites, e.key);
                pair.markKey();
                TrackStats ignored;
                // Same search and acceptance criteria, with a fresh ID
                // population at the anchor. This controls for wider search.
                if (e.key != i - 1)
                    coarse = discover(*stream.reference);
                pair.advance(f, i, *stream.reference, field, coarse, ignored, 1, 1);
                array<Bytes, 2> fallback, single;
                for (auto stage : {0, 1, 2}) {
                    auto source = stage == 0 ? nullptr : stage == 1 ? &pair : &tracking;
                    for (unsigned j = 0; j < 2; j++) {
                        auto test =
                            lattice::guided(source, l, f, *stream.reference, field, j ? 16 : 32);
                        if (test.data != field.data && test.data != fallback[j] &&
                            test.data != single[j])
                            tryField(test, j ? 3 : 1);
                        if (stage == 0)
                            fallback[j] = std::move(test.data);
                        if (stage == 1)
                            single[j] = std::move(test.data);
                    }
                    if (stage == 0)
                        unlinked = best.size();
                    if (stage == 1)
                        pairwise = best.size();
                }
                if (best.size() < pairwise)
                    stats.uses++;
            }
            stats.fine += e.coding == 3;
            stats.compact += e.coding > 0;
            previous = f;
        }
        stats.control += control;
        stats.unlinked += unlinked;
        stats.pairwise += pairwise;
        e.offset = stats.output;
        e.bytes = best.size();
        e.raw = ZSTD_getFrameContentSize(best.data(), best.size());
        e.packet_crc = checksum(best.data(), best.size());
        stats.output += e.bytes;
        check(bool(out.write((const char*)best.data(), best.size())), "Cannot write packet");
    }
    auto index = directory(d.options(), toc, true);
    out.seekp(0);
    out.write((const char*)index.data(), index.size());
    out.seekp(stats.output);
    out.flush();
    check(out.good(), "Cannot write directory");
    return stats;
}
TreeStats tree(ostream& out, const string& path, const TreeOptions& opt) {
    Decoder d(path);
    check(d.version() == 4 && opt.level >= 1 && opt.level <= 19,
          "Tree optimization requires WSP4 and level 1..19");
    auto toc = d.index();
    auto& src = *d.state;
    TreeStats stats;
    stats.input = stats.spatial = stats.temporal = stats.output = header + toc.size() * row;
    Bytes blank(stats.output);
    check(bool(out.write((const char*)blank.data(), blank.size())), "Cannot reserve index");
    Grid grid(d.options());
    Compressor z;
    unique_ptr<lattice::forest::Map> anchor;
    for (unsigned i = 0; i < toc.size(); ++i) {
        auto& e = toc[i];
        d.decode(i);
        const auto& raw = src.raw;
        auto key = e.key == i;
        if (key)
            anchor.reset();
        Bytes best = src.packet;
        unsigned original = e.coding;
        size_t spatial = best.size(), temporal = best.size();
        if (e.lattice) {
            const auto& f = key ? src.anchor.sites : src.working.sites;
            unsigned split = word(raw.data()), n = e.count;
            if (key) {
                auto tree = make_unique<lattice::forest::Map>(grid);
                if (tree->build(f, split)) {
                    tree->mark(f, split);
                    anchor = std::move(tree);
                }
            }
            if (original & 1) {
                size_t at = 8;
                for (int j = 0; j < 5; j++)
                    at += 4 + 4 * word(raw.data() + at);
                lattice::Field field(grid, original & 2 ? 16 : 32);
                if (!key) {
                    memcpy(field.data.data(), raw.data() + at, field.data.size());
                    at += field.data.size();
                }
                lattice::forest::Walker current(grid, field, nullptr, &f, nullptr, n, split);
                auto self = current.encode();
                if (!self.empty()) {
                    ++stats.tested;
                    stats.duplicates += current.tally.duplicates;
                    Bytes guided;
                    if (!key && anchor) {
                        lattice::forest::Walker other(grid, field, anchor.get(), &f, nullptr, n,
                                                      split);
                        guided = other.encode();
                        stats.splits += other.tally.splits;
                        stats.merges += other.tally.merges;
                    }
                    size_t color = at + 5 * n;
                    const auto c = word(raw.data() + 4);
                    auto attempt = [&](const Bytes& addresses, unsigned mode, const Bytes* detail) {
                        if (addresses.empty() || addresses.size() > 3 * n)
                            return;
                        Bytes b;
                        b.reserve(raw.size());
                        b.insert(b.end(), raw.begin(), raw.begin() + at);
                        put(b, addresses.size());
                        b.insert(b.end(), addresses.begin(), addresses.end());
                        b.insert(b.end(), raw.begin() + at + 3 * n, raw.begin() + color);
                        if (detail) {
                            set(b, 4, detail->size());
                            b.insert(b.end(), detail->begin(), detail->end());
                            b.insert(b.end(), raw.begin() + color + c, raw.end());
                        } else
                            b.insert(b.end(), raw.begin() + color, raw.end());
                        auto compete = [&](int level) {
                            auto packed = z.pack(b, level);
                            if (packed.size() < best.size()) {
                                best = std::move(packed);
                                e.coding = original | 4 | mode;
                            }
                        };
                        compete(opt.level);
                        if (opt.tight)
                            for (int level : {19, 22})
                                if (level != opt.level && level <= ZSTD_maxCLevel())
                                    compete(level);
                    };
                    attempt(self, 0, nullptr);
                    spatial = best.size();
                    attempt(guided, 8, nullptr);
                    temporal = best.size();
                    Bytes residual(lattice::planes * n);
                    unsigned zlane = 0;
                    for (auto k : lattice::context::rawLanes) {
                        memcpy(residual.data() + k * n, raw.data() + at + zlane * n, n);
                        zlane++;
                    }
                    lattice::context::decode(raw.data() + color, c, residual.data(), n, split);
                    auto detail = lattice::context::encode<true>(residual, n, split);
                    attempt(self, 16, &detail);
                    attempt(guided, 24, &detail);
                }
            }
        }
        stats.input += e.bytes;
        stats.spatial += spatial;
        stats.temporal += temporal;
        stats.trees += bool(e.coding & 4);
        stats.referenced += bool(e.coding & 8);
        stats.detail += bool(e.coding & 16);
        e.offset = stats.output;
        e.bytes = best.size();
        e.raw = ZSTD_getFrameContentSize(best.data(), best.size());
        e.packet_crc = checksum(best.data(), best.size());
        stats.output += e.bytes;
        check(bool(out.write((const char*)best.data(), best.size())), "Cannot write packet");
    }
    auto index = directory(d.options(), toc, true, true);
    out.seekp(0);
    out.write((const char*)index.data(), index.size());
    out.seekp(stats.output);
    out.flush();
    check(out.good(), "Cannot write tree directory");
    return stats;
}
#include "fast.inc"
Decoder::Decoder(const string& path) : state(make_unique<State>(path)) {}
Decoder::~Decoder() = default;
unsigned Decoder::version() const { return state->version; }
const Options& Decoder::options() const { return state->o; }
const vector<Entry>& Decoder::index() const { return state->toc; }
unsigned Decoder::find(uint32_t tick) const {
    auto& entries = index();
    check(tick >= entries.front().frame && tick < entries.back().frame + entries.back().hold,
          "Outside timeline");
    return upper_bound(entries.begin(), entries.end(), tick,
                       [](auto t, auto& e) { return t < e.frame; }) -
           entries.begin() - 1;
}
#ifdef WINDSPLAT_INSPECT
const Bytes& Decoder::inspect(unsigned i) {
    decode(i);
    const auto& e = index().at(i);
    return e.key == i ? state->anchor.guide : state->working.guide;
}
#endif
const Bytes& Decoder::decode(unsigned i) {
    auto& s = *state;
    auto key = index().at(i).key;
    if (s.cached != key) {
        s.cached = UINT32_MAX;
        s.read(key, s.anchor, {});
        s.cached = key;
    }
    if (i == key)
        return s.anchor.bytes;
    s.read(i, s.working, s.anchor);
    return s.working.bytes;
}
} // namespace windsplat
