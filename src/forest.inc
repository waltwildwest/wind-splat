// SPDX-License-Identifier: MIT
// A reversible occupancy tree. A branch replaces one footprint by up to four
// smaller ones. Ink is a separate mask. It never overwrites the base layer.
namespace forest {
struct Count {
    uint16_t one = 1, total = 2;
    void observe(bool v) {
        one += v;
        if (++total == 4096) {
            one = (one + 1) >> 1;
            total = 2049;
        }
    }
};
template <bool Read> struct Range {
    uint32_t lo = 0, hi = ~0u, code = 0;
    const uint8_t* src = nullptr;
    size_t length = 0, pos = 0;
    Bytes data;
    Count models[1280]{};
    uint8_t read() {
        check(pos < length, "Truncated tree");
        return src[pos++];
    }
    Range(const uint8_t* input = nullptr, size_t len = 0) : src(input), length(len) {
        if constexpr (Read)
            for (int j = 0; j < 4; j++)
                code = (code << 8) | read();
    }
    bool bit(unsigned index, bool v) {
        auto& m = models[index];
        uint32_t mid = lo + uint32_t((uint64_t(hi - lo) * m.one) / m.total);
        if constexpr (Read)
            v = code <= mid;
        if (v)
            hi = mid;
        else
            lo = mid + 1;
        m.observe(v);
        while (!((lo ^ hi) >> 24)) {
            if constexpr (Read)
                code = (code << 8) | read();
            else
                data.push_back(lo >> 24);
            lo <<= 8;
            hi = (hi << 8) | 255;
        }
        return v;
    }
    void finish() {
        if constexpr (Read)
            check(pos == length && code == lo, "Bad tree termination");
        else
            for (int j = 24; j >= 0; j -= 8)
                data.push_back(lo >> j);
    }
};
#include "batch.inc"
struct Metrics {
    uint64_t leaves = 0, splits = 0, merges = 0, same = 0, duplicates = 0, branches = 0, ink = 0;
};
constexpr unsigned leaf = 128;
struct Map {
    Grid g;
    unsigned base[4];
    Bytes tree, ink;
    unsigned line(int x, int y) const {
        if (unsigned(y) >= g.height || x <= -8 || x >= int(g.width))
            return 0;
        unsigned i = unsigned(y) * (g.width / 8);
        if (x < 0)
            return (ink[i] << (-x)) & 255;
        unsigned v = ink[i + (x >> 3)];
        if ((x & 7) && unsigned(x + 8) < g.width)
            v |= unsigned(ink[i + (x >> 3) + 1]) << 8;
        return (v >> (x & 7)) & 255;
    }
    void mark(const Frame& f, unsigned split) {
        ink.assign(g.grid / 8, 0);
        for (unsigned j = split; j < f.size(); j++) {
            const auto& p = f[j].p;
            unsigned x = p.x / 16, y = p.y / 16;
            ink[y * (g.width / 8) + x / 8] |= 1u << (x & 7);
        }
    }
    explicit Map(const Grid& grid, Bytes storage = {}) : g(grid), tree(std::move(storage)) {
        tree.assign(g.grid / 64 * 85, 0);
        unsigned off = 0;
        for (unsigned k = 0; k <= 3; k++) {
            base[k] = off;
            off += g.grid >> (2 * k);
        }
    }
    unsigned index(unsigned x, unsigned y, unsigned k) const {
        return base[k] + (y >> k) * (g.width >> k) + (x >> k);
    }
    // Empty, single leaf, full split, partial split.
    static unsigned state(unsigned value, unsigned k) {
        return !value ? 0 : value == leaf ? 1 : value == area(k) ? 2 : 3;
    }
    bool build(const Frame& f, unsigned split) {
        unsigned end = 0;
        for (unsigned i = 0; i < split; i++) {
            auto& s = f[i];
            if (i && s.id == f[i - 1].id)
                continue;
            unsigned k = kind(s, g), start = (s.id >> 2) - shift(k);
            if (k > 3 || start < end)
                return false;
            end = start + area(k);
            unsigned x = s.p.x / 16, y = s.p.y / 16;
            tree[index(x, y, k)] = leaf;
            for (unsigned a = k + 1; a <= 3; a++)
                tree[index(x, y, a)] += area(k);
        }
        return true;
    }
};
struct Walker {
    const Grid g;
    const Field& field;
    const Map* past;
    Map map;
    const Frame* input;
    uint8_t* raw;
    unsigned n, split;
    unsigned i = 0, cursor = 0;
    Metrics tally;
    Vec vec;
    Walker(const Grid& g, const Field& field, const Map* past, const Frame* input, uint8_t* raw,
           unsigned n, unsigned split, Bytes storage = {})
        : g(g), field(field), past(past), map(g, std::move(storage)), input(input), raw(raw), n(n),
          split(split) {}
    uint32_t* direct = nullptr;
    void address(unsigned val, unsigned x, unsigned y, unsigned extent) {
        check(i < n, "Too many tree sites");
        raw[i] = val;
        // The walk already knows the center. Only the low gap byte
        // participates in the residual selectors. Skip the two high planes.
        if (direct) {
            direct[i] = ((x * 16 + extent * 8) | ((y * 16 + extent * 8) << 16));
            return;
        }
        raw[i + n] = val >> 8;
        raw[i + 2 * n] = val >> 16;
    }
    // Each 8-pixel root lies in one motion block. Compare aligned cells,
    // rounding the predicted translation to this level's grid.
    unsigned reference(int x, int y, unsigned k) const {
        if (!past)
            return 0;
        x += vec.x + ((1 << k) >> 1);
        y += vec.y + ((1 << k) >> 1);
        if (unsigned(x) >= g.width || unsigned(y) >= g.height)
            return 0;
        unsigned value = past->tree[past->index(x, y, k)];
        return value == leaf ? 1 : value ? 2 : 0;
    }
    template <unsigned k, bool Read, template <bool> class Coder>
    void walk(Coder<Read>& coder, unsigned x, unsigned y, unsigned start, bool full) {
        auto idx = map.index(x, y, k);
        auto& v = map.tree[idx];
        unsigned state = Map::state(v, k);
        if (full && !k)
            state = 1;
        else {
            unsigned l = x ? Map::state(map.tree[idx - 1], k) : 0;
            unsigned t = y ? Map::state(map.tree[idx - (g.width >> k)], k) : 0;
            unsigned prior = reference(x, y, k);
            unsigned model = k * 48 + prior * 16 + l + 4 * t;
            if (!full && !coder.bit(model, state != 0))
                return;
            if constexpr (k > 0) {
                bool branch = coder.bit(192 + model + (full ? 192 : 0), state >= 2);
                bool partial = branch && !full && coder.bit(576 + model, state == 3);
                state = branch ? (partial ? 3 : 2) : 1;
                if constexpr (!Read) {
                    if (branch && prior == 1)
                        tally.splits++;
                    if (!branch && prior == 2)
                        tally.merges++;
                    if (!branch && prior == 1)
                        tally.same++;
                }
            } else
                state = 1;
        }
        if constexpr (Read)
            v = state == 1 ? leaf : state == 2 ? area(k) : 1;
        if constexpr (k > 0) {
            if (state >= 2) {
                if constexpr (!Read)
                    tally.branches++;
                unsigned half = 1u << (k - 1), step = area(k - 1);
                walk<k - 1>(coder, x, y, start, state == 2);
                walk<k - 1>(coder, x + half, y, start + step, state == 2);
                walk<k - 1>(coder, x, y + half, start + 2 * step, state == 2);
                walk<k - 1>(coder, x + half, y + half, start + 3 * step, state == 2);
                if constexpr (Read)
                    if (state == 3) {
                        auto sum = [&](unsigned xx, unsigned yy) {
                            unsigned value = map.tree[map.index(xx, yy, k - 1)];
                            return value == leaf ? step : value;
                        };
                        unsigned used = sum(x, y) + sum(x + half, y) + sum(x, y + half) +
                                        sum(x + half, y + half);
                        check(used && used < area(k), "Invalid partial branch");
                        v = used;
                    }
                return;
            }
        }
        if constexpr (!Read)
            tally.leaves++;
        bool duplicate = false;
        do {
            check(i < split, "Excess tree leaf");
            if constexpr (Read)
                address((start - cursor) * 4 + k, x, y, 1u << k);
            else
                check((*input)[i].id == 4 * (start + shift(k)) + k, "Unexpected tree site");
            cursor = start + area(k);
            ++i;
            if constexpr (!Read)
                tally.duplicates += duplicate;
            bool more = false;
            if constexpr (!Read)
                more = i < split && (*input)[i].id == (*input)[i - 1].id;
            duplicate = coder.bit(768 + k * 2 + duplicate, more);
        } while (duplicate);
    }
    template <bool Read, template <bool> class Coder> void baseLayer(Coder<Read>& coder) {
        unsigned start = 0;
        for (unsigned y = 0; y < g.height; y += 8)
            for (unsigned x = 0; x < g.width; x += 8, start += 64) {
                if (past) {
                    auto tile = (y / field.span) * field.cols + x / field.span;
                    vec = field.data[tile + 2 * field.count] ? field.get(tile) : Vec{};
                }
                walk<3>(coder, x, y, start, false);
            }
        check(i == split, "Missing tree leaves");
    }
    static unsigned firstBit(unsigned row) {
#if defined(__GNUC__) || defined(__clang__)
        return unsigned(__builtin_ctz(row));
#else
        unsigned i = 0;
        while (!(row & 1)) {
            i++;
            row >>= 1;
        }
        return i;
#endif
    }
    template <bool Read, template <bool> class Coder> bool contourLayer(Coder<Read>& coder) {
        unsigned w = g.width / 8;
        vector<uint64_t> bits(g.grid / 64);
        if constexpr (!Read) {
            for (unsigned j = split; j < n; j++) {
                const auto& p = (*input)[j].p;
                unsigned x = p.x / 16, y = p.y / 16;
                auto& b = bits[(y >> 3) * w + (x >> 3)];
                if (j > split && (*input)[j].id == (*input)[j - 1].id)
                    return false;
                if (!map.tree[map.index(x, y, 3)])
                    return false;
                b |= uint64_t(1) << (8 * (y & 7) + (x & 7));
            }
        }
        cursor = 0;
        for (unsigned y = 0; y < g.height; y += 8) {
            for (unsigned x = 0; x < g.width; x += 8) {
                unsigned tile = (y / 8) * w + x / 8;
                auto root = map.tree[map.base[3] + tile];
                if (!root)
                    continue;
                if (past) {
                    auto t = (y / field.span) * field.cols + x / field.span;
                    vec = field.data[t + 2 * field.count] ? field.get(t) : Vec{};
                }
                auto top = y ? bits[tile - w] : 0, left = x ? bits[tile - 1] : 0;
                unsigned model =
                    unsigned(top != 0) * 2 + unsigned(left != 0) + 4 * Map::state(root, 3);
                uint64_t value = bits[tile];
                if (!coder.bit(784 + model, value != 0))
                    continue;
                uint64_t recovered = 0;
                unsigned up = top >> 56;
                for (unsigned j = 0; j < 8; j++) {
                    unsigned row = uint8_t(value >> (8 * j));
                    unsigned prev = past ? past->line(int(x) + vec.x, int(y + j) + vec.y) : 0;
                    unsigned l = (left >> (8 * j + 7)) & 1;
                    unsigned line = 0;
                    if (coder.bit(800 + (up ? 2 : 0) + l + 4 * Map::state(root, 3), row != 0)) {
                        for (unsigned col = 0; col < 8; col++) {
                            unsigned px = x + col, py = y + j;
                            // Exactly one leaf or a hole. Extract the leaf flags together.
                            unsigned k = 4 - 4 * (map.tree[map.index(px, py, 0)] >> 7) -
                                         3 * (map.tree[map.index(px, py, 1)] >> 7) -
                                         2 * (map.tree[map.index(px, py, 2)] >> 7) - (root == leaf);
                            unsigned neighborhood = ((up << 1) >> col) & 7;
                            unsigned index =
                                816 + 32 * k + 4 * neighborhood + l + 160 * ((prev >> col) & 1);
                            auto hit = coder.bit(index, (row >> col) & 1);
                            line |= unsigned(hit) << col;
                            l = (l * 2 + hit) & 3;
                        }
                        check(line != 0, "Empty ink line");
                    }
                    recovered |= uint64_t(line) << (8 * j);
                    up = line;
                }
                check(recovered != 0, "Empty ink tile");
                bits[tile] = recovered;
            }
            if constexpr (Read) {
                for (unsigned j = 0; j < 8; j++)
                    for (unsigned col = 0; col < w; col++) {
                        auto row = unsigned(uint8_t(bits[y / 8 * w + col] >> (j * 8)));
                        while (row) {
                            auto pixel = (y + j) * g.width + 8 * col + firstBit(row);
                            address(pixel - cursor, 8 * col + firstBit(row), y + j, 1);
                            cursor = pixel + 1;
                            ++i;
                            row &= row - 1;
                        }
                    }
            }
        }
        if constexpr (Read)
            check(i == n, "Missing ink samples");
        tally.ink = n - split;
        return true;
    }
    template <template <bool> class Coder = Range> Bytes encode() {
        if (!map.build(*input, split))
            return {};
        Coder<false> writer;
        baseLayer(writer);
        if (!contourLayer(writer))
            return {};
        writer.finish();
        return std::move(writer.data);
    }
    template <template <bool> class Coder = Range> void decode(const uint8_t* p, size_t len) {
        Coder<true> reader(p, len);
        baseLayer(reader);
        contourLayer(reader);
        reader.finish();
    }
};
} // namespace forest
