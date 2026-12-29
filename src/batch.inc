// SPDX-License-Identifier: MIT
// A static binary rANS model for the same reversible traversal. Eight states
// break the arithmetic dependency between consecutive decisions.
// The last contour index is 816 + 4*32 + 7*4 + 3 + 160.
constexpr unsigned decisions = 1136;
template <bool Read> struct Batch {
    uint32_t state[8];
    uint16_t cut[decisions]{};
    const uint8_t* src = nullptr;
    size_t pos = 0;
    unsigned cursor = 0;
    vector<uint16_t> tokens;
    Bytes data;
    Batch(const uint8_t* p = nullptr, size_t length = 0) : src(p) {
        for (auto& x : state)
            x = paint::lower;
        if constexpr (Read) {
            check(length >= sizeof(cut) + sizeof(state) && !(length & 1), "Short batch");
            pos = length - sizeof(state);
            memcpy(cut, p, sizeof(cut));
            memcpy(state, p + pos, sizeof(state));
            for (auto x : cut)
                check(x <= paint::total, "Bad split frequency");
            for (auto x : state)
                check(x >= paint::lower, "Bad batch state");
        }
    }
    WSP_HOT bool bit(unsigned index, bool v) {
        if constexpr (!Read) {
            tokens.push_back(index * 2 + v);
            return v;
        } else {
            unsigned w = cut[index];
            auto& x = state[cursor++ & 7];
            // Deterministic splits advance the lane cursor but cannot
            // change the state or consume a refill word.
            if ((w & (paint::total - 1)) == 0)
                return w != 0;
            auto r = x & (paint::total - 1);
            bool yes = r < w;
            x = (x >> paint::bits) * (yes ? w : paint::total - w) + r - (yes ? 0 : w);
            uint16_t peek;
            memcpy(&peek, src + pos - 2, 2);
            pos -= 2 * (x < paint::lower);
            check(pos >= sizeof(cut), "Short batch");
            x = x < paint::lower ? ((x << 16) | peek) : x;
            return yes;
        }
    }
    void finish() {
        if constexpr (Read) {
            check(pos == sizeof(cut), "Long batch");
            for (auto x : state)
                check(x == paint::lower, "Bad batch tail");
        } else {
            array<unsigned, 2 * decisions> freq{};
            for (auto tok : tokens)
                ++freq[tok];
            for (unsigned j = 0; j < decisions; j++) {
                unsigned b = freq[2 * j], a = freq[2 * j + 1];
                cut[j] = !a ? 0
                         : !b
                             ? paint::total
                             : clamp(unsigned((uint64_t(a) * paint::total + (a + b) / 2) / (a + b)),
                                     1u, paint::total - 1);
            }
            data.resize(sizeof(cut));
            memcpy(data.data(), cut, sizeof(cut));
            for (size_t i = tokens.size(); i-- > 0;) {
                unsigned p = cut[tokens[i] >> 1], v = tokens[i] & 1;
                unsigned width = v ? p : paint::total - p;
                auto& x = state[i & 7];
                if ((x >> (32 - paint::bits)) >= width) {
                    paint::append16(data, x);
                    x >>= 16;
                }
                x = ((x / width) << paint::bits) + x % width + (v ? 0 : p);
            }
            for (auto x : state)
                put(data, x);
        }
    }
};
