// SPDX-License-Identifier: MIT
// Split the noisier residuals into integer probability models. Every
// selector depends on a previously decoded lane, never a private track ID.
namespace context {
constexpr unsigned lanes[] = {3, 5, 7, 8, 9, 11, 10, 12};
constexpr unsigned rawLanes[] = {0, 1, 2, 4, 6};
constexpr unsigned banks = 41;
constexpr unsigned minimum = 512 * banks + 16;
constexpr unsigned extended = 100;
constexpr unsigned expanded = extended * 512 + 16;
unsigned level(const uint8_t* b, unsigned i, unsigned split) {
    auto leaf = unsigned(b[i] & 3);
    return i < split ? leaf : 4u;
}
template <unsigned lane> unsigned model(const uint8_t* b, unsigned i, unsigned n, unsigned split) {
    auto k = level(b, i, split);
    [[maybe_unused]] unsigned z = b[5 * n + i];
    if constexpr (lane == 3)
        return k;
    if constexpr (lane == 5)
        return 5 + k;
    if constexpr (lane == 7)
        return 10 + (z > 0) + (z > 3) + (z > 12);
    if constexpr (lane == 8)
        return 14 + 2 * (z > 2) + (b[7 * n + i] != 0);
    if constexpr (lane == 9)
        return 18 + 2 * k + (b[3 * n + i] != 0);
    if constexpr (lane == 11) {
        if (k == 4)
            return 28;
        return 29 + 2 * (k > 0) + (b[3 * n + i] > 0);
    }
    if constexpr (lane == 10)
        return 33 + paint::band(distance8(b[11 * n + i]));
    if constexpr (lane == 12)
        return 37 + paint::band(max(distance8(b[11 * n + i]), distance8(b[10 * n + i]) * 2));
}
// In tree mode, distinguish runs in the same layer and abrupt changes
// in scale. Use only information already decoded in the current drawing.
template <unsigned lane>
unsigned detail(const uint8_t* b, unsigned i, unsigned n, unsigned split, unsigned prior) {
    unsigned k = level(b, i, split);
    unsigned value = model<lane>(b, i, n, split);

    if constexpr (lane == 3)
        return 4 * k + 2 * (b[4 * n + i] == 254) + (prior != 0);
    if constexpr (lane == 5)
        return 20 + 2 * k + (i && level(b, i - 1, split) == k && b[i] <= 3);
    if constexpr (lane == 7)
        return 30 + 2 * (value - 10) + (prior != 0);
    if constexpr (lane == 8)
        return 38 + 2 * (value - 14) + (prior != 0);
    if constexpr (lane == 9)
        return 46 + 2 * (value - 18) + (prior != 0);
    if constexpr (lane == 11)
        return 66 + 2 * (value - 28) + (distance8(prior) > 8);
    if constexpr (lane == 10)
        return 76 + 3 * (value - 33) + (distance8(prior) > 2) + (distance8(prior) > 12);
    if constexpr (lane == 12)
        return 88 + 3 * (value - 37) + (distance8(prior) > 2) + (distance8(prior) > 12);
}
template <size_t I = 0, class F> void traverse(F&& fn) {
    fn(integral_constant<unsigned, lanes[I]>{});
    if constexpr (I + 1 < sizeof(lanes) / sizeof(lanes[0]))
        traverse<I + 1>(fn);
}
// Reserve one slot only where the scaled frequency would otherwise
// round down to zero. Choose a common scale by monotone integer search.
void refine(paint::Table& scale) {
    auto h = scale;
    unsigned n = accumulate(h.begin(), h.end(), 0u);
    if (!n) {
        scale[0] = paint::total;
        return;
    }
    const auto slots = [&](unsigned value, unsigned q) {
        return value ? max(1u, unsigned((uint64_t(value) * q + n / 2) / n)) : 0u;
    };
    unsigned left = 0, right = paint::total + 256;
    while (left + 1 < right) {
        unsigned q = (left + right) / 2, s = 0;
        for (auto x : h)
            s += slots(x, q);
        if (s <= paint::total)
            left = q;
        else
            right = q;
    }
    unsigned used = 0;
    for (unsigned j = 0; j < h.size(); j++) {
        scale[j] = slots(h[j], left);
        used += scale[j];
    }
    while (used < paint::total) {
        unsigned best = 0;
        for (unsigned j = 1; j < h.size(); j++)
            if (uint64_t(h[j]) * (2 * scale[best] + 1) > uint64_t(h[best]) * (2 * scale[j] + 1))
                best = j;
        ++scale[best];
        ++used;
    }
}
template <bool Detail = false>
Bytes encode(const Bytes& residual, unsigned n, unsigned split, bool tune = false) {
    using namespace paint;
    constexpr unsigned count = Detail ? extended : banks;
    vector<Table> freq(count), base(count);
    auto p = residual.data();
    // Mirror both chroma residuals about zero for negative green.
    // Undo the same modular sign flip after entropy decoding.
    Bytes models(8 * n);
    unsigned plane = 0;
    traverse([&](auto lane) {
        constexpr unsigned l = decltype(lane)::value;
        auto at = models.data() + plane * n;
        for (unsigned i = 0; i < n; i++) {
            unsigned m = Detail ? detail<l>(p, i, n, split, i ? p[l * n + i - 1] : 0)
                                : model<l>(p, i, n, split);
            auto v = p[l * n + i];
            if ((l == 10 || l == 12) && p[11 * n + i] > 127)
                v = -v;
            ++freq[m][v];
            at[i] = m;
        }
        ++plane;
    });
    Bytes result;
    result.reserve(count * 512 + 16 + 4 * n);
    for (unsigned t = 0; t < count; ++t) {
        if (tune)
            refine(freq[t]);
        else
            normalize(freq[t]);
        unsigned sum = 0;
        for (unsigned j = 0; j < 256; ++j) {
            append16(result, freq[t][j]);
            base[t][j] = sum;
            sum += freq[t][j];
        }
    }
    unsigned state[4] = {lower, lower, lower, lower};
    while (plane) {
        --plane;
        const auto* data = p + lanes[plane] * n;
        const auto* which = models.data() + plane * n;
        for (unsigned i = n; i-- > 0;) {
            const auto t = which[i];
            auto sym = data[i];
            if ((lanes[plane] == 10 || lanes[plane] == 12) && p[11 * n + i] > 127)
                sym = -sym;
            unsigned width = freq[t][sym];
            auto& x = state[i & 3];
            if ((x >> (32 - bits)) >= width) {
                append16(result, x);
                x >>= 16;
            }
            x = ((x / width) << bits) + x % width + base[t][sym];
        }
    }
    for (auto x : state)
        put(result, x);
    return result;
}
template <bool Detail = false>
void decode(const uint8_t* src, size_t size, uint8_t* p, unsigned n, unsigned split,
            vector<unsigned>* scratch = nullptr) {
    using namespace paint;
    constexpr unsigned count = Detail ? extended : banks;
    constexpr unsigned minBytes = count * 512 + 16;
    check(size >= minBytes && size <= minBytes + 16 * n && !(size & 1), "Bad context length");
    vector<unsigned> local;
    auto& table = scratch ? *scratch : local;
    table.resize(total * count);
    bool blank[count]{};
    unsigned at = 0;
    for (unsigned t = 0; t < count; ++t) {
        // Consecutive tables conditional on the previous symbol are
        // interleaved by rANS slot. All possible answers now share a
        // cache line in the common case. The serialized order is unchanged.
        unsigned stride = (!Detail || (t >= 20 && t < 30)) ? 1 : t < 76 ? 2 : 3;
        unsigned offset = stride == 1 ? 0 : stride == 2 ? t % 2 : (t - 76) % 3;
        unsigned sum = 0;
        for (unsigned j = 0; j < 256; ++j) {
            unsigned width = src[at] + (src[at + 1] << 8);
            at += 2;
            check(sum + width <= total, "Bad context frequency");
            if (!j && width == total)
                blank[t] = true;
            unsigned idx = (t - offset) * total + offset + sum * stride;
            for (unsigned k = 0; k < width; k++, idx += stride)
                table[idx] = ((width - 1) << 20) | (k << 8) | j;
            sum += width;
        }
        check(sum == total, "Incomplete context table");
    }
    // Prevent the compiler folding parallel candidate loads into a
    // dependent address selection. The table is immutable during decode.
    const volatile unsigned* const entries = table.data();
    unsigned state[4];
    size -= 16;
    for (unsigned j = 0; j < 4; ++j) {
        state[j] = word(src + size + 4 * j);
        check(state[j] >= lower, "Bad initial context state");
    }
    traverse([&](auto lane) {
        constexpr unsigned l = decltype(lane)::value;
        unsigned prior = 0;
        unsigned stop = n;
        if constexpr (l == 3 || l == 9) {
            // When all refinement tables emit zero for every state, these
            // suffixes leave the rANS states and the refill stack unchanged.
            constexpr unsigned lo = Detail ? (l == 3 ? 16 : 62) : (l == 3 ? 4 : 26);
            constexpr unsigned hi = Detail ? lo + 4 : lo + (l == 3 ? 1 : 2);
            if (std::all_of(blank + lo, blank + hi, [](bool b) { return b; })) {
                stop = split;
                memset(p + l * n + stop, 0, n - stop);
            }
        }
        auto decodeOne = [&](unsigned i, unsigned& x) {
            unsigned m = Detail ? detail<l>(p, i, n, split, 0) : model<l>(p, i, n, split);
            constexpr unsigned stride = (!Detail || l == 5) ? 1 : (l == 10 || l == 12) ? 3 : 2;
            unsigned slot = m * total + (x & (total - 1)) * stride;
            unsigned entry;
            if constexpr (!Detail || l == 5)
                entry = entries[slot];
            else {
                // Start the possible table loads together. Negating a chroma
                // byte changes neither zero nor its circular magnitude.
                auto a = entries[slot], b = entries[slot + 1];
                if constexpr (l == 10 || l == 12) {
                    unsigned c = entries[slot + 2];
                    unsigned d = prior;
                    entry = uint8_t(d + 2) <= 4 ? a : uint8_t(d + 12) <= 24 ? b : c;
                } else if constexpr (l == 11)
                    entry = uint8_t(prior + 8) > 16 ? b : a;
                else
                    entry = prior ? b : a;
            }
            prior = uint8_t(entry);
            p[l * n + i] = uint8_t((l == 10 || l == 12) && p[11 * n + i] > 127 ? -entry : entry);
            x = ((entry >> 20) + 1) * (x >> bits) + ((entry >> 8) & (total - 1));
            // Each group starts at or after the large frequency header.
            // Peek at most eight bytes into that header, consuming only
            // required words. Reject a short stack at the group boundary.
            uint16_t extra;
            memcpy(&extra, src + size - 2, 2);
            size -= 2 * (x < lower);
            x = x < lower ? (x << 16) | extra : x;
        };
        unsigned i = 0;
        auto s0 = state[0], s1 = state[1], s2 = state[2], s3 = state[3];
        for (; i + 4 <= stop; i += 4) {
            decodeOne(i, s0);
            decodeOne(i + 1, s1);
            decodeOne(i + 2, s2);
            decodeOne(i + 3, s3);
            check(size >= at, "Truncated context data");
        }
        state[0] = s0;
        state[1] = s1;
        state[2] = s2;
        state[3] = s3;
        for (; i < stop; i++)
            decodeOne(i, state[i & 3]);
        check(size >= at, "Truncated context data");
    });
    check(size == at, "Trailing context data");
    for (auto x : state)
        check(x == lower, "Bad final context state");
}
} // namespace context
