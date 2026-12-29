// SPDX-License-Identifier: MIT
// Included in the optional Metal build of the codec round-trip suite.
static constexpr auto kernelFile = "reconstruct.metal";
void compareMetal(MetalDecoder& decoder, unsigned slot, const Bytes& expected) {
    auto bytes = decoder.readback(slot);
    expect(bytes.size() >= expected.size());
    expect(equal(expected.begin(), expected.end(), bytes.begin()));
    expect(all_of(bytes.begin() + expected.size(), bytes.end(), [](uint8_t b) { return b == 0; }));
}
// Independent raw lattice fixture. All depths tie, including boundaries
// between threadgroups. Eight groups in reverse order exercise the high bits.
// Patching the first record twice must select the second source.
string rawRegistered(unsigned n, bool ink) {
    string raw(28 + 8 * 4 + 13 * n, '\0');
    put(raw, 0, ink ? 0 : n);
    put(raw, ink ? 24 : 8, 8);
    unsigned major = ink ? 12 : 25;
    for (unsigned k = 0; k < 8; k++)
        put(raw, (ink ? 28 : 12) + 4 * k, k | (major << 8) | (16u << 16) | (5u << 24));
    constexpr unsigned start = 60;
    string bytes(n * 16, '\0');
    auto position = [&](unsigned i) {
        if (ink)
            return (16 * (i % 1024) + 8) | ((16 * (i / 1024) + 8) << 16);
        unsigned x = ((i / 64) % 128) * 8 + (i & 1) + ((i >> 1) & 2) + ((i >> 2) & 4);
        unsigned y = (i / (64 * 128)) * 8 + ((i >> 1) & 1) + ((i >> 2) & 2) + ((i >> 3) & 4);
        return (16 * x + 8) | ((16 * y + 8) << 16);
    };
    auto emit = [&](unsigned dst, unsigned from) {
        put(bytes, 16 * dst, position(from));
        put(bytes, 16 * dst + 4, 4242u | (128u << 16) | (128u << 24));
        put(bytes, 16 * dst + 8, major | (16u << 8) | (5u << 24));
        put(bytes, 16 * dst + 12, (from & 255u) << 24);
    };
    unsigned at = 0;
    for (int group = 7; group >= 0; group--)
        for (unsigned j = unsigned(group); j < n; j += 8) {
            raw[start + 3 * n + j] = char(7 - group);
            raw[start + 4 * n + j] = char(j & 255);
            emit(at++, j);
        }
    // First slope prediction uses the origin, dx = dy = -128 in the
    // signed domain, so (8*-128+8*-128)*3/50 truncates to -122.
    const auto dz = 2 * (4242 + 122);
    raw[start + 5 * n] = char(dz & 255);
    raw[start + 6 * n] = char(dz >> 8);
    raw[start + 7 * n] = char(128);
    raw[start + 8 * n] = char(128);
    if (n >= 8) {
        size_t offset = raw.size();
        raw.resize(offset + 16, 0);
        put(raw, offset + 4, 1);
        put(raw, offset + 12, n - 1);
        emit(0, n - 1);
    }
    string compressed(ZSTD_compressBound(raw.size()), '\0');
    size_t used = ZSTD_compress(compressed.data(), compressed.size(), raw.data(), raw.size(), 1);
    expect(!ZSTD_isError(used));
    compressed.resize(used);
    string out(104, '\0');
    memcpy(out.data(), "WSP6", 4);
    put(out, 4, 1);
    put(out, 8, 16);
    put(out, 12, 24);
    put(out, 16, 1);
    put(out, 20, 1024);
    put(out, 24, 1024);
    put(out, 28, 1);
    put(out, 44, 1);
    put(out, 48, n);
    put(out, 56, 104);
    put(out, 64, unsigned(used));
    put(out, 68, unsigned(raw.size()));
    put(out, 72, crc(bytes.data(), unsigned(bytes.size())));
    put(out, 76, crc(compressed.data(), unsigned(used)));
    put(out, 80, 2);
    fix(out);
    return out + compressed;
}
void metalCases(Scratch& file, const string& accelerated, const vector<Drawing>& v) {
    auto path = file.write(accelerated);
    for (bool scan : {false, true}) {
        MetalDecoder m(path, kernelFile, 3, scan);
        for (auto i : {1u, 4u, 5u, 3u, 0u, 2u, 1u, 2u, 4u, 0u}) {
            auto s = i % 3;
            auto t = m.decode(i, s);
            expect(t.executions >= 1 && t.executions <= 2);
            compareMetal(m, s, v[i].records);
        }
        unsigned completed = 0;
        for (unsigned i = 0; i < v.size(); i++) {
            unsigned slot = i % 3;
            m.submit(i, slot, [&, i, slot](const MetalTimings& t) {
                expect(t.executions == 1 && i == completed++);
                compareMetal(m, slot, v[i].records);
            });
        }
        m.drain();
        expect(!m.pending() && completed == v.size());
    }
    auto leaseError = [](auto fn, const string& message) {
        try {
            fn();
        } catch (const logic_error& e) {
            expect(e.what() == message);
            return;
        }
        throw logic_error("Accepted invalid lease operation");
    };
    for (unsigned depth : {0u, 1u, 4u}) {
        MetalStream s(path, kernelFile, depth, true, true, false);
        auto b = s.budget();
        expect(depth ? b.slots == depth + 2 : b.slots == v.size() + 2);
        expect(depth ? b.targetTicks == 0 : b.targetTicks == 42);
        expect(b.surfaces <= (112u << 20));
        reject([&] { s.take(-1); });
        reject([&] { s.prefetch(int(v.size())); });
        auto preview = s.take(2, true);
        s.release(preview);
        leaseError([&] { s.release(preview); }, "Invalid surface release");
        s.prefetch(0, true);
        auto first = s.take(0);
        auto second = s.take(1);
        expect(first != second);
        // A backward seek with both leases held must still be able to
        // fill the window. Further consumption requires retiring a copy.
        s.prefetch(0, true);
        leaseError([&] { s.take(0); }, "Release a surface before acquiring a third lease");
        s.release(second);
        auto again = s.take(0);
        expect(first != again);
        s.release(first);
        s.release(again);
        s.prefetch(0, true);
        for (unsigned j = 0; j < v.size(); j++) {
            auto slot = s.take(j);
            s.release(slot);
        }
        for (unsigned j : {2u, 5u, 0u, 3u, 2u, 4u}) {
            s.prefetch(j);
            auto slot = s.take(j);
            s.release(slot);
        }
    }
    // Already compressed packets and the new producer both reject corruption.
    auto bad = accelerated;
    bad.back() ^= 1;
    reject([&] {
        MetalDecoder m(file.write(bad), kernelFile, 1);
        m.decode(unsigned(v.size() - 1), 0);
    });
    bad = accelerated;
    // A valid directory and compressed-packet CRC cannot substitute for
    // the checksum of the reconstructed drawing.
    put(bad, 72, get(bad, 72) ^ 1u);
    fix(bad);
    reject([&] {
        MetalDecoder m(file.write(bad), kernelFile, 1);
        m.decode(0, 0);
    });
    reject([&] {
        MetalStream s(file.write(bad), kernelFile, 2, true);
        s.prefetch(0, true);
    });
    for (auto n :
         {1u, 7u, 8u, 255u, 256u, 257u, 511u, 512u, 513u, 65535u, 65536u, 65537u, 1048576u}) {
        auto raw = rawRegistered(n, (n & 1) != 0);
        auto current = file.write(raw);
        Decoder reference(current);
        MetalDecoder m(current, kernelFile, 1);
        m.decode(0, 0);
        compareMetal(m, 0, reference.decode(0));
    }
    cout << "PASS Metal scan boundaries through 1048576, equal-depth order, patch precedence, "
            "both CRC guards, seeks, overlap and queue leases\n";
}
