// SPDX-License-Identifier: MIT
FastStats accelerate(ostream& out, const string& path, const TreeOptions& opt) {
    Decoder d(path);
    check(d.version() == 5 && opt.level >= 1 && opt.level <= 19,
          "Accelerate requires WSP5 and level 1..19");
    auto toc = d.index();
    auto& src = *d.state;
    FastStats stats;
    stats.input = stats.output = header + toc.size() * row;
    Bytes blank(stats.output);
    check(bool(out.write((const char*)blank.data(), blank.size())), "Cannot reserve index");
    Grid grid(d.options());
    Compressor z;
    using Tree = lattice::forest::Map;
    unique_ptr<Tree> prior;
    for (unsigned i = 0; i < toc.size(); i++) {
        auto& e = toc[i];
        d.decode(i);
        auto& f = e.key == i ? src.anchor.sites : src.working.sites;
        const auto& raw = src.raw;
        const unsigned n = e.count;
        if (e.key == i) {
            prior.reset();
            if (e.lattice) {
                auto key = make_unique<Tree>(grid);
                unsigned bound = word(raw.data());
                if (key->build(f, bound)) {
                    key->mark(f, bound);
                    prior = std::move(key);
                }
            }
        }
        Bytes best = src.packet;
        if (e.coding & 4) {
            ++stats.tested;
            unsigned split = word(raw.data());
            size_t at = 8;
            for (int j = 0; j < 5; j++)
                at += 4 + 4 * word(raw.data() + at);
            lattice::Field field(grid, e.coding & 2 ? 16 : 32);
            if (e.key != i) {
                memcpy(field.data.data(), raw.data() + at, field.data.size());
                at += field.data.size();
            }
            auto size = word(raw.data() + at);
            auto old = raw.data() + at + 4;
            auto data = old + size;
            auto color = data + 2 * n;
            auto end = color + word(raw.data() + 4);
            auto base = e.coding & ~8u;
            Bytes residual(lattice::planes * n);
            lattice::forest::Walker r(grid, field, e.coding & 8 ? prior.get() : nullptr, nullptr,
                                      residual.data(), n, split);
            r.decode(old, size);
            memcpy(residual.data() + n * 4, data, n);
            memcpy(residual.data() + n * 6, data + n, n);
            if (e.coding & 16)
                lattice::context::decode<true>(color, end - color, residual.data(), n, split);
            else
                lattice::context::decode(color, end - color, residual.data(), n, split);
            auto tuned = (e.coding & 16) ? lattice::context::encode<true>(residual, n, split, true)
                                         : lattice::context::encode(residual, n, split, true);
            Bytes fast;
            unsigned code = 0;
            auto tryPacket = [&](const Tree* key) {
                lattice::forest::Walker current(grid, field, key, &f, nullptr, n, split);
                auto tree = current.encode<lattice::forest::Batch>();
                if (tree.empty() || tree.size() > 3 * n)
                    return;
                Bytes b(raw.begin(), raw.begin() + at);
                set(b, 4, tuned.size());
                put(b, tree.size());
                b.insert(b.end(), tree.begin(), tree.end());
                b.insert(b.end(), data, color);
                b.insert(b.end(), tuned.begin(), tuned.end());
                b.insert(b.end(), end, raw.data() + raw.size());
                auto attempt = [&](int level) {
                    auto pack = z.pack(b, level);
                    if (fast.empty() || pack.size() < fast.size()) {
                        fast = std::move(pack);
                        code = base | 32 | (key ? 8 : 0);
                    }
                };
                attempt(opt.level);
                if (opt.tight)
                    for (int level : {19, 22})
                        if (level != opt.level && level <= ZSTD_maxCLevel())
                            attempt(level);
            };
            tryPacket(nullptr);
            if (prior && e.key != i)
                tryPacket(prior.get());
            if (!fast.empty()) {
                best = std::move(fast);
                e.coding = code;
                stats.accelerated++;
            }
        }
        stats.input += e.bytes;
        e.offset = stats.output;
        e.bytes = best.size();
        e.raw = ZSTD_getFrameContentSize(best.data(), best.size());
        e.packet_crc = checksum(best.data(), best.size());
        stats.output += e.bytes;
        check(bool(out.write((const char*)best.data(), best.size())), "Cannot write packet");
    }
    auto index = directory(d.options(), toc, true, true, true);
    out.seekp(0);
    out.write((const char*)index.data(), index.size());
    out.seekp(stats.output);
    out.flush();
    check(out.good(), "Cannot write directory");
    return stats;
}
