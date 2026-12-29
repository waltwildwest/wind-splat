// SPDX-License-Identifier: MIT
#include "../examples/prefetch.hpp"
#include "windsplat/codec.hpp"
#ifdef WINDSPLAT_TEST_METAL
#include "../metal/stream.hpp"
#endif
#include <algorithm>
#include <chrono>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <limits>
#include <numeric>
#include <random>
#include <sstream>
#include <stdexcept>
#include <unordered_map>
#include <zstd.h>
using namespace std;
using namespace windsplat;
namespace fs = std::filesystem;
namespace {
void expect(bool ok) {
    if (!ok)
        throw logic_error("Test assertion failed");
}
template <class F> void reject(F f) {
    try {
        f();
    } catch (const runtime_error&) {
        return;
    } catch (const out_of_range&) {
        return;
    }
    throw logic_error("Accepted invalid input");
}
struct Scratch {
    fs::path dir;
    Scratch() : dir("test-" + to_string(chrono::steady_clock::now().time_since_epoch().count())) {
        expect(fs::create_directory(dir));
    }
    ~Scratch() {
        error_code ec;
        fs::remove(dir / "test.wsp", ec);
        fs::remove(dir, ec);
    }
    string write(const string& s) {
        auto path = dir / "test.wsp";
        ofstream file(path, ios::binary);
        file.write(s.data(), s.size());
        file.close();
        expect(file.good());
        return path.string();
    }
};
string stream(const Options& o, const vector<Drawing>& v) {
    ostringstream file(ios::binary | ios::out);
    auto stats = encode(file, o, v.size(), [&](unsigned i) { return v.at(i); });
    expect(stats.encoded == file.str().size() && stats.encoded <= stats.intra);
    return file.str();
}
uint32_t get(const string& s, unsigned i) {
    uint32_t a;
    memcpy(&a, s.data() + i, 4);
    return a;
}
void put(string& s, unsigned i, uint32_t a) { memcpy(s.data() + i, &a, 4); }
uint32_t crc(const char* bytes, unsigned n) {
    unsigned value = ~0u;
    for (unsigned i = 0; i < n; ++i) {
        value ^= uint8_t(bytes[i]);
        for (int j = 0; j < 8; ++j)
            value = (value >> 1) ^ ((value & 1) ? 0xedb88320 : 0);
    }
    return ~value;
}
void fix(string& s) {
    put(s, 36, 0);
    put(s, 36, crc(s.data(), 40 + 64 * get(s, 4)));
}
#ifdef WINDSPLAT_TEST_METAL
#include "metal_cases.inc"
#endif
vector<Drawing> ordered(unsigned w) {
    mt19937 rnd(83);
    vector<Drawing> v(15);
    for (unsigned i = 0, t = 12; i < v.size(); ++i) {
        auto& f = v[i];
        f.frame = t;
        f.hold = 1 + i % 3;
        t += f.hold;
        f.cut = i == 5;
        f.lens = {3.5f, 5.4f, -1.f, 1014.f};
        if (i)
            f.records = v[i - 1].records;
        f.records.resize(w * (257 + i % 3));
        if (!i)
            for (auto& b : f.records)
                b = rnd();
        for (int j = 0; j < 14; ++j)
            f.records[rnd() % f.records.size()] = rnd();
    }
    return v;
}
string roundtrip(Scratch& file, Options o, const vector<Drawing>& v, bool registered) {
    auto s = stream(o, v);
    expect(s == stream(o, v));
    Decoder d(file.write(s));
    auto& ix = d.index();
    expect(ix.size() == v.size() && d.options().fps_den == o.fps_den &&
           d.options().stride == o.stride);
    vector<unsigned> p(v.size());
    iota(p.begin(), p.end(), 0);
    shuffle(p.begin(), p.end(), mt19937(42));
    for (auto i : p) {
        const auto& a = v[i];
        auto& e = ix[i];
        expect(e.frame == a.frame && e.hold == a.hold && e.lens == a.lens &&
               e.count * o.stride == a.records.size());
        expect(d.find(e.frame) == i && d.find(e.frame + e.hold - 1) == i);
        expect(e.spatial == registered && ix[e.key].key == e.key && i - e.key < o.group);
        if (a.cut || o.group == 1)
            expect(e.key == i);
        expect(d.decode(i) == a.records);
        expect(d.decode(i) == a.records);
    }
    reject([&]() { d.decode(v.size()); });
    reject([&]() { d.find(ix.back().frame + ix.back().hold); });
    if (ix.front().frame)
        reject([&]() { d.find(ix.front().frame - 1); });
    return s;
}
void corruption(Scratch& file, const string& original) {
    auto bad = [&](string s) {
        auto p = file.write(s);
        reject([&]() {
            Decoder d(p);
            for (unsigned i = 0; i < d.index().size(); ++i)
                d.decode(i);
        });
    };
    for (unsigned i : {0u, 1u, 39u, 40u, 55u, 106u, unsigned(original.size() - 1)})
        bad(original.substr(0, i));
    bad(original + "x");
    for (unsigned i : {0u, 4u, 8u, 15u, 35u, 47u, 86u, 208u, unsigned(original.size() - 1)}) {
        auto s = original;
        s.at(i) ^= 17;
        bad(s);
    }
    // Recompute directory checksums, so these exercise the field validators.
    for (unsigned i : {8u, 12u, 16u, 20u, 28u, 44u, 48u, 52u, 56u, 60u, 64u, 68u, 72u, 76u, 80u,
                       84u, 88u, 104u}) {
        auto s = original;
        put(s, i, i <= 16 ? 0 : UINT32_MAX);
        fix(s);
        bad(s);
    }
    // Corrupt just the anchor. Dependent reads fail even if repeated. A
    // different key still decodes, so a damaged group cannot poison playback.
    auto s = original;
    expect(get(s, 104 + 12) == 0 && get(s, 40 + 5 * 64 + 12) == 5);
    s.at(get(s, 56)) ^= 32;
    Decoder d(file.write(s));
    reject([&]() { d.decode(1); });
    reject([&]() { d.decode(1); });
    expect(!d.decode(5).empty());
}
vector<Drawing> registered() {
    vector<Drawing> frames(3);
    mt19937 rnd(41);
    for (unsigned i = 0; i < 4096; i++) {
        uint8_t p[16] = {};
        for (auto& c : p)
            c = rnd();
        p[8] = 24;
        // ORDER of equal-depth neighbors is intentional. Two fixes at one tie.
        unsigned j = i == 1 ? 2 : i == 2 ? 1 : i;
        unsigned depth = 55000 - i / 8;
        p[4] = depth;
        p[5] = depth >> 8;
        for (int k = 0; k < 3; ++k) {
            auto& f = frames[k];
            f.frame = k;
            unsigned x = 16 * (j % 64 + (k == 1 ? 32 : 0)) + 8, y = 16 * (j / 64) + 8;
            p[0] = x;
            p[1] = x >> 8;
            p[2] = y;
            p[3] = y >> 8;
            f.records.insert(f.records.end(), p, p + 16);
        }
    }
    return frames;
}
// A translated capture with all four cell sizes, coincident outlines,
// duplicate sites, disappearing areas, a hard cut and multiple holds.
vector<Drawing> layers(unsigned n) {
    vector<Drawing> frames;
    unsigned start = 0;
    for (unsigned tick = 0; tick < n; ++tick) {
        Drawing f;
        f.frame = start;
        f.hold = 1 + tick % 3;
        start += f.hold;
        f.cut = tick == 4;
        mt19937 rnd(42);
        for (unsigned i = 0; i < 8192 + tick % 3 * 16; ++i) {
            unsigned k = i < 4096 ? 0 : i < 4608 ? 1 : i < 4736 ? 2 : i < 4768 ? 3 : 4;
            unsigned j = i % 4096;
            if (i == 1)
                j = 0;
            unsigned step = k == 4 ? 1 : 1 << k;
            unsigned x = (step * (j % 64 / step) + 32 * (tick % 2)) * 16 + step * 8;
            unsigned y = step * ((j / 64) / step) * 16 + step * 8;
            unsigned z = 57000 - i;
            uint8_t p[16] = {};
            for (auto& c : p)
                c = rnd();
            p[0] = x;
            p[1] = x >> 8;
            p[2] = y;
            p[3] = y >> 8;
            p[4] = z;
            p[5] = z >> 8;
            p[8] = k == 4 ? 12 : 18 + step;
            p[9] = p[8] - 2;
            p[11] = 7;
            f.records.insert(f.records.end(), p, p + 16);
        }
        frames.emplace_back(std::move(f));
    }
    return frames;
}
void latticeTest(Scratch& file) {
    Options o;
    o.stride = 16;
    o.lattice = o.motion = o.plan = true;
    o.width = 96;
    o.height = 64;
    o.level = 4;
    auto v = layers(7);
    auto s = roundtrip(file, o, v, true);
    expect(s.substr(0, 4) == "WSP3" && get(s, 80) == 2 && get(s, 116) == 0);
    auto stationary = o;
    stationary.motion = false;
    expect(s.size() < stream(stationary, v).size());
    auto plain = o;
    plain.group = 1;
    expect(s.size() < stream(plain, v).size());
    auto tight = o;
    tight.tight = true;
    expect(roundtrip(file, tight, v, true).size() <= s.size());
    // Enumerate every cut mask of a greedy encoder. The planner can
    // win even against the best mask by paying for one expensive middle
    // packet to obtain a better reference for the next drawing.
    auto checkPlan = [&](Options opt) {
        auto sub = vector<Drawing>(v.begin(), v.begin() + 4);
        auto target = stream(opt, sub).size();
        opt.plan = false;
        size_t smallest = SIZE_MAX;
        for (unsigned mask = 0; mask < 8; ++mask) {
            for (unsigned i = 1; i < sub.size(); i++)
                sub[i].cut = mask & (1 << (i - 1));
            smallest = min(smallest, stream(opt, sub).size());
        }
        expect(target <= smallest);
    };
    checkPlan(stationary);
    // With pairs, each packet is a possible group boundary, so a brute
    // force search over all non-touching pair choices is exact.
    auto paired = o;
    paired.group = 2;
    auto sub = vector<Drawing>(v.begin(), v.begin() + 4);
    size_t best = SIZE_MAX;
    for (unsigned mask = 0; mask < 8; ++mask) {
        if (mask & (mask << 1))
            continue;
        for (unsigned i = 1; i < sub.size(); i++)
            sub[i].cut = !(mask & (1 << (i - 1)));
        best = min(best, stream(paired, sub).size());
    }
    for (auto& d : sub)
        d.cut = false;
    expect(stream(paired, sub).size() == best);
    // The second packet must really carry a translated vector, not just
    // a delta against the same pixel.
    string raw(get(s, 132), 0);
    expect(ZSTD_decompress(raw.data(), raw.size(), s.data() + get(s, 120), get(s, 128)) ==
           raw.size());
    unsigned at = 8;
    for (int k = 0; k < 5; k++)
        at += 4 + get(raw, at) * 4;
    bool moved = false;
    for (unsigned i = 0; i < 6; ++i)
        if (raw.at(at + i + 12) && uint8_t(raw.at(at + i)) != 128)
            moved = true;
    expect(moved);
    auto invalid = [&](string packet) {
        // Replace the last packet in a two-drawing file. Recompute all
        // outer checksums so malformed inner sections reach the decoder.
        string bad = s.substr(0, 168);
        put(bad, 4, 2);
        put(bad, 56, 168);
        bad.append(s, get(s, 56), get(s, 64));
        put(bad, 120, bad.size());
        string data(ZSTD_compressBound(packet.size()), 0);
        size_t bytes = ZSTD_compress(data.data(), data.size(), packet.data(), packet.size(), 3);
        expect(!ZSTD_isError(bytes));
        put(bad, 128, bytes);
        put(bad, 132, packet.size());
        put(bad, 140, crc(data.data(), bytes));
        bad.append(data.data(), bytes);
        fix(bad);
        reject([&] {
            Decoder d(file.write(bad));
            d.decode(1);
        });
    };
    for (unsigned pos : {0u, 4u, 8u, 12u}) {
        auto copy = raw;
        put(copy, pos, UINT32_MAX);
        invalid(copy);
    }
    auto illegal = raw;
    illegal[at + 12] = 3;
    invalid(illegal);
    auto code = raw;
    code[at + 18 + 3 * get(s, 112)] = char(255);
    invalid(code);
    auto paint = raw;
    put(paint, 4, 4624);
    paint.erase(at + 18 + 10 * get(s, 112));
    paint.append(4624, 0);
    invalid(paint);
    o.group = 5;
    reject([&]() { stream(o, v); });
    o.group = 2;
    o.level = 9;
    // Exercise high-effort entropy coding on tight, noisy color ranges.
    for (auto& frame : v)
        for (size_t i = 0; i < frame.records.size(); i += 16) {
            auto p = &frame.records[i];
            p[12] = p[12] % 10 + 100;
            p[13] = p[13] % 16 + 100;
            p[14] = p[14] % 7 + 100;
        }
    roundtrip(file, o, v, true);
    // Many shape tuples, then a recognized layer again. No reference
    // may cross a transform change or the explicit cut.
    v[2] = [&] {
        auto d = registered().front();
        d.frame = v[2].frame;
        d.hold = v[2].hold;
        return d;
    }();
    auto hybrid = roundtrip(file, o, v, true);
    expect(get(hybrid, 80 + 2 * 64) == 1 && get(hybrid, 52 + 3 * 64) == 3);
    o.plan = false;
    roundtrip(file, o, v, true);
    o.stride = 32;
    reject([&]() { stream(o, v); });
}
// An independent, synthetic capture. Stable features move 32 pixels
// back and forth, disappear at the boundary, then restart after a cut.
vector<Drawing> motionStudy() {
    vector<Drawing> v;
    for (unsigned j = 0, start = 10; j < 7; ++j) {
        Drawing a;
        a.frame = start;
        a.hold = 1 + j % 3;
        start += a.hold;
        a.cut = j == 4;
        mt19937 gen(756);
        for (unsigned i = 0; i < 192 * 128 + 2000 + 13 * (j % 3); i++) {
            unsigned x = (i % 192 + 32 * (j % 2)) * 16 + 8, y = (i / 192 % 128) * 16 + 8;
            unsigned z = 63000 - i;
            uint8_t p[16] = {};
            p[0] = x;
            p[1] = x >> 8;
            p[2] = y;
            p[3] = y >> 8;
            p[4] = z;
            p[5] = z >> 8;
            p[6] = 127 + gen() % 3;
            p[7] = 127 + gen() % 3;
            p[8] = i >= 192 * 128 ? 12 : 22 + gen() % 3;
            p[9] = 18;
            p[10] = gen() % 24;
            p[11] = 5;
            p[13] = 120 + gen() % 46;
            p[12] = p[13] + gen() % 9;
            p[14] = p[13] - gen() % 7;
            p[15] = 254;
            a.records.insert(a.records.end(), p, p + 16);
        }
        v.emplace_back(std::move(a));
    }
    return v;
}
// Construct a stable scene with singleton leaves, branches, partial edge
// tiles, coincident sites, empty space and interleaved fine contour pixels.
vector<Drawing> forestStudy() {
    vector<Drawing> v(6);
    unsigned tick = 19;
    for (unsigned j = 0; j < v.size(); j++) {
        auto& d = v[j];
        d.frame = tick;
        d.hold = 1 + (j % 3);
        tick += d.hold;
        d.cut = j == 3;
        mt19937 rng(1103 + j / 3);
        auto emit = [&](unsigned x, unsigned y, unsigned width, bool ink) {
            uint8_t rec[16]{};
            unsigned cx = 16 * x + 8 * width, cy = 16 * y + 8 * width;
            unsigned z = 64000 - d.records.size() / 16;
            rec[0] = cx;
            rec[1] = cx >> 8;
            rec[2] = cy;
            rec[3] = cy >> 8;
            rec[4] = z;
            rec[5] = z >> 8;
            rec[6] = 127 + (x / 8) % 2;
            rec[7] = 128;
            rec[8] = ink ? 12 : 21 * width;
            rec[9] = ink ? 12 : 18 * width;
            // Deterministic paint variation forces actual entropy-coded packets.
            unsigned mix = (x + 257 * y + width * 65793u) * 1597334677u;
            mix ^= mix >> 16;
            mix *= 2246822519u;
            rec[10] = ink ? 0 : uint8_t(mix);
            rec[11] = 5;
            rec[13] = 90 + (mix >> 8) % 48;
            rec[12] = rec[13] + (mix >> 16) % 9;
            rec[14] = rec[13] + (mix >> 24) % 7;
            auto shade = (mix * (57 + j * 311)) ^ (mix >> 11);
            rec[13] += shade % 7;
            rec[12] += (shade >> 9) % 5;
            rec[14] += (shade >> 19) % 5;
            if (!ink)
                rec[10] += uint8_t((shade >> 27) % 9);
            rec[15] = ink ? 253 : 254;
            d.records.insert(d.records.end(), rec, rec + 16);
        };
        for (unsigned y = 0; y < 192; y += 8)
            for (unsigned x = 0; x < 224; x += 8) {
                unsigned token = rng();
                if (token % 11 == 0)
                    continue;
                unsigned level = (token >> 8) % 4;
                if (token % 23 == 0 && j % 3 == 1)
                    level = (level + 1) % 4;
                unsigned step = 1u << level;
                for (unsigned dy = 0; dy < 8; dy += step)
                    for (unsigned dx = 0; dx < 8; dx += step) {
                        if (dx && (x + 3 * y + dx + dy) % 29 == 3)
                            continue;
                        emit(x + dx, y + dy, step, false);
                        if ((x + dx + 7 * (y + dy)) % 157 == 0)
                            emit(x + dx, y + dy, step, false);
                    }
            }
        rng.seed(1103 + j / 3);
        for (unsigned y = 0; y < 192; y += 8)
            for (unsigned x = 0; x < 224; x += 8) {
                if (rng() % 11 == 0)
                    continue;
                if (y % 16 == 0 && x % 24 == 0)
                    emit(x + 2, y + 3, 1, true);
            }
        // A refinement in an empty root is not representable by the
        // mask. The last drawing deliberately exercises packet fallback.
        if (j == 5)
            emit(231, 199, 1, true);
    }
    return v;
}
void forestTest(Scratch& file, const fs::path& example) {
    auto v = forestStudy();
    Options o;
    o.stride = 16;
    o.lattice = true;
    o.motion = true;
    o.width = 232;
    o.height = 200;
    o.level = 5;
    o.group = 3;
    auto src = stream(o, v);
    ostringstream middle;
    TrackOptions trackOptions;
    trackOptions.level = 4;
    trackOptions.cuts = {v[3].frame};
    track(middle, file.write(src), trackOptions);
    auto prior = middle.str();
    TreeOptions opt;
    opt.level = 4;
    ostringstream out;
    auto stat = tree(out, file.write(prior), opt);
    auto packed = out.str();
    expect(stat.input == prior.size() && stat.input >= stat.spatial &&
           stat.spatial >= stat.temporal && stat.temporal >= stat.output &&
           stat.output == packed.size());
    expect(stat.trees && stat.duplicates && stat.splits && stat.merges && stat.referenced);
    {
        auto path = file.write(packed);
        Decoder d(path);
        expect(d.version() == 5 && d.index().size() == v.size());
        expect((d.index().back().coding & 4) == 0);
        for (unsigned i : {1, 4, 5, 3, 0, 2, 1, 2, 4, 0}) {
            auto& e = d.index()[i];
            expect(e.bytes <= get(prior, 40 + 64 * i + 24) &&
                   e.key == get(prior, 40 + 64 * i + 12));
            expect(d.find(v[i].frame + v[i].hold - 1) == i);
            expect(d.decode(i) == v[i].records);
        }
        example::Prefetch pages(path);
        for (unsigned i = 0; i < v.size(); i++)
            expect(pages.get(i) == v[i].records);
        reject([&] {
            ostringstream again;
            tree(again, path, opt);
        });
    }
    auto bad = packed;
    put(bad, 84, 13); // a key must never read a key tree
    fix(bad);
    reject([&] { Decoder d(file.write(bad)); });
    bad = packed;
    bad[3] = '4';
    fix(bad);
    reject([&] { Decoder d(file.write(bad)); });
    ostringstream speed;
    auto fastStats = accelerate(speed, file.write(packed), opt);
    auto accelerated = speed.str();
#ifdef WINDSPLAT_TEST_METAL
    metalCases(file, accelerated, v);
#endif
    if (!example.empty())
        fs::copy_file(file.write(accelerated), example);
    expect(fastStats.input == packed.size() && fastStats.output == accelerated.size() &&
           fastStats.tested == stat.trees && fastStats.accelerated > 0);
    {
        auto path = file.write(accelerated);
        Decoder d(path);
        expect(d.version() == 6 && d.index().size() == v.size());
        expect(d.index().back().coding == get(packed, 40 + 64 * (v.size() - 1) + 44));
        for (unsigned i : {1, 4, 5, 3, 0, 2, 1, 2, 4, 0}) {
            auto& e = d.index()[i];
            expect(e.key == get(packed, 40 + 64 * i + 12) && e.lens == v[i].lens);
            expect(d.find(v[i].frame + v[i].hold - 1) == i);
            expect(d.decode(i) == v[i].records);
        }
        example::Prefetch pages(path);
        for (unsigned i = 0; i < v.size(); i++)
            expect(pages.get(i) == v[i].records);
        reject([&] {
            ostringstream again;
            accelerate(again, path, opt);
        });
    }
    bad = accelerated;
    bad[3] = '5';
    fix(bad);
    reject([&] { Decoder d(file.write(bad)); });
    bad = accelerated;
    put(bad, 84, 33); // batch mode without the tree flag
    fix(bad);
    reject([&] { Decoder d(file.write(bad)); });
    auto checkDamage = [&](const string& packed, unsigned flag) {
        unsigned row = 40, k = 0;
        while (k < v.size() && !(get(packed, row + 44) & flag)) {
            ++k;
            row += 64;
        }
        expect(k < v.size());
        auto size = get(packed, row + 24), offset = get(packed, row + 16);
        string data(get(packed, row + 28), 0);
        expect(ZSTD_decompress(data.data(), data.size(), packed.data() + offset, size) ==
               data.size());
        unsigned start = 8;
        for (int j = 0; j < 5; j++)
            start += 4 + 4 * get(data, start);
        if (get(packed, row + 12) != k) {
            unsigned s = get(packed, row + 44) & 2 ? 16 : 32;
            start += 3 * ((o.width + s - 1) / s) * ((o.height + s - 1) / s);
        }
        auto damage = [&](string raw) {
            auto z = string(ZSTD_compressBound(raw.size()), 0);
            size_t len = ZSTD_compress(z.data(), z.size(), raw.data(), raw.size(), 1);
            expect(!ZSTD_isError(len));
            auto modified = packed;
            modified.replace(offset, size, z.data(), len);
            put(modified, row + 24, len);
            put(modified, row + 36, crc(z.data(), len));
            for (unsigned j = k + 1; j < v.size(); j++)
                put(modified, 56 + 64 * j, get(modified, 56 + 64 * j) + len - size);
            fix(modified);
            reject([&] {
                Decoder d(file.write(modified));
                d.decode(k);
            });
        };
        auto corrupt = data;
        put(corrupt, start, 0xffffffffu);
        damage(corrupt);
        corrupt = data;
        corrupt[start + 3 + get(data, start)] ^= 1;
        damage(corrupt);
        corrupt = data;
        put(corrupt, 0, 0);
        damage(corrupt);
        if (flag == 32) {
            // Replace outer CRCs so malformed models reach the batch reader.
            corrupt = data;
            put(corrupt, start + 4, 4097);
            damage(corrupt);
            corrupt = data;
            put(corrupt, start + 4 + get(data, start) - 4, 0);
            damage(corrupt);
            corrupt = data;
            put(corrupt, start, 2302);
            damage(corrupt);
        }
    };
    checkDamage(packed, 4);
    checkDamage(accelerated, 32);
    reject([&] {
        ostringstream other;
        tree(other, file.write(src));
    });
}

void queueTest(Scratch& file) {
    // More than one full lap around the ring. Mixed holds and forced
    // keys. Exceed the byte limit before all eight slots can be filled.
    vector<Drawing> v(13);
    uint32_t tick = 0;
    for (unsigned i = 0; i < v.size(); ++i) {
        auto& d = v[i];
        d.frame = tick;
        d.hold = i % 3 + 1;
        d.cut = i % 3 == 0;
        tick += d.hold;
        d.records.resize(i < 3 ? (11u << 20) : 4096u);
        d.records[0] = uint8_t(i + 1);
        d.records[1] = 254; // deliberately outside the registration grid
        d.records.back() = uint8_t(i);
    }
    Options o;
    o.stride = 16;
    o.lattice = true;
    o.level = 1;
    auto src = stream(o, v);
    ostringstream out;
    track(out, file.write(src));
    string packed = out.str();
    {
        example::Prefetch q(file.write(packed));
        expect(q.stats().workers == 2);
        expect(!q.prefetch(-1) && !q.prime(13) && !q.ready(-1));
        reject([&] { q.get(13); });
        expect(q.prime(0) && q.ready(0) && q.ready(1) && !q.ready(2));
        for (unsigned i = 0; i < v.size(); ++i)
            expect(q.get(i) == v[i].records);
        Bytes page;
        for (int i : {8, 0, 2, 11, 3, 12, 9, 9, 1, 7, 0, 11}) {
            expect(q.prefetch((i + 5) % 13));
            q.get(i, page);
            expect(page == v[i].records);
        }
        expect(q.stats().calls == 25 && q.stats().peak <= 32 * 1024 * 1024);
        expect(q.prefetch(0)); // destroy while workers may still be busy
    }
    {
        auto path = file.write(packed);
        for (unsigned invalid : {0, 3}) {
            try {
                example::Prefetch unexpected(path, invalid);
                throw logic_error("Accepted invalid worker limit");
            } catch (const invalid_argument&) {
                // Worker bounds are checked before launching any background threads.
            }
        }
        example::Prefetch q(path, 1);
        expect(q.stats().workers == 1);
        Bytes page;
        for (unsigned pass = 0; pass < 3; ++pass) {
            expect(q.prime(0));
            for (unsigned i = 0; i < v.size(); ++i) {
                q.get(i, page);
                expect(page == v[i].records);
            }
        }
        expect(q.stats().calls == 3 * int(v.size()) && q.stats().peak <= 32 * 1024 * 1024);
    }
    packed.back() ^= 1;
    {
        example::Prefetch q(file.write(packed));
        expect(!q.prime(12));
        reject([&] { q.get(12); });
        expect(q.get(3) == v[3].records);
    }
}
void tracksTest(Scratch& file) {
    auto v = motionStudy();
    Options o;
    o.width = 224;
    o.height = 128;
    o.lattice = true;
    o.motion = true;
    o.stride = 16;
    o.level = 4;
    auto src = stream(o, v);
    auto path = file.write(src);
    TrackOptions opts;
    opts.level = 6;
    opts.cuts = {v[4].frame};
    unordered_map<uint64_t, TrackPoint> previous;
    unsigned count = 0, stable = 0;
    opts.observe = [&](unsigned tick, const vector<TrackPoint>& points) {
        auto& d = v.at(count);
        expect(tick == d.frame && points.size() * 16 == d.records.size());
        unordered_map<uint64_t, TrackPoint> seen;
        for (auto p : points) {
            expect(seen.emplace(p.id, p).second);
            if (d.cut || !count)
                expect(p.age == 1);
            if (p.age == 1)
                expect((p.id >> 32) == count);
            else {
                auto it = previous.find(p.id);
                expect(it != previous.end() && it->second.age + 1 == p.age);
                if (p.age >= 3 && abs(p.x - it->second.x) == 512 && p.y == it->second.y)
                    ++stable;
            }
        }
        previous.swap(seen);
        ++count;
    };
    ostringstream out(ios::binary | ios::out);
    auto stats = track(out, path, opts);
    expect(count == v.size() && stable > 1000 && stats.longest == 4);
    expect(stats.input == src.size() && stats.input >= stats.control &&
           stats.control >= stats.unlinked && stats.unlinked >= stats.pairwise &&
           stats.pairwise >= stats.output);
    auto packed = out.str();
    expect(stats.output == packed.size() && stats.compact > 0);
    opts.observe = {};
    ostringstream again;
    track(again, path, opts);
    expect(again.str() == packed);
    opts.cuts = {v[1].frame + 1};
    reject([&]() {
        ostringstream o;
        track(o, path, opts);
    });
    {
        Decoder d(file.write(packed));
        expect(d.version() == 4);
        example::Prefetch pages(path);
        expect(pages.prime(0) && pages.stats().workers == 1);
        for (unsigned i = 0; i < v.size(); ++i)
            expect(pages.get(i) == v[i].records);
        expect(pages.prime(1) && pages.get(1) == v[1].records);
        for (unsigned k : {5u, 1u, 6u, 3u, 4u, 0u, 2u, 2u}) {
            expect(d.find(v[k].frame + v[k].hold - 1) == k);
            expect(d.decode(k) == v[k].records);
            expect(d.index()[k].key == get(src, 52 + 64 * k));
        }
    }
    // Tamper with an actual context packet, repairing outer checksums.
    // A truncated table or illegal flag must be rejected independently.
    unsigned row = 40, k = 0;
    while (k < v.size() && !get(packed, row + 44)) {
        ++k;
        row += 64;
    }
    expect(k < v.size());
    auto bad = packed;
    put(bad, row + 44, 4);
    fix(bad);
    reject([&]() { Decoder d(file.write(bad)); });
    auto size = get(packed, row + 24), at = get(packed, row + 16);
    string data(get(packed, row + 28), 0);
    expect(ZSTD_decompress(data.data(), data.size(), packed.data() + at, size) == data.size());
    unsigned start = 8;
    for (unsigned j = 0; j < 5; ++j)
        start += 4 + 4 * get(data, start);
    if (get(packed, row + 12) != k) {
        unsigned span = get(packed, row + 44) == 3 ? 16 : 32;
        start += 3 * ((o.width + span - 1) / span) * ((o.height + span - 1) / span);
    }
    start += 5 * get(packed, row + 8);
    auto invalidate = [&](string raw) {
        string z(ZSTD_compressBound(raw.size()), 0);
        auto len = ZSTD_compress(z.data(), z.size(), raw.data(), raw.size(), 3);
        expect(!ZSTD_isError(len));
        auto damaged = packed;
        damaged.replace(at, size, z.data(), len);
        put(damaged, row + 24, len);
        put(damaged, row + 36, crc(z.data(), len));
        for (unsigned i = k + 1; i < v.size(); ++i)
            put(damaged, 56 + 64 * i, get(damaged, 56 + 64 * i) + len - size);
        fix(damaged);
        reject([&]() {
            Decoder d(file.write(damaged));
            d.decode(k);
        });
    };
    string wrong = data;
    put(wrong, start, UINT32_MAX);
    invalidate(wrong);
    wrong = data;
    put(wrong, 4, UINT32_MAX);
    invalidate(wrong);
    wrong = data;
    put(wrong, start + get(data, 4) - 4, 0);
    invalidate(wrong);
    // Small, mixed streams preserve nonlattice packets. Verify a genuine
    // reset after an opaque drawing, and no expansion on fallback.
    auto mix = layers(5);
    mix[2].records[0] = 1; // no valid registered center
    auto small = stream(o, mix);
    ostringstream result;
    opts.cuts = {};
    auto other = track(result, file.write(small), opts);
    expect(other.output <= small.size());
    Decoder reader(file.write(result.str()));
    for (unsigned j = 0; j < mix.size(); ++j)
        expect(reader.decode(j) == mix[j].records);
    reject([&]() {
        ostringstream twice;
        track(twice, (file.dir / "test.wsp").string(), opts);
    });
}
} // namespace
int main(int argc, char** argv) try {
    if (argc != 1 && (argc != 3 || std::string(argv[1]) != "--save-wsp6"))
        throw std::invalid_argument("Usage: roundtrip [--save-wsp6 NEW_PATH]");
    Scratch scratch;
    latticeTest(scratch);
    tracksTest(scratch);
    forestTest(scratch, argc == 3 ? fs::path(argv[2]) : fs::path{});
    queueTest(scratch);
    Options o;
    o.fps_num = 30000;
    o.fps_den = 1001;
    // Exercise boundary packet sizes, including the word-transform cutoff,
    // leading and trailing spawns, repeated drawings and opaque bit patterns.
    mt19937 random(79);
    for (unsigned width : {16u, 32u}) {
        Options p = o;
        p.stride = width;
        vector<Drawing> input;
        for (unsigned n : {1u, 31u, 32u, 33u, 57u, 512u, 513u, 1u}) {
            Drawing frame;
            frame.frame = input.size();
            frame.records.resize(width * n);
            for (auto& b : frame.records)
                b = random();
            frame.records[0] = 255; // force the generic transform
            input.push_back(frame);
            frame.frame++;
            input.push_back(frame);
        }
        roundtrip(scratch, p, input, false);
    }
    auto a = ordered(32);
    auto s = roundtrip(scratch, o, a, false);
    corruption(scratch, s);
    o.group = 1;
    roundtrip(scratch, o, a, false);
    o.group = 5;
    o.stride = 16;
    roundtrip(scratch, o, ordered(16), false);
    o.width = 96;
    o.height = 64;
    o.motion = true;
    auto b = registered();
    auto grid = roundtrip(scratch, o, b, true);
    auto raw = get(grid, 104 + 28);
    Bytes data(raw);
    expect(ZSTD_decompress(data.data(), raw, grid.data() + get(grid, 104 + 16),
                           get(grid, 104 + 24)) == raw);
    expect(data.at(2) & 1); // Moving pattern actually chose motion compensation.
    o.motion = false;
    roundtrip(scratch, o, b, true);
    o.width = o.height = 4096;
    roundtrip(scratch, o, b, false);
    for (unsigned k = 0; k < 10; ++k) {
        auto bad = o;
        auto v = b;
        switch (k) {
        case 0:
            bad.group = 0;
            break;
        case 1:
            bad.stride = 17;
            break;
        case 2:
            bad.width = 0;
            break;
        case 3:
            v[1].frame = 30;
            break;
        case 4:
            v[0].records.clear();
            break;
        case 5:
            v[0].hold = 0;
            break;
        case 6:
            v[1].records.pop_back();
            break;
        case 7:
            v.clear();
            break;
        case 8:
            v[0].lens[0] = numeric_limits<float>::infinity();
            break;
        case 9:
            v[0].frame = UINT32_MAX;
            break;
        }
        reject([&]() { stream(bad, v); });
    }
    cout << "PASS interleaved trees, split and merge, page reuse, prefetch, tracks, ordered, "
            "spatial, lattice, planner, motion, holds, cuts, exact order, seeks, corruption, "
            "limits\n";
} catch (const exception& e) {
    cerr << e.what() << "\n";
    return 1;
}
