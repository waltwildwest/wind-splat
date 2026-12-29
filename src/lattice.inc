// SPDX-License-Identifier: MIT
// Registered capture profiles use two independent layers: quadtree leaves,
// followed by per-pixel refinement samples. Never let an edge sample replace
// a leaf in the predictor. The original addresses and blend order survive.
namespace lattice {
#if defined(__clang__) || defined(__GNUC__)
#define WSP_HOT inline __attribute__((always_inline))
#else
#define WSP_HOT inline
#endif

constexpr unsigned planes = 13;
constexpr unsigned side = 32;
unsigned kind(const Site& s, const Grid& g) { return s.id >= 4 * g.grid ? 4 : s.id & 3; }
unsigned area(unsigned type) { return 1u << (type * 2); }
unsigned shift(unsigned type) { return type == 0 ? 0 : 3u << (2 * type - 2); }

uint32_t shape(const Site& s) {
    auto& p = s.p;
    return s.group | (unsigned(p.major) << 8) | (unsigned(p.minor) << 16) |
           (unsigned(p.thickness) << 24);
}
// Shape dictionaries are rebuilt per drawing and scale. Slot zero is the
// most common tuple at that scale. Rare, arbitrary inputs use the old path.
struct ShapeBook {
    vector<uint32_t> table[5];
    unordered_map<uint32_t, unsigned> rank[5];
    bool build(const Frame& f, const Grid& grid) {
        for (auto& s : f) {
            auto& h = rank[kind(s, grid)];
            h[shape(s)]++;
            if (h.size() > 256)
                return false;
        }
        for (unsigned k = 0; k < 5; ++k) {
            auto& a = table[k];
            auto& m = rank[k];
            for (auto& x : m)
                a.push_back(x.first);
            sort(a.begin(), a.end(), [&](unsigned l, unsigned r) {
                return m.at(l) != m.at(r) ? m.at(l) > m.at(r) : l < r;
            });
            for (unsigned i = 0; i < a.size(); i++)
                m[a[i]] = i;
        }
        return true;
    }
};
// 8x8 tiles are allocated only where the actor exists. Indices into the
// sorted cloud are stored plus one. No full-frame map on an empty canvas.
struct Pixel {
    unsigned leaf = 0, ink = 0;
};
struct Lookup {
    Grid g;
    const Frame& f;
    vector<unsigned> tiles;
    vector<Pixel> raster;
    Lookup(const Grid& grid, const Frame& frame) : g(grid), f(frame) { reset(); }
    void reset() {
        tiles.assign(g.grid / 64, 0);
        unsigned count = 0;
        for (auto& s : f) {
            auto& t = tiles[(s.p.y / 128) * (g.width / 8) + (s.p.x / 128)];
            if (!t)
                t = 1 + (count++) * 64;
        }
        auto need = count * 64 + 1;
        if (need > raster.capacity())
            raster.reserve(min(g.grid + 1, need + need / 3));
        raster.assign(need, Pixel{});
    }
    unsigned offset(int x, int y) const {
        unsigned t = tiles[(y >> 3) * (g.width >> 3) + (x >> 3)];
        return t ? t + ((y & 7) << 3) + (x & 7) : 0;
    }
    WSP_HOT void add(unsigned i) {
        const auto& s = f[i];
        unsigned k = kind(s, g), x = s.p.x / 16, y = s.p.y / 16;
        if (k == 4) {
            raster[offset(x, y)].ink = i + 1;
            return;
        }
        unsigned len = 1u << k;
        unsigned at = offset(x & ~(len - 1), y & ~(len - 1));
        if (len == 1) {
            raster[at].leaf = i + 1;
            return;
        }
        if (len == 2) {
            raster[at].leaf = raster[at + 1].leaf = raster[at + 8].leaf = raster[at + 9].leaf =
                i + 1;
            return;
        }
        for (unsigned y0 = 0; y0 < len; ++y0)
            for (unsigned x0 = 0; x0 < len; ++x0)
                raster[at + y0 * 8 + x0].leaf = i + 1;
    }
    WSP_HOT const Site* find(int x, int y, bool ink) const {
        if (unsigned(x) >= g.width || unsigned(y) >= g.height)
            return nullptr;
        auto& a = raster[offset(x, y)];
        unsigned i = ink ? a.ink : a.leaf;
        return i ? &f[i - 1] : nullptr;
    }
};
struct Prediction {
    uint16_t z;
    uint8_t dx, dy, angle, r, g, b;
};
// Predict refinement depth by projecting its underlying ellipse back to
// the small sample, wherever that is closer than the previous scanline tap.
WSP_HOT Prediction local(const Point& p, const Point& last, const Site* parent) {
    const Point* src = &last;
    if (parent) {
        auto dist = [&](const Point& q) { return abs(p.x - q.x) + abs(p.y - q.y); };
        if (dist(parent->p) <= dist(last))
            src = &parent->p;
    }
    return {plane(p, *src), src->dx, src->dy, 0, last.r, last.g, last.b};
}
unsigned distance8(int d) {
    unsigned x = d & 255;
    return min(x, 256 - x);
}
uint8_t halfway(uint8_t a, uint8_t b) {
    int d = ((b - a + 128) & 255) - 128;
    return a + d / 2;
}
template <int Layer = -1>
WSP_HOT Prediction spatialTap(const Site& s, const Point& last, Lookup& lookup, unsigned i) {
    auto& p = s.p;
    int x = p.x / 16, y = p.y / 16;
    auto k = kind(s, lookup.g);
    bool ink = Layer < 0 ? k == 4 : Layer == 1;
    int stride = ink ? 1 : 1 << k;
    auto parent = ink ? lookup.find(x, y, false) : nullptr;
    auto pred = local(p, last, parent);
    auto left = lookup.find(x - stride, y, ink), top = lookup.find(x, y - stride, ink);
    if (left && top) {
        pred.r = halfway(left->p.r, top->p.r);
        pred.b = halfway(left->p.b, top->p.b);
        pred.g = (int(left->p.g) + top->p.g) / 2;
    } else if (left || top) {
        const Point& q = left ? left->p : top->p;
        pred.r = q.r;
        pred.b = q.b;
        pred.g = q.g;
    }
    if (parent) {
        auto nudge = [](int a, int b) { return a + (((b - a + 128) & 255) - 128) / 3; };
        pred.r = nudge(pred.r, parent->p.r);
        pred.g += (int(parent->p.g) - pred.g) / 3;
        pred.b = nudge(pred.b, parent->p.b);
    }
    if (!ink) {
        auto q = left ? left : top;
        if (q)
            pred.angle = q->p.angle;
        if (left && top && distance8(left->p.angle - top->p.angle) < 50)
            pred.angle = halfway(left->p.angle, top->p.angle);
    }
    if (ink)
        lookup.raster[lookup.offset(x, y)].ink = i + 1;
    else
        lookup.add(i);
    return pred;
}
struct Layout {
    const Grid& grid;
    unsigned n, split;
    ShapeBook book;
    Bytes raw;
    vector<Prediction> guesses;
    Layout(const Grid& g, const Frame& f) : grid(g), n(f.size()), split(n) {}
    bool prepare(const Frame& f) {
        if (!book.build(f, grid))
            return false;
        raw.resize(planes * n);
        guesses.resize(n);
        unsigned next = 0;
        Lookup lookup(grid, f);
        Point last{};
        for (unsigned i = 0; i < n; ++i) {
            auto& s = f[i];
            auto& p = s.p;
            auto k = kind(s, grid);
            auto a = raw.data() + i;
            unsigned code = 0;
            if (k != 4) {
                auto start = (s.id >> 2) - shift(k);
                if ((start & (area(k) - 1)) || start >= grid.grid)
                    return false;
                code = (start - next) * 4 + k;
                next = start + area(k);

            } else {
                if (split == n) {
                    split = i;
                    next = 0;
                }
                unsigned pix = s.id - 4 * grid.grid;

                code = pix - next;
                next = pix + 1;
            }
            a[0] = code;
            a[n] = code >> 8;
            a[2 * n] = code >> 16;
            a[3 * n] = book.rank[k].at(shape(s));
            a[4 * n] = p.a;
            auto pred = spatialTap(s, last, lookup, i);
            guesses[i] = pred;
            unsigned z = zig(p.z - pred.z);
            a[5 * n] = z;
            a[6 * n] = z >> 8;
            a[7 * n] = p.dx - pred.dx;
            a[8 * n] = p.dy - pred.dy;
            a[9 * n] = p.angle - pred.angle;
            a[10 * n] = p.r - pred.r;
            a[11 * n] = p.g - pred.g;
            a[12 * n] = p.b - pred.b;
            last = p;
        }
        return true;
    }
};

// Match the visible layer of each splat to the anchor's actual footprint.
// Displacements live in integer capture pixels. No resampling is applied
// to output records. Tile masks independently gate paint, contours and slopes.
struct Vec {
    int x = 0, y = 0;
};
WSP_HOT const Site* match(const Lookup& lookup, const Site& s, Vec v) {
    int x = s.p.x / 16 + v.x, y = s.p.y / 16 + v.y;
    bool ink = kind(s, lookup.g) == 4;
    if (ink)
        if (auto p = lookup.find(x, y, true))
            return p;
    return lookup.find(x, y, false);
}
struct Field {
    unsigned span, cols, count;
    Bytes data;
    explicit Field(const Grid& grid, unsigned tileSide = side)
        : span(tileSide), cols((grid.width + span - 1) / span),
          count(cols * ((grid.height + span - 1) / span)), data(3 * count) {}
    unsigned tile(const Point& p) const {
        unsigned shift = span == 16 ? 8 : 9;
        return (p.y >> shift) * cols + (p.x >> shift);
    }
    Vec get(unsigned t) const { return {int(data[t]) - 128, int(data[t + count]) - 128}; }
    void putVector(unsigned t, Vec v, unsigned mask) {
        data[t] = 128 + v.x;
        data[t + count] = 128 + v.y;
        data[t + count * 2] = mask;
    }
};
constexpr unsigned contour = 4, surface = 8;
// Vote for displacement from rare paint/angle signatures. Cap common
// signatures, so flat regions do not explode the search or drown out edges.
struct Votes {
    struct Bucket {
        unsigned size = 0;
        unsigned id[6] = {};
    };
    vector<Bucket> bins;
    static unsigned signature(const Point& p) {
        return (p.g >> 3) | ((p.r >> 4) << 5) | ((p.b >> 4) << 9) | ((p.angle >> 5) << 13);
    }
    explicit Votes(const Frame& anchor) : bins(65536) {
        for (unsigned i = 0; i < anchor.size(); i++) {
            auto& b = bins[signature(anchor[i].p)];
            if (b.size < 6)
                b.id[b.size] = i;
            b.size++;
        }
    }
    vector<unsigned> counts = vector<unsigned>(65536);
    template <class F>
    void propose(const Frame& anchor, const Frame& current, const vector<unsigned>& ids, F test) {
        vector<unsigned> active;
        for (unsigned i : ids) {
            auto& p = current[i].p;
            auto& a = bins[signature(p)];
            if (a.size > 6)
                continue;
            for (unsigned j = 0; j < a.size; ++j) {
                auto& q = anchor[a.id[j]].p;
                int dx = q.x / 16 - p.x / 16, dy = q.y / 16 - p.y / 16;
                if (abs(dx) > 127 || abs(dy) > 127 || (!dx && !dy))
                    continue;
                unsigned code = (128 + dx) + (128 + dy) * 256;
                if (!counts[code]++)
                    active.push_back(code);
            }
        }
        unsigned n = min<size_t>(6, active.size());
        partial_sort(active.begin(), active.begin() + n, active.end(), [&](unsigned a, unsigned b) {
            return counts[a] != counts[b] ? counts[a] > counts[b] : a < b;
        });
        for (unsigned i = 0; i < n; i++) {
            int c = active[i];
            test(c % 256 - 128, c / 256 - 128);
        }
        for (auto c : active)
            counts[c] = 0;
    }
};
struct Search {
    const Frame& f;
    const Lookup& ref;
    const Layout& l;
    Field field;
    vector<vector<unsigned>> bins;
    Search(const Frame& current, const Lookup& past, const Layout& layout, unsigned span = side)
        : f(current), ref(past), l(layout), field(l.grid, span), bins(field.count) {
        for (unsigned i = 0; i < f.size(); ++i)
            bins[field.tile(f[i].p)].push_back(i);
    }
    Vec motion(unsigned t, Votes& votes) {
        unsigned best = UINT32_MAX;
        Vec v;
        auto& points = bins[t];
        auto test = [&](int dx, int dy) {
            if (abs(dx) > 127 || abs(dy) > 127)
                return;
            unsigned score = (abs(dx) + abs(dy)) / 4;
            for (unsigned j = 0; j < points.size(); j += (points.size() + 31) / 32) {
                auto& s = f[points[j]];
                auto& p = s.p;
                auto q = match(ref, s, {dx, dy});
                if (!q)
                    score += 120;
                else {
                    auto& r = q->p;
                    unsigned error =
                        abs(p.g - r.g) * 2 + distance8(p.r - r.r) + distance8(p.b - r.b);
                    if (kind(s, l.grid) != kind(*q, l.grid))
                        error += 16;
                    else
                        error += min(40u, distance8(p.angle - r.angle) / 2) +
                                 min(16, abs(p.major - r.major) * 3);
                    score += min(120u, error);
                }
                if (score >= best)
                    return;
            }
            best = score;
            v = {dx, dy};
        };
        test(0, 0);
        auto seed = [&](unsigned i) {
            auto a = field.get(i);
            if (a.x || a.y)
                test(a.x, a.y);
        };
        if (t % field.cols)
            seed(t - 1);
        if (t >= field.cols)
            seed(t - field.cols);
        if (best == 0)
            return v;
        votes.propose(ref.f, f, points, test);
        for (int step = 64; step; step /= 2) {
            Vec c = v;
            for (int x = -step; x <= step; x += step)
                for (int y = -step; y <= step; y += step)
                    if (x || y)
                        test(c.x + x, c.y + y);
        }
        return v;
    }
    // Approximate costs in quarter-bits favor a narrow, zero-centered
    // residual. The final decision uses actual bytes including the field.
    static int cost(int delta) {
        static const auto table = []() {
            array<int, 256> a{};
            for (unsigned i = 0; i < 256; i++)
                a[i] = int(5 * log2(1. + distance8(i)) + .5);
            return a;
        }();
        return table[delta & 255];
    }
    pair<int, unsigned> gains(unsigned t, Vec v) {
        int direct = 0, blend = 0, angle = 0, normals = 0;
        for (auto i : bins[t]) {
            auto& s = f[i];
            auto& p = s.p;
            auto& pred = l.guesses[i];
            auto r = match(ref, s, v);
            if (!r)
                continue;
            auto& q = r->p;
            auto score = [&](uint8_t cr, uint8_t cg, uint8_t cb) {
                return cost(p.r - cr) + cost(p.g - cg) + cost(p.b - cb);
            };
            int intra = score(pred.r, pred.g, pred.b);
            direct += intra - score(q.r, q.g, q.b);
            blend +=
                intra - score(halfway(pred.r, q.r), (int(pred.g) + q.g) / 2, halfway(pred.b, q.b));
            if (kind(s, l.grid) != 4 && kind(*r, l.grid) == kind(s, l.grid))
                angle += cost(p.angle - pred.angle) - cost(p.angle - q.angle);
            normals +=
                cost(p.dx - pred.dx) + cost(p.dy - pred.dy) - cost(p.dx - q.dx) - cost(p.dy - q.dy);
        }
        int gain = 0;
        unsigned flags = 0;
        int n = bins[t].size();
        if (max(direct, blend) > 40 + n * 2) {
            gain += max(direct, blend) - n * 2;
            flags |= direct >= blend ? 1 : 2;
        }
        if (angle > 38 + n / 2) {
            gain += angle - n / 2;
            flags |= contour;
        }
        if (normals > 54 + n / 2) {
            gain += normals - n / 2;
            flags |= surface;
        }
        return {gain, flags};
    }
    void solve(bool search) {
        unique_ptr<Votes> votes;
        if (search)
            votes = make_unique<Votes>(ref.f);
        for (unsigned t = 0; t < bins.size(); ++t) {
            if (bins[t].size() < 8) {
                field.putVector(t, {}, 0);
                continue;
            }
            Vec v{};
            auto best = gains(t, v);
            if (search) {
                auto tryOffset = [&](Vec offset) {
                    if (abs(offset.x) > 127 || abs(offset.y) > 127 || (!offset.x && !offset.y))
                        return;
                    auto candidate = gains(t, offset);
                    candidate.first -= 64;
                    if (candidate.first > best.first) {
                        best = candidate;
                        v = offset;
                    }
                };
                auto center = motion(t, *votes);
                tryOffset(center);
                if (t % field.cols)
                    tryOffset(field.get(t - 1));
                if (t >= field.cols)
                    tryOffset(field.get(t - field.cols));
                for (int step : {2, 1}) {
                    Vec c = step == 2 ? center : v;
                    tryOffset({c.x - step, c.y});
                    tryOffset({c.x + step, c.y});
                    tryOffset({c.x, c.y - step});
                    tryOffset({c.x, c.y + step});
                }
            }
            field.putVector(t, v, best.second);
        }
    }
};
WSP_HOT Prediction compensate(const Grid& g, const Site& s, Prediction pred, const Lookup& past,
                              const Field& field) {
    auto t = field.tile(s.p);
    auto mask = field.data[t + 2 * field.count];
    if (!mask)
        return pred;
    auto r = match(past, s, field.get(t));
    if (!r)
        return pred;
    const Point& q = r->p;
    if (mask & 1) {
        pred.r = q.r;
        pred.g = q.g;
        pred.b = q.b;
    } else if (mask & 2) {
        pred.r = halfway(pred.r, q.r);
        pred.g = (int(pred.g) + q.g) / 2;
        pred.b = halfway(pred.b, q.b);
    }
    if ((mask & contour) && kind(s, g) != 4 && kind(s, g) == kind(*r, g))
        pred.angle = q.angle;
    if (mask & surface) {
        pred.dx = q.dx;
        pred.dy = q.dy;
    }
    return pred;
}
Bytes residuals(const Frame& f, const Layout& l, const Lookup& lookup, const Field& field) {
    auto result = l.raw;
    auto n = l.n;
    for (unsigned i = 0; i < n; ++i) {
        auto& p = f[i].p;
        auto pred = compensate(l.grid, f[i], l.guesses[i], lookup, field);
        auto a = result.data() + i;
        a[7 * n] = p.dx - pred.dx;
        a[8 * n] = p.dy - pred.dy;
        a[9 * n] = p.angle - pred.angle;
        a[10 * n] = p.r - pred.r;
        a[11 * n] = p.g - pred.g;
        a[12 * n] = p.b - pred.b;
    }
    return result;
}
// SPDX-License-Identifier: MIT
// Reversible entropy coding for the three high-entropy paint planes.
// Decode green first. The magnitudes of known residuals select the
// chroma contexts. Four states share a little-endian 16-bit refill stream.
namespace paint {
constexpr unsigned bits = 12, total = 1u << bits, lower = 65536, models = 9;
using Table = array<unsigned, 256>;
using Tables = array<Table, models>;
constexpr unsigned headerBytes = 2 * 256 * models + 4 * 4;
unsigned band(unsigned x) { return unsigned(x > 2) + unsigned(x > 8) + unsigned(x > 25); }
unsigned model(unsigned k, unsigned g, unsigned r) {
    if (k == 0)
        return 0;
    auto value = distance8(g);
    if (k == 1)
        return 1 + band(value);
    return 5 + band(max(value, distance8(r) * 2));
}
// Reserve one slot for each nonzero bin. Distribute the remaining slots
// by cumulative mass, exactly filling the range independent of roundoff.
void normalize(Table& table) {
    unsigned used = 0, n = 0;
    for (auto x : table) {
        used += x != 0;
        n += x;
    }
    if (!n) {
        table[0] = total;
        return;
    }
    unsigned end = 0;
    uint64_t cur = n / 2;
    for (auto& x : table)
        if (x) {
            cur += uint64_t(x) * (total - used);
            unsigned next = cur / n;
            x = 1 + next - end;
            end = next;
        }
}
void append16(Bytes& b, unsigned v) {
    b.push_back(v);
    b.push_back(v >> 8);
}
Bytes encode(const uint8_t* rgb, unsigned n) {
    auto green = rgb + n;
    Tables freq{}, base{};
    for (unsigned i = 0; i < n; ++i) {
        ++freq[0][green[i]];
        ++freq[model(1, green[i], 0)][rgb[i]];
        ++freq[model(2, green[i], rgb[i])][rgb[2 * n + i]];
    }
    Bytes result;
    result.reserve(3 * n);
    for (unsigned t = 0; t < models; t++) {
        normalize(freq[t]);
        unsigned sum = 0;
        for (unsigned j = 0; j < 256; j++) {
            append16(result, freq[t][j]);
            base[t][j] = sum;
            sum += freq[t][j];
        }
    }
    unsigned state[4] = {lower, lower, lower, lower};
    for (int k = 2; k >= 0; k--) {
        auto lane = rgb + (k == 0 ? n : k == 1 ? 0 : 2 * n);
        for (unsigned i = n; i-- > 0;) {
            unsigned context = model(k, green[i], rgb[i]);
            auto symbol = lane[i];
            auto width = freq[context][symbol];
            auto& x = state[i & 3];
            if ((x >> (32 - bits)) >= width) {
                append16(result, x);
                x >>= 16;
            }
            x = ((x / width) << bits) + x % width + base[context][symbol];
        }
    }
    for (auto x : state)
        put(result, x);
    return result;
}
void decode(const uint8_t* data, size_t bytes, uint8_t* rgb, unsigned n) {
    check(bytes >= headerBytes && bytes % 2 == 0, "Invalid paint size");
    vector<unsigned> tables(total * models);
    size_t at = 0;
    for (unsigned t = 0; t < models; ++t) {
        unsigned sum = 0;
        for (unsigned j = 0; j < 256; ++j) {
            unsigned width = data[at] + (data[at + 1] << 8);
            at += 2;
            check(sum + width <= total, "Bad paint table");
            for (unsigned off = 0; off < width; off++)
                tables[t * total + sum++] = ((width - 1) << 20) | (off << 8) | j;
        }
        check(sum == total, "Incomplete paint table");
    }
    unsigned state[4];
    bytes -= 16;
    for (unsigned j = 0; j < 4; j++) {
        state[j] = word(data + bytes + 4 * j);
        check(state[j] >= lower, "Bad paint state");
    }
    auto green = rgb + n;
    auto plane = [&](auto channel) {
        constexpr unsigned k = decltype(channel)::value;
        auto lane = rgb + (k == 0 ? n : k == 1 ? 0 : 2 * n);
        for (unsigned i = 0; i < n; i++) {
            auto context = k ? model(k, green[i], k == 2 ? rgb[i] : 0) : 0;
            auto& x = state[i & 3];
            unsigned entry = tables[context * total + (x & (total - 1))];
            lane[i] = entry;
            x = ((entry >> 20) + 1) * (x >> bits) + ((entry >> 8) & (total - 1));
            if (x < lower) {
                check(bytes >= at + 2, "Truncated paint data");
                bytes -= 2;
                x = (x << 16) + data[bytes] + (data[bytes + 1] << 8);
            }
        }
    };
    plane(integral_constant<unsigned, 0>{});
    plane(integral_constant<unsigned, 1>{});
    plane(integral_constant<unsigned, 2>{});
    for (auto x : state)
        check(x == lower, "Bad final paint state");
    check(at == bytes, "Trailing paint data");
}
} // namespace paint

#include "context.inc"
#include "forest.inc"
#include "tracking.inc"

Bytes packet(const Layout& l, const Bytes& residual, const Bytes& vectors, const Bytes& patches,
             Compressor& z, int level) {
    Bytes buf;
    put(buf, l.split);
    // The last three lanes carry most of the noise. Compare the extra
    // entropy stage with directly compressing the same lanes.
    Bytes color;
    const auto rgb = residual.data() + 10 * l.n;
    if (l.n >= 8192 && level >= 6) {
        color = paint::encode(rgb, l.n);
        const auto standard = z.price(rgb, 3 * l.n, 6);
        if (z.price(color.data(), color.size(), 6) + 64 >= standard)
            color.clear();
    }
    put(buf, color.size());
    for (auto& table : l.book.table) {
        put(buf, table.size());
        for (auto v : table)
            put(buf, v);
    }
    buf.insert(buf.end(), vectors.begin(), vectors.end());
    buf.insert(buf.end(), residual.begin(),
               color.empty() ? residual.end() : residual.begin() + 10 * l.n);
    buf.insert(buf.end(), color.begin(), color.end());
    buf.insert(buf.end(), patches.begin(), patches.end());
    return z.pack(buf, level);
}
Bytes delta(const Options& o, const Layout& l, const Frame& f, const Frame& previous,
            const Bytes& patches, Compressor& z) {
    Lookup lookup(l.grid, previous);
    for (unsigned i = 0; i < previous.size(); ++i)
        lookup.add(i);
    Search search(f, lookup, l);
    auto trial = [&](bool move) {
        search.solve(move);
        auto data = residuals(f, l, lookup, search.field);
        return packet(l, data, search.field.data, patches, z, o.level);
    };
    auto best = trial(o.motion);
    if (o.plan && o.motion) {
        auto stationary = trial(false);
        if (stationary.size() < best.size())
            best = std::move(stationary);
    }
    return best;
}
// Rate-optimal boundaries within a bounded window. Each open group holds
// one anchor and up to group-1 independent deltas. Its cost includes the
// cheapest partition preceding it. Backtrack on cuts or at the window cap.
struct Planner {
    struct Group {
        Frame anchor;
        vector<Bytes> packets;
        uint64_t cost = 0;
        unsigned parent = 0;
    };
    vector<Group> groups;
    unsigned first = 0, best = 0;
    size_t bytes = 0;
    void append(const Options& o, Compressor& z, unsigned index, Bytes key, Frame&& f,
                const Layout& l, const Bytes& patches) {
        unsigned here = groups.size();
        Group current;
        if (!here)
            first = index;
        else {
            current.parent = best;
            current.cost = groups[best].cost;
        }
        bytes += key.size();
        current.cost += key.size();
        current.packets.emplace_back(std::move(key));
        best = here;
        uint64_t price = current.cost;
        if (here >= o.group)
            Frame{}.swap(groups[here - o.group].anchor);
        for (unsigned back = 1; back < o.group && back <= here; ++back) {
            auto& g = groups[here - back];
            auto d = delta(o, l, f, g.anchor, patches, z);
            bytes += d.size();
            g.cost += d.size();
            g.packets.emplace_back(std::move(d));
            if (g.cost < price) {
                best = here - back;
                price = g.cost;
            }
        }
        current.anchor = std::move(f);
        groups.emplace_back(std::move(current));
    }
    bool full() const { return groups.size() >= 16 || bytes >= size_t(48) << 20; }
    template <class Emit> void flush(Emit emit) {
        if (groups.empty())
            return;
        // Do not follow packets beyond the selected prefix of each group.
        vector<unsigned> path(groups.size());
        unsigned end = groups.size(), idx = best;
        while (end) {
            fill(path.begin() + idx, path.begin() + end, idx);
            end = idx;
            idx = groups[idx].parent;
        }
        for (unsigned i = 0; i < path.size(); i++) {
            auto id = path[i];
            emit(first + i, first + id, groups[id].packets[i - id]);
        }
        groups.clear();
        bytes = 0;
    }
};
// One workspace per decoder. Both Lookup objects refer to the decoder's
// permanent anchor/working site vectors. Never carry occupancy across frames.
struct Workspace {
    Bytes residual, nodes, keyNodes;
    vector<unsigned> models, depth;
    unique_ptr<Lookup> working;
};
// The entropy and directory checks are shared by both backends. The views
// borrow storage from the packet and Workspace until the next read.
struct Residuals {
    Field field;
    vector<uint32_t> shapes[5];
    const uint32_t* direct = nullptr;
    const uint8_t* lanes;
    const uint8_t* rgb;
    unsigned split;
    size_t end;
    Residuals(const Grid& grid, unsigned flags) : field(grid, flags & 2 ? 16 : side) {}
};
Residuals readPlanes(const Bytes& data, unsigned n, const Grid& g, const Lookup* past, bool key,
                     unsigned flags, unique_ptr<forest::Map>& cachedTree, Workspace& work,
                     bool keepTree = false, uint32_t* dest = nullptr) {
    Residuals result(g, flags);
    size_t pos = 0;
    auto take = [&]() {
        check(pos + 4 <= data.size(), "Truncated lattice header");
        pos += 4;
        return word(data.data() + pos - 4);
    };
    unsigned split = take();
    unsigned colorBytes = take();
    bool packed = flags & 1;
    check(packed || !colorBytes || colorBytes <= paint::headerBytes + 6 * n,
          "Oversized paint section");
    check(split <= n, "Invalid refinement offset");
    auto& shapes = result.shapes;
    for (unsigned k = 0; k < 5; ++k) {
        auto length = take();
        check(length <= 256, "Invalid shape table length");
        shapes[k].resize(length);
        for (auto& value : shapes[k]) {
            value = take();
            check((value & 255) < 8 && (((value >> 8) & 255) == 12) == (k == 4),
                  "Invalid lattice shape");
        }
    }
    auto& field = result.field;
    if (!key) {
        check(pos + field.data.size() <= data.size(), "Truncated motion field");
        memcpy(field.data.data(), data.data() + pos, field.data.size());
        pos += field.data.size();
        for (unsigned i = 0; i < field.count; ++i) {
            unsigned mask = field.data[2 * field.count + i];
            check(mask < 16 && (mask & 3) != 3, "Invalid motion mode");
        }
    }
    bool tree = flags & 4;
    unsigned treeSize = tree ? take() : 0;
    const auto* branch = data.data() + pos;
    if (tree) {
        check(treeSize >= 4 && treeSize <= 3 * n && treeSize <= data.size() - pos, "Tree length");
        pos += treeSize;
    }
    size_t end = pos + (tree ? 2 : packed ? 5 : 10) * n + size_t(colorBytes ? colorBytes : 3 * n);
    check(end <= data.size() && data.size() - end <= 2 * n && (data.size() - end) % 8 == 0,
          "Invalid lattice planes");
    const uint8_t* planesStart = data.data() + pos;
    const uint8_t* rgb = nullptr;
    auto& paintData = work.residual;
    if (packed) {
        check(colorBytes > 0, "Missing model data");
        paintData.resize(planes * n);
        unsigned i = 0;
        if (tree) {
            if ((flags & 8) && !cachedTree) {
                check(past, "Missing key tree");
                unsigned boundary = 0;
                while (boundary < past->f.size() && kind(past->f[boundary], g) < 4)
                    ++boundary;
                auto m = make_unique<forest::Map>(g, std::move(work.keyNodes));
                check(m->build(past->f, boundary), "Overlapping key tree");
                m->mark(past->f, boundary);
                cachedTree = std::move(m);
            }
            forest::Walker walker(g, field, flags & 8 ? cachedTree.get() : nullptr, nullptr,
                                  paintData.data(), n, split, std::move(work.nodes));
            walker.direct = dest;
            if (flags & 32)
                walker.decode<forest::Batch>(branch, treeSize);
            else
                walker.decode(branch, treeSize);
            if (keepTree && key)
                cachedTree = make_unique<forest::Map>(std::move(walker.map));
            else
                work.nodes = std::move(walker.map.tree);
        }
        for (auto k : context::rawLanes) {
            if (tree && k < 3)
                continue;
            memcpy(paintData.data() + k * n, planesStart + i * n, n);
            ++i;
        }
        if (flags & 16)
            context::decode<true>(planesStart + i * n, colorBytes, paintData.data(), n, split,
                                  &work.models);
        else
            context::decode(planesStart + i * n, colorBytes, paintData.data(), n, split,
                            &work.models);
        planesStart = paintData.data();
        rgb = planesStart + 10 * n;
    } else if (colorBytes) {
        rgb = planesStart + 10 * n;
        paintData.resize(3 * n);
        paint::decode(rgb, colorBytes, paintData.data(), n);
        rgb = paintData.data();
    } else
        rgb = planesStart + 10 * n;
    result.direct = tree ? dest : nullptr;
    result.lanes = planesStart;
    result.rgb = rgb;
    result.split = split;
    result.end = end;
    return result;
}
void unpack(const Bytes& data, unsigned n, const Grid& g, unique_ptr<Lookup>& previous, bool key,
            Pose& pose, unsigned flags, unique_ptr<forest::Map>& cachedTree, Workspace& work) {
    auto past = key ? nullptr : previous.get();
    check(key || past, "Missing reference");
    auto inputs = readPlanes(data, n, g, past, key, flags, cachedTree, work);
    const auto& field = inputs.field;
    const auto& shapes = inputs.shapes;
    auto planesStart = inputs.lanes;
    auto rgb = inputs.rgb;
    auto split = inputs.split;
    auto end = inputs.end;
    auto& f = pose.sites;
    f.resize(n);
    unsigned next = 0;
    for (unsigned i = 0; i < n; ++i) {
        auto a = planesStart + i;
        unsigned code = a[0] + (a[n] << 8) + (a[n * 2] << 16);
        auto& s = f[i];
        unsigned k;
        if (i < split) {
            k = code & 3;
            unsigned start = (next + (code >> 2)) & 0x3fffff;
            check(start < g.grid && !(start & (area(k) - 1)), "Invalid leaf");
            s.id = 4 * (start + shift(k)) + k;
            next = start + area(k);
        } else {
            if (i == split)
                next = 0;
            k = 4;
            unsigned pix = (next + code) & 0xffffff;
            check(pix < g.grid, "Invalid refinement");
            s.id = 4 * g.grid + pix;
            next = pix + 1;
        }
        check(!i || s.id >= f[i - 1].id, "Unsorted lattice");
        Point& p = s.p;
        g.center(s.id, p);
        unsigned index = a[3 * n];
        check(index < shapes[k].size(), "Invalid shape index");
        unsigned sh = shapes[k][index];
        s.group = sh;
        p.major = sh >> 8;
        p.minor = sh >> 16;
        p.thickness = sh >> 24;
        p.a = a[4 * n];
    }
    auto& cache = key ? previous : work.working;
    if (!cache)
        cache = make_unique<Lookup>(g, f);
    else
        cache->reset();
    Lookup& lookup = *cache;
#ifdef WINDSPLAT_INSPECT
    pose.unsorted_guide.resize(4 * n);
#endif
    Point last{};
    auto recover = [&](auto layer, auto delta, unsigned start, unsigned stop) {
        for (unsigned i = start; i < stop; ++i) {
            auto& s = f[i];
            auto& p = s.p;
            auto pred = spatialTap<decltype(layer)::value>(s, last, lookup, i);
            if constexpr (decltype(delta)::value)
                pred = compensate(g, s, pred, *past, field);
#ifdef WINDSPLAT_INSPECT
            // Capture the actual predictor immediately before residual addition.
            // Convert the decorrelated (R-G,G,B-G) guess to display RGB.
            auto* guide = pose.unsorted_guide.data() + 4 * i;
            guide[0] = uint8_t(pred.r + pred.g);
            guide[1] = pred.g;
            guide[2] = uint8_t(pred.b + pred.g);
            guide[3] = 0;
            if constexpr (decltype(delta)::value) {
                auto t = field.tile(s.p);
                unsigned mode = field.data[t + 2 * field.count] & 3u;
                if (mode && match(*past, s, field.get(t)))
                    guide[3] = uint8_t(mode);
            }
#endif
            auto a = planesStart + i;
            p.z = pred.z + unzig(a[5 * n] + (a[6 * n] << 8));
            p.dx = pred.dx + a[7 * n];
            p.dy = pred.dy + a[8 * n];
            p.angle = pred.angle + a[9 * n];
            p.r = pred.r + rgb[i];
            p.g = pred.g + rgb[n + i];
            p.b = pred.b + rgb[2 * n + i];
            last = p;
        }
    };
    auto both = [&](auto delta) {
        recover(integral_constant<int, 0>{}, delta, 0, split);
        recover(integral_constant<int, 1>{}, delta, split, n);
    };
    if (past)
        both(true_type{});
    else
        both(false_type{});
    scatter(pose, data, end, data.size(), &work.depth);
}
#undef WSP_HOT
} // namespace lattice
