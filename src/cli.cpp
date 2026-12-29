// SPDX-License-Identifier: MIT
#include "windsplat/codec.hpp"
#include <algorithm>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <numeric>
#include <random>
#include <sstream>
#include <stdexcept>
using namespace std;
namespace ws = windsplat;
namespace fs = std::filesystem;
namespace {
const char* help = R"(WindSplat 0.6.0  |  lossless animated splat streams
wsp pack OUT.wsp [options] FRAME...
wsp pack OUT.wsp [options] --timeline SHOT.tsv
wsp track IN.wsp OUT.wsp [--cut TICK ...] [--level N] [--tight]
wsp tree IN.wsp OUT.wsp [--level N] [--tight]
wsp accelerate IN.wsp OUT.wsp [--level N] [--tight] [--no-growth]
wsp info | verify | bench IN.wsp
wsp extract IN.wsp TICK OUT
wsp unpack IN.wsp NEW_DIR

Options before the first frame
  --stride 32|16   bytes per record, default 32
  --fps N[/D]      ticks per second, default 24
  --grid W H       registration size, default 1920 1080
  --group N        max drawings per keyframe, 1 to 64
  --level N        Zstd effort, 1 to 19
  --tight          retry chosen packets at Zstd levels 19 and 22
  --no-growth      reject an accelerated stream larger than its WSP5 input
  --plan           optimize reference groups (--lattice, --group 1..4)
  --lattice        WSP3, two-layer prediction (requires --stride 16)
  --motion         test 32 pixel motion blocks on registered input
  --               end of options
Timeline rows: tick hold cut lens0 lens1 lens2 lens3 path (relative to timeline).
)";
void check(bool ok, const string& message) {
    if (!ok)
        throw runtime_error(message);
}
unsigned number(const string& s) {
    check(!s.empty() && s.find_first_not_of("0123456789") == string::npos,
          "Expected unsigned integer");
    auto v = stoull(s);
    check(v <= UINT32_MAX, "Integer exceeds 32 bits");
    return unsigned(v);
}
void fresh(const fs::path& path) {
    check(fs::symlink_status(path).type() == fs::file_type::not_found,
          "Choose a new output: " + path.string());
}
struct Input {
    ws::Timing when;
    bool cut;
    fs::path file;
};
ws::Drawing load(const Input& x, unsigned stride) {
    ifstream in(x.file, ios::binary | ios::ate);
    check(in && in.tellg() > 0 && in.tellg() <= streamoff(stride * 1048576u) &&
              size_t(in.tellg()) % stride == 0,
          "Invalid or missing frame: " + x.file.string());
    ws::Drawing d;
    static_cast<ws::Timing&>(d) = x.when;
    d.cut = x.cut;
    d.records.resize(in.tellg());
    in.seekg(0);
    check(bool(in.read((char*)d.records.data(), d.records.size())), "Read failed");
    return d;
}
template <class Writer> void outputFile(const fs::path& path, Writer write) {
    fresh(path);
    // Stage data beside the output. Linking never replaces an existing file,
    // including if another process completes an encode while this one runs.
    auto tmp = path;
    tmp += ".partial";
    check(fs::create_directory(tmp), "Busy or stale .partial directory");
    auto scratch = tmp / "stream";
    try {
        ofstream out(scratch, ios::binary);
        write(out);
        out.close();
        check(out.good(), "Write failed");
        fs::create_hard_link(scratch, path);
    } catch (...) {
        error_code ec;
        fs::remove(scratch, ec);
        fs::remove(tmp, ec);
        throw;
    }
    fs::remove(scratch);
    fs::remove(tmp);
}
void pack(int argc, char** argv) {
    ws::Options o;
    vector<Input> files;
    int i = 3;
    auto arg = [&]() -> string {
        check(i < argc, "Missing option argument");
        return argv[i++];
    };
    while (i < argc && string(argv[i]).rfind("--", 0) == 0) {
        string flag = arg();
        if (flag == "--")
            break;
        if (flag == "--stride")
            o.stride = number(arg());
        else if (flag == "--grid") {
            o.width = number(arg());
            o.height = number(arg());
        } else if (flag == "--fps") {
            auto s = arg();
            auto slash = s.find('/');
            o.fps_num = number(s.substr(0, slash));
            o.fps_den = slash == string::npos ? 1 : number(s.substr(slash + 1));
        } else if (flag == "--level")
            o.level = number(arg());
        else if (flag == "--group")
            o.group = number(arg());
        else if (flag == "--tight")
            o.tight = true;
        else if (flag == "--plan")
            o.plan = true;
        else if (flag == "--lattice")
            o.lattice = true;
        else if (flag == "--motion")
            o.motion = true;
        else if (flag == "--timeline") {
            fs::path path = arg();
            check(i == argc, "Timeline must replace frame arguments");
            ifstream in(path);
            check(bool(in), "Missing timeline");
            string line;
            while (getline(in, line)) {
                if (!line.empty() && line.back() == '\r')
                    line.pop_back();
                if (line.empty() || line.front() == '#')
                    continue;
                istringstream row(line);
                Input x{};
                auto& t = x.when;
                string start, hold, name;
                row >> start >> hold >> x.cut;
                t.frame = number(start);
                t.hold = number(hold);
                for (auto& f : t.lens)
                    row >> f;
                check(bool(getline(row >> std::ws, name)) && !name.empty(), "Invalid timeline row");
                x.file = path.parent_path() / name;
                files.push_back(x);
            }
            check(in.eof(), "Timeline read failed");
        } else
            throw runtime_error("Unknown option " + flag);
    }
    while (i < argc)
        files.push_back({{unsigned(files.size()), 1, {}}, false, arg()});
    check(!files.empty(), "Supply at least one frame");
    ws::Stats stats;
    outputFile(argv[2], [&](ostream& out) {
        stats = ws::encode(out, o, files.size(),
                           [&](unsigned k) { return load(files.at(k), o.stride); });
    });
    cout << files.size() << " drawings, " << stats.keys << " keys, " << stats.spatial
         << " registered, " << stats.records << " records\n"
         << stats.uncompressed << " raw bytes, " << stats.intra
         << (o.tight ? " intra bytes before sweep, " : " intra bytes, ") << stats.encoded
         << " stream bytes\n";
}
void save(const fs::path& path, const ws::Bytes& data) {
    fresh(path);
    ofstream out(path, ios::binary);
    out.write((const char*)data.data(), data.size());
    out.close();
    check(out.good(), "Cannot save drawing");
}
double durationSeconds(const ws::Decoder& d) {
    const auto& ix = d.index();
    const auto& o = d.options();
    const auto ticks = ix.back().frame + ix.back().hold - ix.front().frame;
    return double(ticks) * o.fps_den / o.fps_num;
}
void bench(ws::Decoder& d) {
    vector<unsigned> ids(d.index().size());
    iota(ids.begin(), ids.end(), 0);
    for (int pass = 0; pass < 2; ++pass) {
        vector<double> ms;
        mt19937 rng(7);
        for (int run = 0; run < 3; ++run) {
            if (pass)
                shuffle(ids.begin(), ids.end(), rng);
            for (auto i : ids) {
                auto t = chrono::steady_clock::now();
                d.decode(i);
                ms.push_back(
                    chrono::duration<double, milli>(chrono::steady_clock::now() - t).count());
            }
        }
        sort(ms.begin(), ms.end());
        cout << (pass ? "shuffled" : "sequential") << " ms per drawing, median "
             << ms[ms.size() / 2] << " p95 " << ms[ms.size() * 95 / 100] << " max " << ms.back()
             << "\n";
        if (!pass) {
            const double elapsed = accumulate(ms.begin(), ms.end(), 0.) / 3;
            if (elapsed > 0)
                cout << elapsed << " ms per sequential pass, "
                     << 1000 * durationSeconds(d) / elapsed
                     << "x timeline speed (decode only, includes holds in timeline)\n";
        }
    }
}
} // namespace
int main(int argc, char** argv) try {
    if (argc == 1 || string(argv[1]) == "--help") {
        cout << help;
        return 0;
    }
    check(argc >= 3, "Use wsp --help");
    string cmd = argv[1];
    if (cmd == "pack") {
        pack(argc, argv);
        return 0;
    }
    if (cmd == "tree" || cmd == "accelerate") {
        check(argc >= 4, "Expected input and a new output path");
        ws::TreeOptions opt;
        bool noGrowth = false;
        for (int i = 4; i < argc; i++) {
            string flag = argv[i];
            if (flag == "--tight")
                opt.tight = true;
            else if (cmd == "accelerate" && flag == "--no-growth")
                noGrowth = true;
            else if (flag == "--level" && i + 1 < argc)
                opt.level = number(argv[++i]);
            else
                throw runtime_error("Bad " + cmd + " option " + flag);
        }
        if (cmd == "accelerate") {
            ws::FastStats s;
            outputFile(argv[3], [&](ostream& out) {
                s = ws::accelerate(out, argv[2], opt);
                if (noGrowth && s.output > s.input)
                    throw runtime_error("Accelerated stream would grow by " +
                                        to_string(s.output - s.input) +
                                        " bytes. Keep the WSP5 stream or try --tight.");
            });
            cout << s.input << " input, " << s.output << " final bytes, " << s.accelerated
                 << " fast packets of " << s.tested << " tested\n";
            return 0;
        }
        ws::TreeStats s;
        outputFile(argv[3], [&](ostream& out) { s = ws::tree(out, argv[2], opt); });
        cout << s.input << " input, " << s.spatial << " spatial, " << s.temporal << " temporal, "
             << s.output << " final bytes\n"
             << s.trees << " tree packets of " << s.tested << " tested, " << s.referenced
             << " key trees used, " << s.detail << " detail packets\n"
             << s.splits << " split and " << s.merges << " merge candidates, " << s.duplicates
             << " duplicate sites\n";
        return 0;
    }
    if (cmd == "track") {
        check(argc >= 4, "Expected input and new output path");
        ws::TrackOptions opt;
        for (int i = 4; i < argc; ++i) {
            string flag = argv[i];
            if (flag == "--tight")
                opt.tight = true;
            else if (flag == "--cut" && i + 1 < argc)
                opt.cuts.push_back(number(argv[++i]));
            else if (flag == "--level" && i + 1 < argc)
                opt.level = number(argv[++i]);
            else
                throw runtime_error("Bad tracking option " + flag);
        }
        ws::TrackStats t;
        outputFile(argv[3], [&](ostream& out) { t = ws::track(out, argv[2], opt); });
        cout << t.links << " links, " << t.continued << " continuations past two drawings, "
             << t.longest << " longest track\n"
             << t.input << " input bytes, " << t.control << " with contexts, " << t.unlinked
             << " with retiling, " << t.pairwise << " with fresh pairs, " << t.output
             << " with persistent tracks\n";
        return 0;
    }
    ws::Decoder d(argv[2]);
    auto& ix = d.index();
    auto& o = d.options();
    if (cmd == "extract" && argc == 5) {
        save(argv[4], d.decode(d.find(number(argv[3]))));
        return 0;
    }
    if (cmd == "unpack" && argc == 4) {
        fs::path dir = argv[3];
        check(fs::create_directory(dir), "Use a new output directory");
        ofstream timeline(dir / "timeline.tsv");
        timeline << setprecision(9);
        for (unsigned i = 0; i < ix.size(); ++i) {
            ostringstream name;
            name << setw(7) << setfill('0') << i << (o.stride == 32 ? ".splat" : ".raw");
            save(dir / name.str(), d.decode(i));
            auto& e = ix[i];
            timeline << e.frame << '\t' << e.hold << '\t' << (i == e.key);
            for (auto f : e.lens)
                timeline << '\t' << f;
            timeline << '\t' << name.str() << '\n';
        }
        timeline.close();
        check(timeline.good(), "Timeline write failed");
        return 0;
    }
    check(argc == 3, "Check arguments with wsp --help");
    if (cmd == "info") {
        uint64_t bytes = 0;
        unsigned keys = 0, spatial = 0, fast = 0, largest = 0;
        for (unsigned i = 0; i < ix.size(); ++i) {
            auto& e = ix[i];
            bytes += o.stride * e.count;
            keys += e.key == i;
            spatial += e.spatial;
            fast += bool(e.coding & 32);
            largest = max(largest, e.count);
        }
        cout << "WSP" << d.version() << " | " << ix.size() << " drawings, " << keys << " keys, "
             << spatial << " registered | ticks [" << ix.front().frame << ", "
             << ix.back().frame + ix.back().hold << ") at " << o.fps_num << "/" << o.fps_den
             << " fps\n"
             << "stride " << o.stride << ", grid " << o.width << " x " << o.height << ", group "
             << o.group << ", raw " << bytes << " bytes, stream " << fs::file_size(argv[2])
             << " bytes\n"
             << durationSeconds(d) << " seconds, "
             << fs::file_size(argv[2]) * 60. / (1e6 * durationSeconds(d))
             << " MB/min at this mix, largest page " << largest * o.stride << " bytes, " << fast
             << " interleaved tree packets\n";
    } else if (cmd == "verify") {
        for (unsigned i = 0; i < ix.size(); ++i)
            d.decode(i);
        cout << "Verified " << ix.size() << " drawings and their checksums\n";
    } else if (cmd == "bench")
        bench(d);
    else
        throw runtime_error("Use wsp --help");
    return 0;
} catch (const exception& e) {
    cerr << "wsp: " << e.what() << "\n";
    return 1;
}
