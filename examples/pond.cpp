// SPDX-License-Identifier: MIT
// Two swimming koi. No asset files, renderer dependency or network access.
// The animation is in the splats. The camera is chosen at playback.
#include "windsplat/codec.hpp"
#include <algorithm>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
#ifdef _WIN32
#include <fcntl.h>
#include <io.h>
#endif
using namespace std;
namespace ws = windsplat;
namespace {
constexpr double tau = 6.283185307179586;
constexpr int frames = 96, W = 960, H = 540;
struct Splat {
    float x, y, z, sx, sy, sz;
    uint8_t r, g, b, a, qw, qx, qy, qz;
};
static_assert(sizeof(Splat) == 32);
struct Color {
    double r, g, b;
};
constexpr Color white{255, 248, 216}, red{244, 66, 23}, gold{255, 175, 40}, black{30, 39, 59};
uint8_t byte(double x) { return uint8_t(clamp(x, 0., 255.)); }
ws::Drawing swim(unsigned index) {
    ws::Drawing d;
    d.frame = index;
    const double t = tau * index / frames;
    for (int fish = 0; fish < 2; fish++) {
        double dir = fish ? -1 : 1;
        // A lateral wave gains amplitude and lags towards the trailing fins.
        auto point = [&](double u, double v, double z, Color c, double size, double opacity = 1.) {
            double phase = 3 * t - 5.2 * u + fish * 2.7;
            double amp = .013 + .17 * u * u;
            double sway = amp * sin(phase);
            double slope = (.34 * u * sin(phase) - 5.2 * amp * cos(phase)) / 1.68;
            double a = atan(slope);
            double x = 1.68 * u - .86 + .1 * cos(t + fish) - v * sin(a);
            double y = v * cos(a) + sway - .363 + .06 * sin(t + fish);
            double light =
                .77 + .18 * clamp(z / .18, -.8, 1.) - .15 * v + .07 * cos(u * 44 + sin(28 * v));
            Splat p{float(dir * x),
                    float(dir * y),
                    float(z + .05 * sin(tau * u + t)),
                    float(size),
                    float(size),
                    float(size),
                    byte(c.r * light),
                    byte(c.g * light),
                    byte(c.b * light),
                    byte(255 * opacity),
                    255,
                    128,
                    128,
                    128};
            const auto* start = (const uint8_t*)&p;
            d.records.insert(d.records.end(), start, start + 32);
        };
        // Rings along a tapered 3D body. Pigment is fixed in body space.
        for (int i = 0; i <= 114; i++) {
            double j = i / 114., u = j * .775;
            double r = .193 * sqrt(max(0., sin(pow(j, .70) * tau / 2))) * (1 - .48 * j) + .038 * j;
            for (int k = 0; k < 76; ++k) {
                double a = k * tau / 76;
                double y = cos(a) * r, z = sin(a) * r;
                double patch = sin(27 * u + fish * 2 + 2 * sin(9 * y)) + cos(17 * y - 9 * z) +
                               .28 * sin(64 * u - 42 * y);
                Color c = patch > .35 ? (fish ? gold : red) : white;
                if (!fish && u > .21 && sin(25 * u + 7 * y) + cos(31 * y + 5 * z) > 1.37)
                    c = black;
                if (u < .14)
                    c = fish ? gold : white;
                if (pow((u - .113) * 19, 2) + pow(y * 14, 2) < 1)
                    c = fish ? white : red;
                point(u, y, z, c, .0108);
            }
        }
        for (int sign : {-1, 1}) {
            for (int j = 0; j < 24; j++)
                for (int k = 0; k < 17; k++) {
                    double f = j / 23., h = k / 16.;
                    double v = .116 + .176 * f * (1 + .05 * sin(t * 3 + fish));
                    double u = .226 + .128 * f + .115 * h * sqrt(1 - f * f);
                    point(u, sign * v, .006 + .022 * f * sin(3 * t + fish + 2 * h),
                          k % 4 ? white : gold, .008, .48 - .19 * f);
                }
            for (int j = 0; j < 60; ++j)
                for (int k = 0; k < 23; ++k) {
                    double f = j / 59., h = k / 22.;
                    double u = .737 + f * (.19 + .125 * h - .06 * sin(h * tau * .5));
                    double y = sign * (.03 * h + f * (.016 + .14 * h));
                    point(u, y, .03 * sin(f * 3 + 2 * h + t * 3) * f,
                          (k % 4 || fish) ? white : gold, .008, .55 - .28 * f);
                }
            // Bulging black eyes, an amber iris and a tiny catchlight.
            for (int j = 0; j < 6; ++j)
                for (int k = 0; k < 18; ++k) {
                    double a = tau * k / 18., s = j * .0045;
                    point(.101 + s * cos(a) / 1.68, sign * (.106 + .82 * s * sin(a)),
                          .119 - .65 * s * sin(a) - .0015 * j, j < 4 ? black : gold, .0048);
                }
            point(.097, sign * .1, .131, white, .004);
        }
        for (int i = 0; i < 90; i++) {
            double u = .29 + i * .004;
            double z = .193 * sqrt(sin(pow(u / .775, .70) * tau / 2)) * (1 - .48 * u / .775) +
                       .038 * u / .775;
            point(u, .009 * sin(40 * u), z + .013, white, .008, .58);
        }
    }
    return d;
}
void create(const char* file) {
    if (filesystem::symlink_status(file).type() != filesystem::file_type::not_found)
        throw runtime_error("Choose a new output file");
    ofstream out(file, ios::binary);
    ws::Options o;
    o.level = 4;
    o.group = 12;
    auto stats = ws::encode(out, o, frames, swim);
    out.close();
    if (!out)
        throw runtime_error("Sample write failed");
    ws::Decoder test(file);
    for (unsigned i = 0; i < frames; ++i)
        if (test.decode(i) != swim(i).records)
            throw runtime_error("Round trip failed");
    cout << "Verified " << frames << " frames, " << stats.records << " records | raw "
         << stats.uncompressed << " | independent " << stats.intra << " | animated "
         << stats.encoded << " bytes\n";
}
// Orthographic, isotropic Gaussian reference renderer for this sample.
// It deliberately does not implement anisotropic projection or camera recovery.
void render(const ws::Bytes& bytes, double phase) {
    vector<Splat> p(bytes.size() / 32);
    memcpy(p.data(), bytes.data(), bytes.size());
    const double pitch = .42 * sin(phase);
    for (auto& q : p) {
        if (!isfinite(q.x) || !isfinite(q.y) || !isfinite(q.z) || !isfinite(q.sx) || abs(q.x) > 8 ||
            abs(q.y) > 8 || abs(q.z) > 8 || q.sx < .00001 || q.sx > .2)
            throw runtime_error("Expected pond splats");
        double y = q.y * cos(pitch) - q.z * sin(pitch);
        q.z = q.y * sin(pitch) + q.z * cos(pitch);
        q.y = y;
    }
    stable_sort(p.begin(), p.end(), [](auto& a, auto& b) { return a.z < b.z; });
    vector<Color> image(W * H);
    for (int y = 0; y < H; ++y)
        for (int x = 0; x < W; ++x) {
            double u = (x - W * .5) / W, v = (y - H * .5) / H;
            double glow = 1 - 1.5 * (u * u + v * v);
            double wave = sin(17 * u + 2 * phase + sin(13 * v)) + sin(21 * v + sin(11 * u) - phase);
            double caustic = 1 / (1 + 82 * wave * wave);
            image[y * W + x] = {8 + 8 * glow, 21 + 44 * glow + 6 * caustic,
                                36 + 53 * glow + 6 * caustic};
        }
    for (auto& q : p) {
        double x = W * .5 + q.x * 315, y = H * .5 + q.y * 315;
        double sigma = q.sx * 315, r = 2.9 * sigma;
        for (int j = max(0, int(y - r)); j <= min(H - 1, int(y + r)); ++j)
            for (int i = max(0, int(x - r)); i <= min(W - 1, int(x + r)); ++i) {
                double a = q.a / 255. *
                           exp(-.5 * ((i - x) * (i - x) + (j - y) * (j - y)) / (sigma * sigma));
                auto& c = image[j * W + i];
                c.r += a * (q.r - c.r);
                c.g += a * (q.g - c.g);
                c.b += a * (q.b - c.b);
            }
    }
    ws::Bytes rgb;
    rgb.reserve(W * H * 3);
    for (auto c : image) {
        rgb.push_back(byte(c.r));
        rgb.push_back(byte(c.g));
        rgb.push_back(byte(c.b));
    }
    cout << "P6\n" << W << " " << H << "\n255\n";
    cout.write((const char*)rgb.data(), rgb.size());
    if (!cout)
        throw runtime_error("Output failed");
}
} // namespace
int main(int argc, char** argv) try {
    if (argc != 3)
        throw runtime_error("pond make FILE.wsp or pond render FILE.wsp > frames.ppm");
    if (string(argv[1]) == "make")
        create(argv[2]);
    else if (string(argv[1]) == "render") {
#ifdef _WIN32
        _setmode(_fileno(stdout), _O_BINARY);
#endif
        ws::Decoder d(argv[2]);
        if (d.options().stride != 32 || d.index().size() != frames)
            throw runtime_error("Expected pond sample");
        for (int i = 0; i < frames; ++i)
            render(d.decode(i), tau * i / frames);
    } else
        throw runtime_error("Use make or render");
} catch (const exception& e) {
    cerr << "pond: " << e.what() << "\n";
    return 1;
}
