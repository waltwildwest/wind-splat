// SPDX-License-Identifier: MIT
// Included only in the opt-in compute build. Keep the reconstruction of
// causal paint/angle taps ordered, and write them straight to shared memory.
namespace {
struct Samples {
    unsigned base[64], refinement[64];
};
struct Directory {
    unsigned pitch = 0, head = 0;
    vector<unsigned> offsets;
    vector<Samples> cells;
    vector<unsigned> rowRef, rowY;
    void beginRows(unsigned width) {
        rowRef.assign(width, 0);
        rowY.assign(width, 0);
    }
    void reset(Grid g, unsigned count) {
        pitch = g.width / 8 + 2;
        offsets.assign((g.height / 8 + 2) * pitch, 0);
        // An all-zero tile surrounds the field on every side.
        cells.resize(1);
        head = 0;
        if (cells.capacity() < count / 24)
            cells.reserve(min(g.grid / 64 + 1, count / 20 + 1));
    }
    unsigned tile(int x, int y) const {
        return (unsigned(y + 8) >> 3) * pitch + (unsigned(x + 8) >> 3);
    }
    unsigned touch(unsigned t) {
        unsigned i = offsets[t];
        if (!i) {
            offsets[t] = i = ++head;
            cells.emplace_back();
        }
        return i;
    }
    static unsigned at(int x, int y) { return (y & 7) * 8 + (x & 7); }
    template <bool Ink> unsigned get(int x, int y) const {
        const auto& q = cells[offsets[tile(x, y)]];
        return (Ink ? q.refinement : q.base)[at(x, y)];
    }
    template <bool Ink> void put(unsigned v, int x, int y, int length) {
        auto& q = cells[touch(tile(x, y))];
        if constexpr (Ink)
            q.refinement[at(x, y)] = v;
        else {
            auto p = q.base + at(x & -length, y & -length);
            if (length == 1) {
                *p = v;
                return;
            }
            if (length == 2) {
                p[0] = p[1] = p[8] = p[9] = v;
                return;
            }
            for (int row = 0; row < length; row++)
                for (int col = 0; col < length; col++)
                    p[row * 8 + col] = v;
        }
    }
};
inline int px(uint32_t v) { return v & 65535; }
inline int py(uint32_t v) { return v >> 16; }
inline int separation(uint32_t a, uint32_t b) { return abs(px(a) - px(b)) + abs(py(a) - py(b)); }
inline unsigned scaleOf(unsigned xy) { return (xy & 8) ? 0 : (xy & 16) ? 1 : (xy & 32) ? 2 : 3; }
struct Tint {
    uint8_t r, g, b, angle;
    explicit Tint(unsigned v) : r(v), g(v >> 8), b(v >> 16), angle(v >> 24) {}
    uint32_t bits() const {
        return unsigned(r) | (unsigned(g) << 8) | (unsigned(b) << 16) | (unsigned(angle) << 24);
    }
    void mix(Tint other) {
        r = lattice::halfway(r, other.r);
        g = (int(g) + other.g) / 2;
        b = lattice::halfway(b, other.b);
    }
    void nudge(Tint other) {
        r += (((int(other.r) - r + 128) & 255) - 128) / 3;
        g += (int(other.g) - g) / 3;
        b += (((int(other.b) - b + 128) & 255) - 128) / 3;
    }
};
template <bool Ink, bool Delta, bool DeviceDepth>
void rebuild(Grid g, const lattice::Residuals& in, unsigned n, Directory& target,
             const Directory& past, ComputeSite* sites, const ComputeSite* anchor,
             lattice::forest::Map* tree) {
    const auto d = in.lanes;
    const auto rgb = in.rgb;
    const auto& field = in.field;
    const auto* direct = in.direct;
    if constexpr (Ink)
        target.beginRows(g.width);
    uint32_t prevxy = ~0u, left = 0, top = 0;
    unsigned next = 0, prior = 0;
    const unsigned start = Ink ? in.split : 0, stop = Ink ? n : in.split;
    uint32_t last = start ? sites[start - 1].pigment : 0;
    for (unsigned i = start; i < stop; i++) {
        auto& q = sites[i];
        unsigned k;
        Point p{};
        if (direct) {
            q.xy = direct[i];
            k = Ink ? 4 : (d[i] & 3);
            p.x = uint16_t(q.xy);
            p.y = q.xy >> 16;
        } else {
            unsigned code = d[i] + (d[n + i] << 8) + (d[2 * n + i] << 16);
            unsigned id;
            if constexpr (Ink) {
                k = 4;
                unsigned pix = (next + code) & 0xffffff;
                check(pix < g.grid, "Invalid refinement");
                id = 4 * g.grid + pix;
                next = pix + 1;
            } else {
                k = code & 3;
                unsigned a = (next + (code >> 2)) & 0x3fffff;
                check(a < g.grid && !(a & (lattice::area(k) - 1)), "Invalid leaf");
                id = 4 * (a + lattice::shift(k)) + k;
                next = a + lattice::area(k);
            }
            check(id >= prior, "Unsorted lattice");
            prior = id;

            g.center(id, p);
            q.xy = unsigned(p.x) + (unsigned(p.y) << 16);
        }
        unsigned shape = d[3 * n + i];
        check(shape < in.shapes[k].size(), "Invalid shape index");
        q.shape = in.shapes[k][shape];
        int x = p.x / 16, y = p.y / 16;
        const int len = Ink ? 1 : 1 << k;
        const unsigned parent = Ink ? target.get<false>(x, y) : 0;
        if constexpr (Ink) {
            // Refinements arrive in row order. A column retains the most
            // recent position. Repeated samples at the same coordinate
            // see the same two neighbors, just like the reference raster.
            if (prevxy != q.xy) {
                left = q.xy - 16 == prevxy ? i : 0;
                top = (target.rowY[x] == unsigned(y)) ? target.rowRef[x] : 0;
                prevxy = q.xy;
            }
            target.rowY[x] = y + 1;
            target.rowRef[x] = i + 1;
        } else {
            left = target.get<false>(x - len, y);
            top = target.get<false>(x, y - len);
        }
        auto first = left ? left : top;
        Tint pred(first ? sites[first - 1].pigment : last);
        if (!first || Ink)
            pred.angle = 0;
        if (left && top) {
            Tint second(sites[top - 1].pigment);
            pred.mix(second);
            if (!Ink && lattice::distance8(int(pred.angle) - second.angle) < 50)
                pred.angle = lattice::halfway(pred.angle, second.angle);
        }
        unsigned link = 0, ref = 0;
        if constexpr (Ink) {
            if (parent) {
                auto& under = sites[parent - 1];
                pred.nudge(Tint(under.pigment));
                if (separation(q.xy, under.xy) <= separation(q.xy, sites[i - 1].xy))
                    link = parent;
            }
            if (tree)
                tree->ink[y * (g.width / 8) + x / 8] |= 1u << (x & 7);
        }
        if constexpr (Delta) {
            unsigned block = field.tile(p);
            unsigned mask = field.data[2 * field.count + block];
            if (mask) {
                auto mv = field.get(block);
                int rx = x + mv.x, ry = y + mv.y;
                if (unsigned(rx) < g.width && unsigned(ry) < g.height) {
                    unsigned m = Ink ? past.get<true>(rx, ry) : 0;
                    if (!m)
                        m = past.get<false>(rx, ry);
                    if (m) {
                        const auto& a = anchor[m - 1];
                        Tint key(a.pigment);
                        if (mask & 1) {
                            pred.r = key.r;
                            pred.g = key.g;
                            pred.b = key.b;
                        } else if (mask & 2)
                            pred.mix(key);
                        if (!Ink && (mask & 4) && k == scaleOf(a.xy))
                            pred.angle = key.angle;
                        if (mask & 8)
                            ref = m;
                    }
                }
            }
        }
        pred.r += rgb[i];
        pred.g += rgb[n + i];
        pred.b += rgb[2 * n + i];
        pred.angle += d[9 * n + i];
        q.pigment = last = pred.bits();
        q.link = link | (unsigned(d[4 * n + i]) << 24);
        q.reference = ref;
        auto dz = unsigned(d[5 * n + i]) | (unsigned(d[6 * n + i]) << 8);
        unsigned dx = d[7 * n + i], dy = d[8 * n + i];
        if constexpr (DeviceDepth) {
            q.surface = dz | (dx << 16) | (dy << 24);
        } else {
            unsigned j = link ? link : i;
            auto from = j ? sites[j - 1].surface : 0, at = j ? sites[j - 1].xy : 0;
            int dot = (px(q.xy) - px(at)) * (int((from >> 16) & 255) - 128) +
                      (py(q.xy) - py(at)) * (int(from >> 24) - 128);
            uint16_t z = uint16_t(from) + dot * 3 / 50 + unzig(dz);
            auto slope = ref ? anchor[ref - 1].surface : from;
            q.surface = z | (((dx + (slope >> 16)) & 255u) << 16) | ((dy + (slope >> 24)) << 24);
        }
        if (!Ink || !Delta)
            target.put<Ink>(i + 1, x, y, len);
    }
}
} // namespace

struct ComputeInput::Storage {
    Directory anchor, delta;
    vector<uint32_t> centers;
    unsigned key = UINT32_MAX;
};
ComputeInput::ComputeInput(const string& path) : reader(path), storage(make_unique<Storage>()) {
    check(reader.version() == 6 && reader.options().stride == 16,
          "Compute requires registered WSP6");
    for (const auto& e : index())
        check(e.lattice, "Compute needs lattice packets");
}
ComputeInput::~ComputeInput() = default;
ComputeFrame ComputeInput::prepare(unsigned i, ComputeSite* sites, const ComputeSite* anchor,
                                   ComputePatch* edits, bool deviceDepth,
                                   const std::function<void()>& beforeWrites) {
    auto& state = *reader.state;
    const auto& e = index().at(i);
    const bool key = e.key == i;
    if (key)
        storage->key = UINT32_MAX;
    check(key || (anchor && e.key == storage->key), "Unprepared reference");
    check(sites && edits, "No shared storage");
    const Grid grid(state.o);
    auto& out = key ? storage->anchor : storage->delta;
    out.reset(grid, e.count);
    bool preserve = false;
    if (key)
        for (unsigned j = i + 1; j < index().size() && index()[j].key == i; j++)
            preserve |= bool(index()[j].coding & 8);
    state.inflate(i);
    storage->centers.resize(e.count);
    if (preserve)
        state.scratch.nodes.swap(state.scratch.keyNodes);
    auto in = lattice::readPlanes(state.raw, e.count, grid, nullptr, key, e.coding, state.tree,
                                  state.scratch, preserve, storage->centers.data());
    if (preserve)
        state.scratch.nodes.swap(state.scratch.keyNodes);
    auto tree = preserve ? state.tree.get() : nullptr;
    if (tree)
        tree->ink.assign(grid.grid / 8, 0);
    // The previous draw may still be running while we read the next
    // packet. No Metal-mapped storage is touched until this barrier.
    if (beforeWrites)
        beforeWrites();
    unsigned patches = unsigned((state.raw.size() - in.end) / 8);
    for (unsigned j = 0; j < patches; j++) {
        auto p = state.raw.data() + in.end + j * 8;
        edits[j] = {word(p), word(p + 4)};
        check(edits[j].to < e.count && edits[j].from < e.count, "Invalid permutation");
    }
    auto generate = [&](auto delta, auto device) {
        rebuild<false, decltype(delta)::value, decltype(device)::value>(
            grid, in, e.count, out, storage->anchor, sites, anchor, tree);
        rebuild<true, decltype(delta)::value, decltype(device)::value>(
            grid, in, e.count, out, storage->anchor, sites, anchor, tree);
    };
    auto dispatch = [&](auto device) {
        if (key)
            generate(false_type{}, device);
        else
            generate(true_type{}, device);
    };
    if (deviceDepth)
        dispatch(true_type{});
    else
        dispatch(false_type{});
    // A rare unpacked anchor can also be referenced by a tree packet.
    if (preserve && !tree) {
        Frame f(e.count);
        for (unsigned j = 0; j < e.count; j++) {
            auto& p = f[j].p;
            p.x = px(sites[j].xy);
            p.y = py(sites[j].xy);
            p.major = sites[j].shape >> 8;
            f[j].id = grid.address(p);
        }
        auto m = make_unique<lattice::forest::Map>(grid, std::move(state.scratch.keyNodes));
        check(m->build(f, in.split), "Overlapping key tree");
        m->mark(f, in.split);
        state.tree = std::move(m);
    }
    if (key)
        storage->key = i;
    return {e.count, in.split, patches, key};
}
