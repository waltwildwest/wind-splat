// SPDX-License-Identifier: MIT
// A single-view example fitter. Input: raw RGB24 drawings on a clean cyan
// matte, one per exposure. The output timeline and records are codec INPUTS.
// Keying, depth estimation, selection of samples and their quantization are lossy.
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <sstream>
#include <stdexcept>
#include <vector>
#ifdef _WIN32
#include <fcntl.h>
#include <io.h>
#endif

namespace {
using namespace std;
namespace fs = std::filesystem;
struct RGB {
    uint8_t r, g, b;
};
struct Pixel {
    float r = 0, g = 0, b = 0, a = 0;
};
struct Site {
    uint16_t x, y, z;
    uint8_t dx, dy, major, minor, angle, thickness, r, g, b, a;
};
static_assert(sizeof(Site) == 16 && sizeof(RGB) == 3);

float sat(float x) { return clamp(x, 0.f, 1.f); }
uint8_t byte(float n) { return uint8_t(clamp(n + .5f, 0.f, 255.f)); }
float mix(float x, float y, float t) { return x + (y - x) * t; }
int positive(const char* text, int limit) {
    size_t used = 0;
    int x = stoi(text, &used);
    if (text[used] || x < 1 || x > limit)
        throw runtime_error("argument out of range");
    return x;
}

struct Field {
    int w, h, source_h;
    vector<Pixel> paint;
    vector<float> z;
    vector<Site> sites;
    explicit Field(int width, int rows, int height)
        : w(width), h(rows), source_h(height), paint(w * h), z(w * h) {}

    // A local foreground estimate helps preserve small dark lines, fine
    // whiskers and translucent edges after chroma subsampling.
    void key(const vector<RGB>& input) {
        float kr = 0, kg = 0, kb = 0;
        for (int y = 0; y < 8; y++)
            for (int x = 0; x < 8; x++) {
                auto a = input[y * w + x];
                kr += a.r / 64.f;
                kg += a.g / 64.f;
                kb += a.b / 64.f;
            }
        if (kg - kr < 65 || kb - kr < 70)
            throw runtime_error("Expected cyan at top left");
        auto contrast = [&](RGB p) {
            return max({float(p.r) - kr, kg - p.g, kb - p.b,
                        .65f * (kr - p.r + .65f * (kg - p.g) + .35f * (kb - p.b))});
        };
        auto foreground = [&](RGB p) {
            return contrast(p) > 92 && .66f * p.g + .34f * p.b - p.r < 32;
        };
        for (int y = 0; y < source_h; y++)
            for (int x = 0; x < w; x++) {
                const int i = y * w + x;
                auto p = input[i];
                float signal = contrast(p);
                if (signal <= 12)
                    continue;
                float r = p.r, g = p.g, b = p.b, a = 1;
                if (!foreground(p)) {
                    float best = 1e6f;
                    RGB nearest{};
                    a = sat((signal - 13.f) / 110.f);
                    // Project the observed color onto a nearby matte-to-paint
                    // segment. Test several colors at corners of the silhouette.
                    for (int yy = max(0, y - 3); yy <= min(source_h - 1, y + 3); yy++)
                        for (int xx = max(0, x - 3); xx <= min(w - 1, x + 3); xx++) {
                            auto q = input[yy * w + xx];
                            if (!foreground(q))
                                continue;
                            float u = q.r - kr, v = q.g - kg, d = q.b - kb;
                            float t = sat(((p.r - kr) * u + (p.g - kg) * v + (p.b - kb) * d) /
                                          (u * u + v * v + d * d));
                            float dr = p.r - kr - u * t, dg = p.g - kg - v * t,
                                  db = p.b - kb - d * t;
                            float score = dr * dr + dg * dg + db * db +
                                          70 * ((yy - y) * (yy - y) + (xx - x) * (xx - x));
                            if (score < best) {
                                best = score;
                                nearest = q;
                                a = t;
                            }
                        }
                    if (a < .085f || (best == 1e6f && signal < 38))
                        continue;
                    r = clamp(kr + (p.r - kr) / a, 0.f, 255.f);
                    g = clamp(kg + (p.g - kg) / a, 0.f, 255.f);
                    b = clamp(kb + (p.b - kb) / a, 0.f, 255.f);
                    // At low coverage the inverse matte amplifies chroma noise.
                    // Fall back toward the measured interior ink instead.
                    float reliable = best < 1e6f ? sat(1.2f - a + best / 2900.f) : 0.f;
                    r = mix(r, nearest.r, reliable);
                    g = mix(g, nearest.g, reliable);
                    b = mix(b, nearest.b, reliable);
                }
                // Limit cyan spill without suppressing the blue-black ink.
                float spill = max(0.f, min(g - r - 13.f, b - r - 24.f));
                paint[i] = {r, g - spill, b - spill, a};
            }
    }

    // The very bottom edge of one lobe leaves the shot in six poses per
    // swim cycle. Fit a curved end cap with ink at the rim in extra grid
    // space. This is specific to the Showa sample and never runs by default.
    void tips(unsigned pose) {
        int k = int(pose % 24) - 15;
        if (k < 0 || k >= 6)
            return;
        const float unit = w / 1916.f;
        const int base = (source_h - 1) * w;
        int l = w, r = 0;
        for (int x = w / 2; x < w; ++x)
            if (paint[base + x].a > .48f) {
                l = min(l, x);
                r = max(r, x);
            }
        if (r <= l || r - l > int(160 * unit))
            return;
        // The last chroma block can include clear matte under the ink.
        // Discard false red at this dark edge before growing the footprint.
        for (int y = max(0, source_h - 5); y < source_h; ++y) {
            for (int x = l; x <= r; ++x) {
                auto& p = paint[y * w + x];
                if (p.r > p.g + 35 && p.g < 96) {
                    p.r = 34;
                    p.g = 37;
                    p.b = 50;
                }
            }
        }
        constexpr float length[] = {13, 48, 54, 43, 13, 8};
        constexpr float bend[] = {0, 92, 39, 29, 12, 9};
        const float mid = (l + r) * .5f, half = (r - l + 1) * .5f;
        auto cap = [&](float t) {
            float x = mid + bend[k] * unit * t * (.63f + .37f * t);
            float radius = half * (k == 0 ? sqrtf(1 - t) : 1 - t);
            return pair<float, float>(x, max(.2f, radius));
        };
        const int n = min(h - source_h, max(1, int(lround(length[k] * unit))));
        for (int j = 0; j < n; ++j) {
            float t = (j + 1.f) / (n + .3f);
            auto [x0, rx] = cap(t);
            for (int x = max(0, int(x0 - rx - 1)); x <= min(w - 1, int(x0 + rx + 1)); x++) {
                float edge = rx - abs(x - x0);
                if (edge < -.5f)
                    continue;
                float u = (x - x0) / rx;
                float sample = clamp(mid + u * half, float(l), float(r));
                int left = int(sample);
                auto p = paint[base + left];
                auto q = paint[base + min(r, left + 1)];
                p.r = mix(p.r, q.r, sample - left);
                p.g = mix(p.g, q.g, sample - left);
                p.b = mix(p.b, q.b, sample - left);
                float rim = k == 0 ? sat(1.75f - (1.f - t - u * u) * n) : sat(1.45f - edge);
                float ink =
                    max(rim, k == 0 ? 0.f : sat((t - .32f + .11f * u * u - .13f * u) * 4.f));
                paint[base + w * (j + 1) + x] = {mix(p.r, 34, ink), mix(p.g, 37, ink),
                                                 mix(p.b, 50, ink), sat(edge + .5f)};
            }
        }
    }

    // A distance transform gives a shallow relief. Thin fins sit close to
    // the outline plane. A smooth crown rises through the body. No hidden
    // surface or true multi-view geometry is inferred.
    void relief() {
        for (int i = 0; i < w * h; i++)
            z[i] = paint[i].a < .3f ? 0.f : 4096.f;
        auto sweep = [&](int sign) {
            for (int j = 0; j < h; j++) {
                int y = sign == 1 ? j : h - 1 - j;
                for (int k = 0; k < w; k++) {
                    int x = sign == 1 ? k : w - 1 - k, i = y * w + x;
                    if (x == 0 || x == w - 1 || y == 0 || y == h - 1) {
                        z[i] = 0;
                        continue;
                    }
                    z[i] = min({z[i], z[i - sign] + 1, z[i - sign * w] + 1,
                                z[i - sign * w + 1] + 1.4142f, z[i - sign * w - 1] + 1.4142f});
                }
            }
        };
        sweep(1);
        sweep(-1);
        vector<float> temp(z.size());
        for (int j = 0; j < 3; ++j) {
            int span = clamp(w / 170, 1, 16);
            for (int y = 0; y < h; y++) {
                float sum = 0;
                for (int x = -span; x < w; x++) {
                    if (x + span < w)
                        sum += z[y * w + x + span];
                    if (x > span)
                        sum -= z[y * w + x - span - 1];
                    if (x >= 0)
                        temp[y * w + x] = sum / (2 * span + 1);
                }
            }
            for (int x = 0; x < w; x++) {
                float sum = 0;
                for (int y = -span; y < h; y++) {
                    if (y + span < h)
                        sum += temp[(y + span) * w + x];
                    if (y > span)
                        sum -= temp[(y - span - 1) * w + x];
                    if (y >= 0)
                        z[y * w + x] = sum / (2 * span + 1);
                }
            }
        }
        for (auto& v : z) {
            float t = sat(v / (.088f * w));
            v = 32000.f - 2350.f * t * (2.f - t);
        }
    }

    void fit(int x, int y, int size) {
        Pixel sum{};
        float dr = 0, dg = 0, db = 0, am = 0, al = 1, r = 255, g = 255, b = 255;
        for (int j = y; j < y + size; ++j)
            for (int i = x; i < x + size; ++i) {
                auto p = paint[j * w + i];
                sum.r += p.r * p.a;
                sum.g += p.g * p.a;
                sum.b += p.b * p.a;
                sum.a += p.a;
                am = max(am, p.a);
                al = min(al, p.a);
                r = min(r, p.r);
                g = min(g, p.g);
                b = min(b, p.b);
                dr = max(dr, p.r);
                dg = max(dg, p.g);
                db = max(db, p.b);
            }
        if (sum.a < .084f)
            return;
        float limit = size == 8 ? 14 : size == 4 ? 20 : 28;
        if (size > 1 && (am - al > .06f || max({dr - r, dg - g, db - b}) > limit)) {
            int q = size / 2;
            fit(x, y, q);
            fit(x + q, y, q);
            fit(x, y + q, q);
            fit(x + q, y + q, q);
            return;
        }
        int cx = x + size / 2, cy = y + size / 2;
        auto at = [&](int i, int j) { return z[clamp(j, 0, h - 1) * w + clamp(i, 0, w - 1)]; };
        auto dx = (at(cx + 2, cy) - at(cx - 2, cy)) * .25f;
        auto dy = (at(cx, cy + 2) - at(cx, cy - 2)) * .25f;
        float depth = at(cx, cy) - (size > 1 ? .5f * (dx + dy) : 0.f);
        // Position is Q12.4, depth is a 16-bit sort key. Two pigment-plane
        // slopes and anisotropic screen footprints are ready to upload.
        sites.push_back(Site{uint16_t(x * 16 + 8 * size), uint16_t(y * 16 + 8 * size),
                             uint16_t(round(depth)), byte(128 + dx), byte(128 + dy),
                             byte(20 * size), byte(19 * size), 128, 5, byte(sum.r / sum.a),
                             byte(sum.g / sum.a), byte(sum.b / sum.a),
                             byte(255 * sum.a / (size * size))});
    }

    void finish() {
        relief();
        for (int y = 0; y < h; y += 8)
            for (int x = 0; x < w; x += 8)
                fit(x, y, 8);
        stable_sort(sites.begin(), sites.end(),
                    [](const auto& a, const auto& b) { return a.z > b.z; });
        if (sites.empty() || sites.size() > 1048576)
            throw runtime_error("unexpected site count");
    }
};
} // namespace

int main(int argc, char** argv) try {
#ifdef _WIN32
    _setmode(_fileno(stdin), _O_BINARY);
#endif
    bool showa = argc == 6 && std::string(argv[5]) == "--showa";
    if (argc != 5 && !showa)
        throw runtime_error("usage: wsp-matte WIDTH HEIGHT HOLD NEW_FOLDER [--showa] < rgb24");
    int w = positive(argv[1], 2048), source = positive(argv[2], 2048),
        hold = positive(argv[3], 240);
    int h = (source + (showa ? w / 16 : 0) + 7) & ~7;
    if (w % 8 || source < 8 || w * h > 4194304 || h > 2048)
        throw runtime_error("expected width multiple of 8, grid <= 2048 x 2048");
    fs::path folder(argv[4]);
    if (!fs::create_directory(folder))
        throw runtime_error("choose a new output folder");
    ofstream timeline(folder / "timeline.tsv");
    vector<RGB> rgb(w * source);
    uint64_t total = 0;
    unsigned n = 0;
    for (;;) {
        cin.read(reinterpret_cast<char*>(rgb.data()), streamsize(rgb.size() * 3));
        if (!cin.gcount() && cin.eof())
            break;
        if (!cin || n >= 1000000)
            throw runtime_error("incomplete drawing or too many drawings");
        Field field(w, h, source);
        field.key(rgb);
        if (showa)
            field.tips(n);
        field.finish();
        ostringstream name;
        name << setfill('0') << setw(7) << n << ".raw";
        ofstream out(folder / name.str(), ios::binary);
        out.write(reinterpret_cast<const char*>(field.sites.data()),
                  field.sites.size() * sizeof(Site));
        out.close();
        if (!out)
            throw runtime_error("cannot write sites");
        timeline << n * hold << '\t' << hold << '\t' << (n == 0) << "\t0\t0\t0\t0\t" << name.str()
                 << '\n';
        total += field.sites.size();
        ++n;
    }
    timeline.close();
    if (!timeline || !n)
        throw runtime_error("no complete timeline");
    cout << n << " drawings, " << n * hold << " ticks, " << total << " sites, " << total * 16
         << " bytes. Pack with --grid " << w << ' ' << h << " --stride 16 --lattice\n";
} catch (const std::exception& e) {
    std::cerr << "wsp-matte: " << e.what() << '\n';
    return 1;
}
