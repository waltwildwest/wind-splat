// SPDX-License-Identifier: MIT
// Make a registered 16-byte test sequence from the procedural WSP2 pond.
// Projection and fitting here are intentionally lossy. The resulting .raw
// files are the inputs to the separate, byte-exact WSP3 -> WSP6 experiment.
#include "windsplat/codec.hpp"
#include <algorithm>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <sstream>
#include <stdexcept>
#include <utility>
using namespace std;
namespace fs = std::filesystem;
namespace {
constexpr int width = 768, height = 480, scale = 302;
struct Source {
    float x, y, z, sx, sy, sz;
    uint8_t r, g, b, a, rotation[4];
};
struct Site {
    uint16_t x, y, z;
    uint8_t dx, dy, major, minor, angle, thickness, r, g, b, a;
};
static_assert(sizeof(Source) == 32 && sizeof(Site) == 16);
uint8_t quant(double n) { return uint8_t(clamp(n + .5, 0., 255.)); }

struct Pixel {
    float a = 0, r = 0, g = 0, b = 0, z = 0;
};
using Raster = vector<Pixel>;

// Composite a transparent orthographic view. Pigment and depth are temporarily
// premultiplied so silhouette samples have no background color.
Raster project(const windsplat::Bytes& bytes) {
    vector<Source> src(bytes.size() / sizeof(Source));
    memcpy(src.data(), bytes.data(), bytes.size());
    for (const auto& p : src)
        if (!(abs(p.x) < 2 && abs(p.y) < 2 && abs(p.z) < 1 && p.sx >= .001 && p.sx <= .02 &&
              p.sx == p.sy && p.sy == p.sz))
            throw runtime_error("Expected the 32-byte pond sample");
    stable_sort(src.begin(), src.end(), [](auto& a, auto& b) { return a.z < b.z; });
    Raster raster(width * height);
    for (auto& p : src) {
        double cx = width * .5 + scale * p.x, cy = height * .5 + scale * p.y;
        double sigma = scale * p.sx, radius = 2.9 * sigma;
        for (int y = max(0, int(cy - radius)); y < min(height, int(cy + radius) + 1); y++)
            for (int x = max(0, int(cx - radius)); x < min(width, int(cx + radius) + 1); x++) {
                double u = (x + .5 - cx) / sigma, v = (y + .5 - cy) / sigma;
                float a = float(p.a / 255. * exp(-.5 * (u * u + v * v)));
                auto& q = raster[y * width + x];
                q.a += a * (1 - q.a);
                q.r += a * (p.r - q.r);
                q.g += a * (p.g - q.g);
                q.b += a * (p.b - q.b);
                q.z += a * (p.z - q.z);
            }
    }
    return raster;
}

struct Fit {
    const Raster& grid;
    vector<Site> leaves, contour;
    explicit Fit(const Raster& r) : grid(r) {}
    void visit(int x, int y, int size) {
        Pixel sum{};
        double low = 512, high = -1;
        for (int j = 0; j < size; j++)
            for (int i = 0; i < size; i++) {
                const auto& p = grid[(y + j) * width + x + i];
                sum.r += p.r;
                sum.g += p.g;
                sum.b += p.b;
                sum.a += p.a;
                sum.z += p.z;
                double light = .30 * p.r + .57 * p.g + .13 * p.b + 64 * p.a;
                low = min(low, light);
                high = max(high, light);
            }
        if (sum.a < .039)
            return;
        // Only split the occupied blocks whose projected paint needs it.
        if (size > 1 && high - low > (size == 8 ? 5 : size == 4 ? 9 : 16)) {
            int h = size / 2;
            visit(x, y, h);
            visit(x + h, y, h);
            visit(x, y + h, h);
            visit(x + h, y + h, h);
            return;
        }
        double z = sum.z / sum.a;
        auto slope = [&](int i, int j) {
            const auto& next =
                grid[clamp(y + j, 0, height - 1) * width + clamp(x + i, 0, width - 1)];
            return next.a < .1 ? 0. : (next.z / next.a - z) * 1024 / size;
        };
        auto dx = slope(size, 0), dy = slope(0, size);
        auto angle = quant(127.5 + atan2(dy, dx) * 40.58);
        Site p{uint16_t(16 * x + 8 * size),
               uint16_t(16 * y + 8 * size),
               uint16_t(32000 - 16000 * z),
               quant(128 + dx),
               quant(128 + dy),
               uint8_t(21 * size),
               uint8_t(18 * size),
               angle,
               5,
               quant(sum.r / sum.a),
               quant(sum.g / sum.a),
               quant(sum.b / sum.a),
               quant(sum.a * 255 / (size * size))};
        leaves.push_back(p);
        if (size == 1 && p.a >= 60 && p.a <= 200) {
            // A separate row-major edge layer exercises the contour mask.
            p.major = p.minor = 12;
            p.angle = 0;
            p.a = 72;
            p.r /= 2;
            p.g /= 2;
            p.b /= 2;
            contour.push_back(p);
        }
    }
    vector<Site> finish() {
        for (int y = 0; y < height; y += 8)
            for (int x = 0; x < width; x += 8)
                visit(x, y, 8);
        sort(contour.begin(), contour.end(),
             [](const Site& a, const Site& b) { return a.y == b.y ? a.x < b.x : a.y < b.y; });
        leaves.insert(leaves.end(), contour.begin(), contour.end());
        stable_sort(leaves.begin(), leaves.end(), [](auto& a, auto& b) { return a.z > b.z; });
        return std::move(leaves);
    }
};
} // namespace

int main(int argc, char** argv) try {
    if (argc != 3)
        throw runtime_error("usage: relief docs/pond/koi.wsp NEW_DIRECTORY");
    windsplat::Decoder d(argv[1]);
    if (d.options().stride != 32 || d.index().size() != 96)
        throw runtime_error("Expected 96 pond drawings");
    const fs::path dir(argv[2]);
    if (!fs::create_directory(dir))
        throw runtime_error("Choose a new directory");
    ofstream timeline(dir / "timeline.tsv");
    unsigned tick = 0;
    uint64_t total = 0;
    for (unsigned i = 0; i < 48; i++) {
        unsigned hold = 1 + i % 3;
        auto raster = project(d.decode(tick));
        auto sites = Fit(raster).finish();
        ostringstream name;
        name << setw(7) << setfill('0') << i << ".raw";
        ofstream out(dir / name.str(), ios::binary);
        out.write(reinterpret_cast<const char*>(sites.data()), sites.size() * sizeof(Site));
        out.close();
        if (!out || sites.empty())
            throw runtime_error("Failed writing drawing");
        timeline << tick << '\t' << hold << '\t' << (i == 0) << "\t0\t0\t0\t0\t" << name.str()
                 << '\n';
        total += sites.size();
        tick += hold;
    }
    timeline.close();
    if (!timeline)
        throw runtime_error("Cannot write timeline");
    cout << "48 registered drawings, " << tick << " ticks at 24 fps, " << total << " samples, "
         << total * sizeof(Site) << " raw bytes\n";
} catch (const exception& e) {
    cerr << "relief: " << e.what() << '\n';
    return 1;
}
