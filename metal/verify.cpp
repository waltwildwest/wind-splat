// SPDX-License-Identifier: MIT
// Each reader recovers every drawing. Compare after stopping the clocks.
// Rotate by three passes, or four with a separately built release control.
#include "decoder.hpp"
#ifdef WIND_CONTROL
#define windsplat stable6
#include WIND_CONTROL
#undef windsplat
namespace control = stable6;
#else
namespace control = windsplat;
#endif
#include <algorithm>
#include <array>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <pthread.h>
#include <stdexcept>
#include <string>
#include <time.h>

using namespace windsplat;
static double now(clockid_t clock) { return clock_gettime_nsec_np(clock) * 1.e-6; }
static void ensure(bool result, const char* reason) {
    if (!result)
        throw std::runtime_error(reason);
}
static void verify(MetalDecoder& gpu, unsigned slot, const Bytes& bytes) {
    auto page = gpu.readback(slot);
    ensure(page.size() >= bytes.size() && std::equal(bytes.begin(), bytes.end(), page.begin()),
           "Record mismatch");
    ensure(std::all_of(page.begin() + bytes.size(), page.end(), [](uint8_t v) { return !v; }),
           "Non-empty padding");
}
// Whole-clip comparison. CPU and GPU work can overlap across consecutive
// packets. Check every submitted page once before the measured passes.
static int throughput(const char* path, const char* shader, unsigned passes) {
    ensure(passes && passes <= 96 && passes % 6 == 0, "Use 6, 12, ... 96 throughput passes");
    Decoder cpu(path);
    MetalDecoder gpu(path, shader, 3);
    const auto& table = gpu.index();
    unsigned n = unsigned(table.size());
    unsigned completed = 0;
    uint64_t records = 0;
    for (unsigned i = 0; i < n; ++i) {
        const auto& e = table[i];
        const auto& ref = cpu.index().at(i);
        ensure(e.frame == ref.frame && e.count == ref.count && e.hold == ref.hold &&
                   e.crc == ref.crc && e.lens == ref.lens,
               "Changed timeline");
        records += e.count;
        gpu.submit(i, i % 3, [&, i](const MetalTimings& t) {
            ensure(t.executions == 1 && completed == i, "Unexpected preflight sequence");
            verify(gpu, i % 3, cpu.decode(i));
            ++completed;
        });
    }
    gpu.drain();
    ensure(completed == n && cpu.index().size() == n, "Wrong preflight count");
    std::fprintf(stderr, "PASS %u drawings, all bytes/metadata/padding exact before timing\n", n);
    std::puts("pass,order,method,drawings,records,cpu_ms,process_ms,wall_ms,device_ms");
    constexpr unsigned order[6][3] = {{0, 1, 2}, {1, 2, 0}, {2, 0, 1},
                                      {2, 1, 0}, {1, 0, 2}, {0, 2, 1}};
    constexpr const char* labels[] = {"cpu", "sync", "pipeline"};
    for (unsigned p = 0; p < passes; ++p) {
        for (unsigned j = 0; j < 3; ++j) {
            const unsigned k = order[p % 6][j];
            uint64_t count = 0;
            completed = 0;
            double device = 0;
            const auto t0 = now(CLOCK_MONOTONIC_RAW), p0 = now(CLOCK_PROCESS_CPUTIME_ID),
                       c0 = now(CLOCK_THREAD_CPUTIME_ID);
            for (unsigned i = 0; i < n; ++i) {
                if (!k) {
                    count += cpu.decode(i).size() / 16;
                    ++completed;
                } else {
                    gpu.submit(i, i % 3, [&, i](const MetalTimings& t) {
                        ensure(t.executions == 1 && completed == i, "Unexpected output order");
                        count += table[i].count;
                        ++completed;
                        device += t.deviceMs;
                    });
                    if (k == 1)
                        gpu.drain();
                }
            }
            if (k)
                gpu.drain();
            const auto thread = now(CLOCK_THREAD_CPUTIME_ID) - c0;
            const auto process = now(CLOCK_PROCESS_CPUTIME_ID) - p0;
            const auto wall = now(CLOCK_MONOTONIC_RAW) - t0;
            ensure(completed == n && count == records, "Incomplete pass");
            std::printf("%u,%u,%s,%u,%llu,%.6f,%.6f,%.6f,%.6f\n", p, j, labels[k], n,
                        static_cast<unsigned long long>(count), thread, process, wall, device);
        }
    }
    return 0;
}
static unsigned number(const char* s) {
    ensure(s && *s, "Empty count");
    unsigned n = 0;
    for (; *s; ++s) {
        ensure(*s >= '0' && *s <= '9' && n <= 500, "Invalid count");
        n = 10 * n + unsigned(*s - '0');
    }
    return n;
}
int main(int argc, char** argv) try {
    ensure(argc >= 3 && argc <= 5, "Usage: wsp-metal-check kernel.metal stream.wsp "
                                   "[passes [seeks] | --throughput [passes]]");
    pthread_set_qos_class_self_np(QOS_CLASS_USER_INITIATED, 0);
    if (argc >= 4 && !std::strcmp(argv[3], "--throughput"))
        return throughput(argv[2], argv[1], argc > 4 ? number(argv[4]) : 6);
    const unsigned passes = argc > 3 ? number(argv[3]) : 1, seeks = argc > 4 ? number(argv[4]) : 0;
    ensure(passes && passes <= 100 && seeks <= 5000, "Invalid pass count");
    control::Decoder baseline(argv[2]);
#ifdef WIND_CONTROL
    Decoder current(argv[2]);
    constexpr unsigned readers = 4;
#else
    constexpr unsigned readers = 3;
#endif
    MetalDecoder host(argv[2], argv[1], 3, false), gpu(argv[2], argv[1], 3, true);
    auto& index = gpu.index();
    ensure(index.size() == baseline.index().size(), "Wrong drawing count");
    const unsigned n = unsigned(index.size());
    constexpr const char* names[] = {"cpu", "sort", "scan", "updated"};
    std::fprintf(
        stdout,
        "pass,index,records,method,cpu_ms,process_ms,wall_ms,prepare_ms,submit_ms,compute_ms\n");
    unsigned long long records = 0;
    for (unsigned p = 0; p < passes; ++p)
        for (unsigned i = 0; i < n; ++i) {
            auto& e = index[i];
            auto& row = baseline.index()[i];
            ensure(e.count == row.count && e.frame == row.frame && e.hold == row.hold &&
                       e.crc == row.crc && e.lens == row.lens,
                   "Changed timeline");
            const Bytes* original = nullptr;
            std::array<MetalTimings, readers> t{};
            double process[readers]{};
#ifdef WIND_CONTROL
            const Bytes* updated = nullptr;
#endif
            for (unsigned j = 0; j < readers; ++j) {
                unsigned k = (i + p + j) % readers;
                double proc = now(CLOCK_PROCESS_CPUTIME_ID), wall = now(CLOCK_MONOTONIC_RAW),
                       cpu = now(CLOCK_THREAD_CPUTIME_ID);
                if (k == 0)
                    original = &baseline.decode(i);
#ifdef WIND_CONTROL
                else if (k == 3)
                    updated = &current.decode(i);
#endif
                else
                    t[k] = (k == 1 ? host : gpu).decode(i, i % 3);
                t[k].cpuMs = now(CLOCK_THREAD_CPUTIME_ID) - cpu;
                t[k].wallMs = now(CLOCK_MONOTONIC_RAW) - wall;
                process[k] = now(CLOCK_PROCESS_CPUTIME_ID) - proc;
            }
            ensure(original && original->size() == 16ull * e.count, "Wrong decoded length");
#ifdef WIND_CONTROL
            ensure(updated && *updated == *original, "CPU reader changed a drawing");
#endif
            verify(gpu, i % 3, *original);
            verify(host, i % 3, *original);
            records += e.count;
            for (unsigned k = 0; k < readers; k++) {
                auto a = t[k];
                std::printf("%u,%u,%u,%s,%.6f,%.6f,%.6f,%.6f,%.6f,%.6f\n", p, i, e.count, names[k],
                            a.cpuMs, process[k], a.wallMs, a.prepareMs, a.submitMs, a.deviceMs);
            }
        }
    uint32_t r = 0x2d08124d;
    for (unsigned s = 0; s < seeks; ++s) {
        r = r * 1664525 + 1013904223;
        unsigned i = s == 0 ? n - 1 : s == 1 ? 0 : r % n;
        gpu.decode(i, s % 3);
        verify(gpu, s % 3, baseline.decode(i));
    }
    std::fprintf(stderr,
                 "PASS %u drawings x %u, %llu records per GPU route, %u additional seeks, all "
                 "bytes/metadata/padding exact\n",
                 n, passes, records, seeks);
    return 0;
} catch (const std::exception& e) {
    std::fprintf(stderr, "ERROR %s\n", e.what());
    return 1;
}
