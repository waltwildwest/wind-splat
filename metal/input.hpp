// SPDX-License-Identifier: MIT
#pragma once
#include "windsplat/codec.hpp"

namespace windsplat {
// Private bridge between the entropy reader and Metal. Not an on-disk format.
// All indices in the dependencies are one-based. A zero link means previous.
struct ComputeSite {
    std::uint32_t xy, shape, pigment, surface, link, reference;
};
struct ComputePatch {
    std::uint32_t to, from;
};
static_assert(sizeof(ComputeSite) == 24 && sizeof(ComputePatch) == 8);
struct ComputeFrame {
    unsigned count, split, patches;
    bool key;
};
class ComputeInput {
    struct Storage;
    Decoder reader;
    std::unique_ptr<Storage> storage;

  public:
    explicit ComputeInput(const std::string& path);
    ~ComputeInput();
    const std::vector<Entry>& index() const { return reader.index(); }
    const Options& options() const { return reader.options(); }
    // Slots must outlive dependent drawings and have room for count sites
    // and count/4 patches. Read the key first when seeking.
    ComputeFrame prepare(unsigned index, ComputeSite* sites, const ComputeSite* anchor,
                         ComputePatch* edits, bool deviceDepth,
                         const std::function<void()>& beforeWrites = {});
};
} // namespace windsplat
