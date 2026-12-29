// SPDX-License-Identifier: MIT
#pragma once
#include <array>
#include <cstdint>
#include <functional>
#include <iosfwd>
#include <memory>
#include <string>
#include <vector>

namespace windsplat {
using Bytes = std::vector<std::uint8_t>;
struct Options {
    unsigned stride = 32; // 16 (registered) or 32 (ordered records)
    unsigned fps_num = 24, fps_den = 1;
    unsigned width = 1920, height = 1080; // registration grid for the 16-byte profile
    unsigned group = 4; // 1 forces independent frames, up to 64, all deltas reference the anchor
    int level = 9;
    bool motion = false;  // optional 32x32 search for registered animation
    bool tight = false;   // final offline compression sweep on chosen packets
    bool plan = false;    // encoder only, optimize short one-hop groups
    bool lattice = false; // WSP3, registered 16-byte input only
};
struct Timing {
    std::uint32_t frame = 0, hold = 1;
    std::array<float, 4> lens{};
};
struct Drawing : Timing {
    Bytes records;
    bool cut = false;
};
struct Entry : Timing {
    std::uint32_t count = 0, key = 0, bytes = 0;
    std::uint64_t offset = 0;
    std::uint32_t raw = 0, crc = 0, packet_crc = 0;
    bool spatial = false, lattice = false;
    unsigned coding = 0; // WSP4 through WSP6 packet flags, see docs/Format.md
};
struct Stats {
    std::uint64_t records = 0, uncompressed = 0, intra = 0, encoded = 0;
    unsigned keys = 0, spatial = 0;
};
// Streaming input. The callback supplies contiguous drawings in order.
// Errors throw. The output stream must be seekable and initially empty.
Stats encode(std::ostream& out, const Options& options, unsigned count,
             const std::function<Drawing(unsigned)>& source);
struct TrackPoint {
    uint64_t id;   // (birth drawing index << 32) | birth site in sorted order
    unsigned age;  // consecutive drawings, including this drawing
    uint16_t x, y; // capture center in sixteenths of a pixel
};
struct TrackOptions {
    int level = 16;
    bool tight = false;
    // Optional audit in sorted site order. Borrowed for this call only.
    std::function<void(unsigned, const std::vector<TrackPoint>&)> observe;
    std::vector<uint32_t> cuts; // absolute ticks of independent drawings
};
struct TrackStats {
    uint64_t input = 0, control = 0, unlinked = 0, pairwise = 0, output = 0;
    uint64_t links = 0, continued = 0, displaced = 0;
    unsigned longest = 0, uses = 0, fine = 0, compact = 0;
};
// Offline WSP3 lattice optimizer. Reuses the original one-hop key schedule.
// control measures the same entropy trials with the input vector fields.
TrackStats track(std::ostream& out, const std::string& input, const TrackOptions& options = {});
struct TreeOptions {
    int level = 16;
    bool tight = false;
};
struct TreeStats {
    uint64_t input = 0, spatial = 0, temporal = 0, output = 0;
    uint64_t splits = 0, merges = 0, duplicates = 0;
    unsigned tested = 0, trees = 0, referenced = 0, detail = 0;
};
// WSP4 to WSP5. Keep any old packet that wins on complete byte cost.
// Split and merge counts are observations on tested motion-aligned pairs.
TreeStats tree(std::ostream& out, const std::string& input, const TreeOptions& options = {});
struct FastStats {
    uint64_t input = 0, output = 0;
    unsigned tested = 0, accelerated = 0;
};
// Repack a WSP5 stream. The original key schedule, timeline and records remain exact.
FastStats accelerate(std::ostream& out, const std::string& input, const TreeOptions& options = {});
class Decoder {
    friend class ComputeInput;
    friend FastStats accelerate(std::ostream&, const std::string&, const TreeOptions&);
    friend TreeStats tree(std::ostream&, const std::string&, const TreeOptions&);
    friend TrackStats track(std::ostream&, const std::string&, const TrackOptions&);
    struct State;
    std::unique_ptr<State> state;

  public:
    explicit Decoder(const std::string& path);
    ~Decoder();
    unsigned version() const;
    const Options& options() const;
    const std::vector<Entry>& index() const;
    unsigned find(std::uint32_t tick) const; // absolute timeline tick, includes holds
    // One decoder per playback thread. References expire at next decode.
    const Bytes& decode(unsigned index);
#ifdef WINDSPLAT_INSPECT
    // Decode and return predicted RGB + color source per site in drawing order.
    // The span is empty for non-lattice packets. Lifetime is the same as decode().
    const Bytes& inspect(unsigned index);
#endif
};
} // namespace windsplat
