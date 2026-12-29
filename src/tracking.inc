// SPDX-License-Identifier: MIT
// Encoder-only trajectories. A track is born at a unique (drawing,site) pair.
// No two splats may inherit the same identity in a single drawing.
struct Trail {
    uint64_t id;
    unsigned life;
    uint32_t prior;
    unsigned anchor; // sorted key site, or none for tracks born after the key
};
struct Tracking {
    static constexpr unsigned none = UINT32_MAX;
    vector<Trail> tracks;
    vector<uint64_t> keyIds;
    void markKey() {
        keyIds.resize(tracks.size());
        for (unsigned i = 0; i < tracks.size(); ++i) {
            keyIds[i] = tracks[i].id;
            tracks[i].anchor = i;
        }
    }
    static uint32_t xy(const Point& p) { return (p.x / 16) + ((p.y / 16) << 16); }
    static Vec diff(uint32_t a, uint32_t b) {
        return {int(a & 65535) - int(b & 65535), int(a >> 16) - int(b >> 16)};
    }
    void reset() {
        tracks.clear();
        keyIds.clear();
    }
    void first(const Frame& f, unsigned index) {
        tracks.resize(f.size());
        for (unsigned i = 0; i < f.size(); i++)
            tracks[i] = {uint64_t(index) << 32 | i, 1, 0, none};
    }
    // Residuals are measured in decorrelated paint space. Circular values
    // include orientation and chroma. Depth origins may change with the camera.
    static unsigned distance(const Point& p, const Point& q, bool ink) {
        unsigned cost = 2 * abs(p.g - q.g) + distance8(p.r - q.r) + distance8(p.b - q.b);
        if (!ink)
            cost +=
                min(32u, distance8(p.angle - q.angle) / 2) + 2 * min(12, abs(p.major - q.major));
        cost += min(18, abs(p.a - q.a) / 3);
        return cost;
    }
    void advance(const Frame& f, unsigned index, const Lookup& past, const Field& field,
                 const Field& coarse, TrackStats& stats, unsigned elapsed, unsigned priorTicks) {
        auto velocity = [&](Vec delta) {
            auto scale = [&](int dx) {
                return int(clamp<int64_t>(int64_t(dx) * elapsed / priorTicks, -127, 127));
            };
            return Vec{scale(delta.x), scale(delta.y)};
        };
        struct Pair {
            unsigned error = UINT32_MAX, other = 0;
        };
        vector<Pair> parent(f.size()), child(past.f.size());
        // Advect each active track once. Retain several independent search
        // seeds near folds, including the zero vector for static regions.

        Lookup current(past.g, f);
        vector<unsigned> forward(current.raster.size() * 2, none);
        for (unsigned j = 0; j < tracks.size(); j++) {
            auto& tr = tracks[j];
            if (tr.life < 2)
                continue;
            auto& s = past.f[j];
            auto& p = s.p;
            auto v = velocity(diff(xy(p), tr.prior));
            int x = p.x / 16 + v.x, y = p.y / 16 + v.y;
            if (unsigned(x) >= past.g.width || unsigned(y) >= past.g.height)
                continue;
            auto at = current.offset(x, y);
            if (!at)
                continue;
            auto& prev = forward[2 * at + (kind(s, past.g) == 4)];
            if (prev == UINT32_MAX || tr.life > tracks[prev].life)
                prev = j;
        }
        for (unsigned i = 0; i < f.size(); i++) {
            auto& s = f[i];
            auto& p = s.p;
            unsigned k = kind(s, past.g);
            bool ink = k == 4;
            int x = p.x / 16, y = p.y / 16;
            auto t = field.tile(p);
            auto v = field.get(t);
            auto alt = coarse.get(t);
            auto linked = field.data[2 * field.count + t] != 0;
            if (!linked)
                v = alt;
            auto tryPair = [&](unsigned j) {
                auto& r = past.f[j];
                auto& q = r.p;
                if (kind(r, past.g) != k)
                    return;
                int dx = q.x / 16 - x, dy = q.y / 16 - y;
                unsigned err = distance(p, q, ink);
                if (err > 52)
                    return;
                int offset = min(abs(dx - v.x) + abs(dy - v.y), abs(dx - alt.x) + abs(dy - alt.y));
                int penalty = min(28, min(offset * 3, (abs(dx) + abs(dy)) * 2 + 4));
                auto& tr = tracks[j];
                if (tr.life > 1) {
                    auto speed = velocity(diff(tr.prior, xy(q)));
                    penalty = min(penalty, 2 * (abs(dx - speed.x) + abs(dy - speed.y)));
                }
                err += penalty;
                if (err > 52)
                    return;
                auto improve = [&](Pair& choice, unsigned candidate) {
                    if (err < choice.error)
                        choice = {err, candidate};
                    else if (err == choice.error && choice.other != candidate)
                        choice.other = none;
                };
                improve(parent[i], j);
                improve(child[j], i);
            };
            auto sample = [&](int dx, int dy) {
                auto r = past.find(x + dx, y + dy, ink);
                if (r)
                    tryPair(unsigned(r - past.f.data()));
            };
            sample(v.x, v.y);
            if (v.x || v.y)
                sample(0, 0);
            if (v.x != alt.x || v.y != alt.y)
                sample(alt.x, alt.y);
            unsigned adv = forward[2 * current.offset(x, y) + ink];
            if (adv != UINT32_MAX)
                tryPair(adv);
            if (parent[i].error > 6) {
                int step = ink ? 1 : 1 << k;
                sample(v.x - step, v.y);
                sample(v.x + step, v.y);
                sample(v.x, v.y - step);
                sample(v.x, v.y + step);
                if (parent[i].error > 12) {
                    sample(v.x - step, v.y - step);
                    sample(v.x + step, v.y + step);
                    sample(v.x - step, v.y + step);
                    sample(v.x + step, v.y - step);
                }
            }
        }
        vector<Trail> next(f.size());
        for (unsigned i = 0; i < f.size(); ++i) {
            auto p = parent[i];
            unsigned j = p.other;
            if (p.error == UINT32_MAX || j == none || child[j].other != i) {
                next[i] = {uint64_t(index) << 32 | i, 1, 0, none};
                continue;
            }
            auto& old = tracks[j];
            auto& q = past.f[j].p;
            next[i] = {old.id, old.life + 1, xy(q), old.anchor};
            stats.links++;
            if (xy(q) != xy(f[i].p))
                stats.displaced++;
            if (old.life >= 2)
                stats.continued++;
            stats.longest = max(stats.longest, old.life + 1);
        }
        tracks.swap(next);
    }
    template <class F>
    void propose(const Frame& f, const vector<unsigned>& points, const Frame& anchor,
                 vector<unsigned>& count, F test) const {
        vector<unsigned> active;
        for (auto i : points) {
            const auto& tr = tracks[i];
            if (tr.anchor == none)
                continue;
            check(tr.anchor < anchor.size() && tr.anchor < keyIds.size() &&
                      keyIds[tr.anchor] == tr.id,
                  "Bad track origin");
            Vec v = diff(xy(anchor[tr.anchor].p), xy(f[i].p));
            if (abs(v.x) > 127 || abs(v.y) > 127 || (!v.x && !v.y))
                continue;
            unsigned id = (128 + v.x) + 256 * (128 + v.y);
            if (!count[id])
                active.push_back(id);
            count[id] += min(tr.life, 6u);
        }
        unsigned n = min<size_t>(5, active.size());
        partial_sort(active.begin(), active.begin() + n, active.end(), [&](unsigned a, unsigned b) {
            return count[a] != count[b] ? count[a] > count[b] : a < b;
        });
        for (unsigned i = 0; i < n; i++) {
            int x = active[i];
            test(Vec{(x & 255) - 128, (x >> 8) - 128});
        }
        for (auto id : active)
            count[id] = 0;
    }
};
// IDs for a whole sequence live only in the offline encoder. Project
// their correspondences onto a rate-scored motion field for direct seeking.
Field guided(const Tracking* track, const Layout& layout, const Frame& f, const Lookup& key,
             const Field& prior, unsigned span) {
    Search search(f, key, layout, span);
    vector<unsigned> votes(65536);
    auto& field = search.field;
    for (unsigned t = 0; t < field.count; t++) {
        auto& ids = search.bins[t];
        Vec vector{};
        unsigned flags = 0;
        if (ids.size() >= 4) {
            auto best = search.gains(t, {});
            auto consider = [&](Vec v) {
                if (!v.x && !v.y)
                    return;
                auto score = search.gains(t, v);
                score.first -= span == 16 ? 72 : 64;
                if (score.first > best.first) {
                    best = score;
                    vector = v;
                }
            };
            consider(prior.get(prior.tile(f[ids.front()].p)));
            if (track)
                track->propose(f, ids, key.f, votes, consider);
            flags = best.second;
        }
        field.putVector(t, vector, flags);
    }
    return std::move(field);
}
// WSP4 keeps the original dictionaries, exact addresses and tie patches.
// The field is the only motion side data sent to the player.
Bytes recode(const Layout& l, const Bytes& residual, const Bytes& field, const Bytes& patches,
             Compressor& z, const TrackOptions& opt) {
    Bytes b;
    auto coded = context::encode(residual, l.n, l.split);
    put(b, l.split);
    put(b, coded.size());
    for (auto& table : l.book.table) {
        put(b, table.size());
        for (auto entry : table)
            put(b, entry);
    }
    b.insert(b.end(), field.begin(), field.end());
    for (unsigned k : context::rawLanes) {
        auto start = residual.begin() + k * l.n;
        b.insert(b.end(), start, start + l.n);
    }
    b.insert(b.end(), coded.begin(), coded.end());
    b.insert(b.end(), patches.begin(), patches.end());
    auto packet = z.pack(b, opt.level);
    if (opt.tight) {
        for (int level : {19, 22}) {
            if (level == opt.level || level > ZSTD_maxCLevel())
                continue;
            auto option = z.pack(b, level);
            if (option.size() < packet.size())
                packet = std::move(option);
        }
    }
    return packet;
}
