// SPDX-License-Identifier: MIT
#pragma once
#include "windsplat/codec.hpp"

namespace windsplat {
struct MetalTimings {
    double prepareMs = 0, submitMs = 0, cpuMs = 0, deviceMs = 0, wallMs = 0;
    unsigned executions = 0;
};
struct MetalBudget {
    uint64_t inputs = 0, scratch = 0, surfaces = 0;
    unsigned slots = 0;
    uint64_t targetTicks = 0;
};
// One producer, fixed-size output ring. The consumer must retire a
// surface before giving its slot back. No texture readback during playback.
class MetalDecoder {
    struct Impl;
    std::unique_ptr<Impl> impl;

  public:
    // Zero slots sizes the output ring for 1.75 s of authored timeline,
    // within a fixed memory ceiling. Other values use the requested count.
    MetalDecoder(const std::string& path, const std::string& kernelPath, unsigned slots,
                 bool deviceDepth = true);
    ~MetalDecoder();
    const std::vector<Entry>& index() const;
    unsigned height() const;
    MetalBudget budget() const;
    // Opaque, borrowed IOSurfaceRef for a 2048-wide BGRA8 texture.
    void* surface(unsigned slot) const;
    // Returns only when the GPU finished, including the decoded CRC check.
    // The worker can do this several drawings ahead of the display thread.
    MetalTimings decode(unsigned index, unsigned slot);
    // Pipeline the next CPU packet with the previous GPU pass. Callbacks
    // run on the producer thread inside submit/drain. Drain before reuse.
    using Completion = std::function<void(const MetalTimings&)>;
    void submit(unsigned index, unsigned slot, Completion completed);
    void drain();
    bool pending() const;
    // Verification only. RGBA bytes, including row padding.
    Bytes readback(unsigned slot) const;
};
} // namespace windsplat
