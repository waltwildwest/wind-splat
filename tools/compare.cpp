// SPDX-License-Identifier: MIT
// Compare lossless representations of exactly the same drawing records.
// Generic codecs get free packet boundaries, timing, camera data and counts.
// Build with CMake, then run wsp-compare path/to/file.wsp EFFORT [--whole] [--temporal].
#include "windsplat/codec.hpp"
#include <algorithm>
#include <array>
#include <cstdint>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string>
#include <zstd.h>

namespace {
using windsplat::Bytes;
using Size = std::uint64_t;
struct Block {
    Bytes compressed, restored;
    Size round_trip(const Bytes& bytes, int level) {
        compressed.resize(ZSTD_compressBound(bytes.size()));
        auto n =
            ZSTD_compress(compressed.data(), compressed.size(), bytes.data(), bytes.size(), level);
        if (ZSTD_isError(n))
            throw std::runtime_error(ZSTD_getErrorName(n));
        restored.resize(bytes.size());
        auto m = ZSTD_decompress(restored.data(), restored.size(), compressed.data(), n);
        if (ZSTD_isError(m))
            throw std::runtime_error(ZSTD_getErrorName(m));
        if (m != bytes.size() || restored != bytes)
            throw std::runtime_error("Zstd round trip failed");
        return n;
    }
};

// Deinterleave each record byte into its own plane. Optionally difference
// within each plane. All arithmetic wraps modulo 256.
Bytes shuffle(const Bytes& src, unsigned stride, bool diff) {
    Bytes dst(src.size());
    auto count = src.size() / stride;
    for (unsigned b = 0; b < stride; ++b) {
        std::uint8_t prev = 0;
        for (std::size_t j = 0; j < count; ++j) {
            auto x = src[j * stride + b];
            dst[b * count + j] = static_cast<std::uint8_t>(x - prev);
            if (diff)
                prev = x;
        }
    }
    return dst;
}

void check(const Bytes& data, unsigned stride, bool diff, const Bytes& src) {
    auto count = src.size() / stride;
    for (unsigned b = 0; b < stride; ++b) {
        std::uint8_t prev = 0;
        for (std::size_t j = 0; j < count; ++j) {
            auto x = static_cast<std::uint8_t>(data[b * count + j] + prev);
            if (src[j * stride + b] != x)
                throw std::runtime_error("Shuffle round trip failed");
            if (diff)
                prev = x;
        }
    }
}

// Same key schedule and random access as the input stream. Pair sites by
// index, try two simple key residuals, then restore every byte. The baseline
// even gets the winning per-drawing method selector for free.
struct Temporal {
    Bytes anchor;
    std::size_t key = 0;
    std::array<Size, 2> totals{};
    Size best = 0, independent = 0;
    unsigned deltas = 0, selected = 0;

    void add(Block& z, const Bytes& source, unsigned stride, int level, std::size_t index,
             std::size_t reference, const std::array<Size, 3>& direct) {
        Size plain = *std::min_element(direct.begin(), direct.end());
        independent += plain;
        if (reference == index) {
            key = index;
            anchor = source;
            for (auto& cost : totals)
                cost += direct[1]; // Shuffled key for both fixed predictors.
            best += plain;
            return;
        }
        if (key != reference || anchor.empty())
            throw std::runtime_error("Unexpected temporal reference");
        ++deltas;
        Size winner = plain;
        const auto shared = std::min(source.size(), anchor.size());
        for (unsigned mode = 0; mode < 2; ++mode) {
            Bytes residual = source;
            for (std::size_t j = 0; j < shared; ++j)
                residual[j] = static_cast<std::uint8_t>(mode ? (source[j] ^ anchor[j])
                                                             : (source[j] - anchor[j]));
            const Size cost = z.round_trip(shuffle(residual, stride, false), level);
            // Invert straight from the decompressed planes. Extra sites
            // beyond the key's count predict zero and keep their own bytes.
            const auto count = source.size() / stride;
            for (std::size_t j = 0; j < source.size(); ++j) {
                auto v = z.restored[j % stride * count + j / stride];
                auto base = j < shared ? anchor[j] : 0;
                auto exact = static_cast<std::uint8_t>(mode ? (v ^ base) : (v + base));
                if (exact != source[j])
                    throw std::runtime_error("Temporal round trip failed");
            }
            totals[mode] += cost;
            winner = std::min(winner, cost);
        }
        selected += winner < plain;
        best += winner;
    }
};

int run(const std::string& file, int level, bool whole, bool temporal) {
    windsplat::Decoder decoder(file);
    auto stride = decoder.options().stride;
    Size raw = 0;
    std::array<Size, 3> independent{}, contiguous{};
    for (const auto& e : decoder.index())
        raw += Size(e.count) * stride;
    // Limit peak RAM on user input. The standard mode only stores a drawing.
    if (whole && raw > 256u * 1024u * 1024u)
        throw std::runtime_error("Over 256 MiB of records. Omit --whole for bounded memory.");
    std::ifstream stream(file, std::ios::binary | std::ios::ate);
    if (!stream || stream.tellg() < 0)
        throw std::runtime_error("Cannot measure stream");
    std::cout << "WSP" << decoder.version() << "   " << decoder.index().size()
              << " drawings   stride " << stride << "   Zstd " << ZSTD_versionString()
              << "   level " << level << '\n'
              << "raw_bytes " << raw << '\n'
              << "wsp_bytes " << stream.tellg() << std::endl;
    Block z;
    Temporal control;
    Bytes joined;
    if (whole)
        joined.reserve(static_cast<std::size_t>(raw));
    for (unsigned i = 0; i < decoder.index().size(); ++i) {
        const Bytes& src = decoder.decode(i);
        std::array<Size, 3> direct{};
        direct[0] = z.round_trip(src, level);
        for (unsigned k = 1; k <= 2; ++k) {
            direct[k] = z.round_trip(shuffle(src, stride, k == 2), level);
            check(z.restored, stride, k == 2, src);
        }
        for (unsigned k = 0; k < 3; ++k)
            independent[k] += direct[k];
        if (temporal)
            control.add(z, src, stride, level, i, decoder.index()[i].key, direct);
        if (whole)
            joined.insert(joined.end(), src.begin(), src.end());
    }
    constexpr const char* names[] = {"zstd", "shuffle_zstd", "delta_shuffle_zstd"};
    for (unsigned k = 0; k < 3; ++k)
        std::cout << names[k] << "_per_drawing " << independent[k] << std::endl;
    if (whole) {
        if (joined.size() != raw)
            throw std::runtime_error("Unexpected byte count");
        contiguous[0] = z.round_trip(joined, level);
        for (unsigned k = 1; k <= 2; ++k) {
            contiguous[k] = z.round_trip(shuffle(joined, stride, k == 2), level);
            check(z.restored, stride, k == 2, joined);
        }
        for (unsigned k = 0; k < 3; ++k)
            std::cout << names[k] << "_whole " << contiguous[k] << '\n';
    }
    if (temporal) {
        std::cout << "key_delta_shuffle_zstd " << control.totals[0] << '\n'
                  << "key_xor_shuffle_zstd " << control.totals[1] << '\n'
                  << "best_independent_per_drawing " << control.independent << '\n'
                  << "best_including_key_per_drawing " << control.best << '\n'
                  << "preferred_key " << control.selected << " of " << control.deltas
                  << " deltas\n";
    }
    std::cout << "All baseline transforms round-tripped exactly.\n";
    return 0;
}
} // namespace

int main(int argc, char** argv) {
    try {
        const char* usage = "Usage: wsp-compare FILE.wsp LEVEL [--whole] [--temporal]";
        if (argc < 3 || argc > 5)
            throw std::runtime_error(usage);
        bool whole = false, temporal = false;
        for (int i = 3; i < argc; ++i) {
            if (!whole && std::string(argv[i]) == "--whole")
                whole = true;
            else if (!temporal && std::string(argv[i]) == "--temporal")
                temporal = true;
            else
                throw std::runtime_error(usage);
        }
        std::size_t used = 0;
        auto level = std::stoi(argv[2], &used);
        if (argv[2][used] || level < 1 || level > ZSTD_maxCLevel())
            throw std::runtime_error("Supply a supported positive Zstandard level");
        return run(argv[1], level, whole, temporal);
    } catch (const std::exception& err) {
        std::cerr << err.what() << '\n';
        return 1;
    }
}
