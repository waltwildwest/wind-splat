// SPDX-License-Identifier: MIT
#include "decoder.hpp"
#include "input.hpp"
#import <Foundation/Foundation.h>
#import <IOSurface/IOSurface.h>
#import <Metal/Metal.h>
#include <algorithm>
#include <array>
#include <stdexcept>
#include <time.h>

namespace windsplat {
namespace {
using Buffer = id<MTLBuffer>;
using Texture = id<MTLTexture>;
using Kernel = id<MTLComputePipelineState>;
constexpr unsigned block = 256, bins = 128, tile = 512, columns = 512;
constexpr unsigned divUp(unsigned v, unsigned d) { return (v + d - 1) / d; }
static void require(bool ok, const char* detail) {
    if (!ok)
        throw std::runtime_error(detail);
}
static void metalError(NSError* error, const char* detail) {
    throw std::runtime_error(error ? error.localizedDescription.UTF8String : detail);
}
static double threadMs() { return clock_gettime_nsec_np(CLOCK_THREAD_CPUTIME_ID) * 1.e-6; }
static double wallMs() { return clock_gettime_nsec_np(CLOCK_MONOTONIC_RAW) * 1.e-6; }

// Table for one 16-byte CRC and bytewise shifts by 16*2^k bytes.
// CRC32 starts with ones only for the very first non-padding record.
static std::vector<uint32_t> crcTables() {
    auto step = [](uint32_t v) {
        for (int k = 0; k < 8; k++)
            v = (v >> 1) ^ ((v & 1) ? 0xedb88320u : 0u);
        return v;
    };
    std::vector<uint32_t> table(4096 + 24 * 1024);
    for (unsigned j = 0; j < 256; j++) {
        uint32_t v = j;
        for (int i = 15; i >= 0; i--)
            table[256 * i + j] = v = step(v);
    }
    std::array<uint32_t, 32> mat{};
    for (unsigned bit = 0; bit < 32; bit++) {
        uint32_t v = 1u << bit;
        for (int k = 0; k < 16; k++)
            v = step(v);
        mat[bit] = v;
    }
    for (unsigned k = 0; k < 24; k++) {
        const auto old = mat;
        auto shift = [&](uint32_t v) {
            uint32_t r = 0;
            for (unsigned i = 0; i < 32; i++)
                if ((v >> i) & 1)
                    r ^= old[i];
            return r;
        };
        for (unsigned b = 0; b < 4; b++)
            for (uint32_t x = 0; x < 256; x++)
                table[4096 + 1024 * k + 256 * b + x] = shift(x << (8 * b));
        for (unsigned i = 0; i < 32; i++)
            mat[i] = shift(old[i]);
    }
    return table;
}
struct Args {
    uint32_t n, start, count, groups, shift, patches, capacity, crcGroups;
};
struct Dispatch {
    id<MTLComputeCommandEncoder> pass;
    void use(Kernel kernel, const Args& args, std::initializer_list<Buffer> list) {
        [pass setComputePipelineState:kernel];
        [pass setBytes:&args length:sizeof(args) atIndex:0];
        NSUInteger i = 1;
        for (auto item : list)
            [pass setBuffer:item offset:0 atIndex:i++];
    }
    void run(unsigned groups, unsigned threads = block) {
        [pass dispatchThreadgroups:MTLSizeMake(groups, 1, 1)
             threadsPerThreadgroup:MTLSizeMake(threads, 1, 1)];
    }
};
} // namespace

struct MetalDecoder::Impl {
    ComputeInput input;
    bool deviceDepth;
    unsigned key = UINT32_MAX, capacity = 0, rows = 0;
    MetalBudget bytes;
    id<MTLDevice> gpu;
    id<MTLCommandQueue> queue;
    Kernel slopeRuns, depthRuns, carries, finishDepth, hostDepth, rankBins, binStarts, digitStarts,
        distribute, exceptions, pack, finishCRC;
    Buffer keyInput, deltaInput, patches, baseSurface, workingSurface, pairsA, pairsB, rank, hist,
        offsets, slope, depth, partial, zPartial, table, crcA, crcB, result;
    std::vector<Texture> targets;
    Impl(const std::string& path, const std::string& shader, unsigned slots, bool depthOnGpu)
        : input(path), deviceDepth(depthOnGpu) {
        @autoreleasepool {
            require(slots <= 10, "Invalid explicit slot count");
            gpu = MTLCreateSystemDefaultDevice();
            require(gpu && gpu.hasUnifiedMemory, "Requires a unified-memory Metal device");
            queue = [gpu newCommandQueue];
            require(queue, "No Metal queue");
            NSError* problem = nil;
            NSString* source =
                [NSString stringWithContentsOfFile:[NSString stringWithUTF8String:shader.c_str()]
                                          encoding:NSUTF8StringEncoding
                                             error:&problem];
            if (!source)
                metalError(problem, "Missing Metal source");
            auto library = [gpu newLibraryWithSource:source options:nil error:&problem];
            if (!library)
                metalError(problem, "Metal compilation failed");
            auto kernel = [&](NSString* name, unsigned required) {
                auto fn = [library newFunctionWithName:name];
                require(fn, "Missing kernel");
                auto ps = [gpu newComputePipelineStateWithFunction:fn error:&problem];
                if (!ps)
                    metalError(problem, "Pipeline creation failed");
                require(ps.threadExecutionWidth == 32 &&
                            ps.maxTotalThreadsPerThreadgroup >= required,
                        "Unsupported SIMD width or group size");
                return ps;
            };
            if (deviceDepth) {
                slopeRuns = kernel(@"slopeRuns", tile);
                depthRuns = kernel(@"depthRuns", tile);
                carries = kernel(@"carries", tile);
                finishDepth = kernel(@"finishDepth", block);
            } else
                hostDepth = kernel(@"hostDepth", block);
            rankBins = kernel(@"rankBins", block);
            binStarts = kernel(@"binStarts", block);
            digitStarts = kernel(@"digitStarts", block);
            distribute = kernel(@"distribute", block);
            exceptions = kernel(@"exceptions", block);
            pack = kernel(@"pack", block);
            finishCRC = kernel(@"finishCRC", block);
            unsigned n = 0, keys = 1, deltas = 1, i = 0;
            for (const auto& e : input.index()) {
                auto& peak = e.key == i ? keys : deltas;
                peak = std::max(peak, e.count);
                n = std::max(n, e.count);
                ++i;
            }
            rows = divUp(n, columns);
            capacity = rows * columns;
            require(capacity && capacity <= 1048576, "Invalid site capacity");
            if (!slots) {
                // Count actual starts in the densest 1.75 s. Long holds
                // do not consume extra memory. Bound both bytes and slots,
                // including the two additional presentation leases.
                const auto& rate = input.options();
                const auto& entries = input.index();
                const uint64_t divisor = uint64_t(rate.fps_den) * 4;
                bytes.targetTicks = (uint64_t(rate.fps_num) * 7 + divisor - 1) / divisor;
                unsigned high = 1, left = 0;
                for (unsigned right = 0; right < entries.size(); ++right) {
                    while (entries[right].frame - entries[left].frame >= bytes.targetTicks)
                        ++left;
                    high = std::max(high, right - left + 1);
                }
                const unsigned rounded = divUp(capacity * 16, 16384) * 16384;
                const unsigned limit = (112u << 20) / rounded;
                slots = std::min({high + 2, 50u, limit});
                require(slots >= 3, "Insufficient surface budget");
            }
            bytes.slots = slots;
            auto alloc = [&](size_t size, bool shared = false) -> Buffer {
                auto data = [gpu newBufferWithLength:std::max<size_t>(size, 4)
                                             options:shared ? MTLResourceStorageModeShared
                                                            : MTLResourceStorageModePrivate];
                require(data, "Metal allocation failed");
                (shared ? bytes.inputs : bytes.scratch) += data.allocatedSize;
                return data;
            };
            keyInput = alloc(keys * sizeof(ComputeSite), true);
            deltaInput = alloc(deltas * sizeof(ComputeSite), true);
            patches = alloc(std::max(1u, n / 4) * sizeof(ComputePatch), true);
            baseSurface = alloc(keys * 4);
            workingSurface = alloc(deltas * 4);
            pairsA = alloc(n * 4);
            pairsB = alloc(n * 4);
            // Within a 256-thread group the largest stable rank is 255.
            static_assert(block == 256, "Local ranks must fit in a byte");
            rank = alloc(n);
            hist = alloc(bins * divUp(n, block) * 4);
            offsets = alloc(bins * 4);
            if (deviceDepth) {
                // The two 32-bit sort arrays double as prefix scan storage.
                // finishDepth replaces each local depth with its sort key.
                slope = pairsB;
                depth = pairsA;
                // Neither radix scratch buffer is needed until the scans
                // finish. Both fit a 32-bit value per 512-site group.
                partial = hist;
                zPartial = rank;
            }

            auto constants = crcTables();
            table = alloc(constants.size() * 4, true);
            memcpy(table.contents, constants.data(), constants.size() * 4);
            // Packing happens after the final scatter. This reuses only
            // histogram and local-rank memory, never the sorted ordinals.
            crcA = hist;
            crcB = rank;
            result = alloc(4, true);
            constexpr unsigned width = columns * 4;
            auto desc =
                [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatBGRA8Unorm
                                                                   width:width
                                                                  height:rows
                                                               mipmapped:NO];
            desc.storageMode = MTLStorageModeShared;
            desc.usage = MTLTextureUsageShaderWrite | MTLTextureUsageShaderRead;
            for (unsigned s = 0; s < slots; s++) {
                IOSurfaceRef io = IOSurfaceCreate((__bridge CFDictionaryRef) @{
                    (id)kIOSurfaceWidth : @(width),
                    (id)kIOSurfaceHeight : @(rows),
                    (id)kIOSurfaceBytesPerElement : @4,
                    (id)kIOSurfaceBytesPerRow : @(4 * width),
                    (id)kIOSurfacePixelFormat : @(0x42475241u)
                });
                require(io, "Cannot create IOSurface");
                auto tex = [gpu newTextureWithDescriptor:desc iosurface:io plane:0];
                bytes.surfaces += IOSurfaceGetAllocSize(io);
                CFRelease(io);
                require(!bytes.targetTicks || bytes.surfaces <= (112u << 20),
                        "Metal surface budget exceeded");
                require(tex && tex.iosurface, "Cannot create shared texture");
                targets.push_back(tex);
            }
        }
    }
    struct Pending {
        unsigned index = 0;
        double startWall = 0;
        MetalTimings times;
        Completion complete;
        id<MTLCommandBuffer> cmd = nil;
    } pending;
    ~Impl() {
        if (pending.cmd)
            [pending.cmd waitUntilCompleted];
    }
    void finish() {
        if (!pending.cmd)
            return;
        @autoreleasepool {
            double start = threadMs();
            auto cmd = pending.cmd;
            pending.cmd = nil;
            auto& e = input.index()[pending.index];
            if (cmd.status != MTLCommandBufferStatusCompleted)
                [cmd waitUntilCompleted];
            if (cmd.status != MTLCommandBufferStatusCompleted) {
                key = UINT32_MAX;
                metalError(cmd.error, "Metal execution failed");
            }
            auto& t = pending.times;
            t.deviceMs += 1000. * (cmd.GPUEndTime - cmd.GPUStartTime);
            t.executions++;
            const auto actual = ~*static_cast<const uint32_t*>(result.contents);
            if (actual != e.crc) {
                key = UINT32_MAX;
                throw std::runtime_error("GPU checksum mismatch at " +
                                         std::to_string(pending.index));
            }
            t.cpuMs += threadMs() - start;
            t.wallMs = wallMs() - pending.startWall;
            auto complete = std::move(pending.complete);
            if (complete)
                complete(t);
        }
    }
    void execute(unsigned index, unsigned slot, Completion callback, MetalTimings timing = {}) {
        @autoreleasepool {
            double startWall = wallMs(), startCpu = threadMs(), bill = 0;
            const auto& e = input.index().at(index);
            Texture texture = targets.at(slot);
            bool anchor = e.key == index;
            if (anchor)
                key = UINT32_MAX;
            Buffer src = anchor ? keyInput : deltaInput;
            Buffer done = anchor ? baseSurface : workingSurface;
            double t0 = threadMs();
            auto frame = input.prepare(index, (ComputeSite*)src.contents,
                                       (const ComputeSite*)keyInput.contents,
                                       (ComputePatch*)patches.contents, deviceDepth, [&] {
                                           if (pending.cmd) {
                                               double begin = threadMs();
                                               finish();
                                               bill = threadMs() - begin;
                                           }
                                       });
            double t1 = threadMs();
            timing.prepareMs += t1 - t0 - bill;
            auto cmd = [queue commandBuffer];
            require(cmd, "No command buffer");
            auto pass = [cmd computeCommandEncoder];
            require(pass, "No compute encoder");
            Dispatch encode{pass};
            Args u{frame.count, 0, 0, 0, 0, frame.patches, capacity, divUp(frame.count, block)};
            auto layer = [&](unsigned start, unsigned count) {
                if (!count)
                    return;
                u.start = start;
                u.count = count;
                u.groups = divUp(count, tile);
                encode.use(slopeRuns, u, {src, baseSurface, done, slope, partial});
                encode.run(u.groups, tile);
                u.shift = 0x00ff00ff;
                encode.use(carries, u, {partial});
                encode.run(1, tile);
                encode.use(depthRuns, u, {src, done, slope, partial, depth, zPartial});
                encode.run(u.groups, tile);
                u.shift = 0xffff;
                encode.use(carries, u, {zPartial});
                encode.run(1, tile);
                encode.use(finishDepth, u, {src, done, depth, zPartial});
                encode.run(divUp(count, block));
            };
            if (deviceDepth) {
                layer(0, frame.split);
                layer(frame.split, frame.count - frame.split);
            } else {
                encode.use(hostDepth, u, {src, done, pairsA});
                encode.run(u.crcGroups);
            }
            u.groups = u.crcGroups;
            Buffer a = pairsA, b = pairsB;
            for (u.shift = 0; u.shift < 19; u.shift += 7) {
                encode.use(rankBins, u, {a, hist, rank});
                encode.run(u.groups);
                encode.use(binStarts, u, {hist, offsets});
                encode.run(bins);
                [pass setComputePipelineState:digitStarts];
                [pass setBuffer:offsets offset:0 atIndex:0];
                encode.run(1);
                encode.use(distribute, u, {a, hist, offsets, rank, b});
                encode.run(u.groups);
                Buffer temp = a;
                a = b;
                b = temp;
            }
            if (frame.patches) {
                encode.use(exceptions, u, {patches, a});
                encode.run(divUp(u.patches, block));
            }
            encode.use(pack, u, {src, done, a, patches, table, crcA});
            [pass setTexture:texture atIndex:0];
            encode.run(capacity / block);
            u.count = u.crcGroups;
            u.shift = 8;
            Buffer checksum = crcA;
            for (;;) {
                u.groups = divUp(u.count, block);
                encode.use(finishCRC, u, {checksum, table, u.groups == 1 ? result : crcB});
                encode.run(u.groups);
                if (u.groups == 1)
                    break;
                u.count = u.groups;
                u.shift += 8;
                checksum = crcB;
            }
            [pass endEncoding];
            [cmd commit];
            timing.submitMs += threadMs() - t1;
            timing.cpuMs += threadMs() - startCpu - bill;
            pending = {index, startWall - timing.wallMs, timing, std::move(callback), cmd};
            if (anchor)
                key = index;
        }
    }
};
MetalDecoder::MetalDecoder(const std::string& path, const std::string& shader, unsigned slots,
                           bool depth)
    : impl(std::make_unique<Impl>(path, shader, slots, depth)) {}
MetalDecoder::~MetalDecoder() = default;
unsigned MetalDecoder::height() const { return impl->rows; }
MetalBudget MetalDecoder::budget() const { return impl->bytes; }
const std::vector<Entry>& MetalDecoder::index() const { return impl->input.index(); }
void* MetalDecoder::surface(unsigned slot) const { return impl->targets.at(slot).iosurface; }
void MetalDecoder::submit(unsigned i, unsigned slot, Completion complete) {
    auto key = index().at(i).key;
    MetalTimings pre;
    if (key != i && impl->key != key) {
        impl->execute(key, slot, [&](const MetalTimings& t) { pre = t; });
        impl->finish();
    }
    impl->execute(i, slot, std::move(complete), pre);
}
void MetalDecoder::drain() { impl->finish(); }
bool MetalDecoder::pending() const { return impl->pending.cmd != nil; }
MetalTimings MetalDecoder::decode(unsigned i, unsigned slot) {
    MetalTimings t;
    submit(i, slot, [&](const MetalTimings& job) { t = job; });
    drain();
    return t;
}
Bytes MetalDecoder::readback(unsigned slot) const {
    auto tex = impl->targets.at(slot);
    Bytes out(impl->capacity * 16);
    [tex getBytes:out.data()
        bytesPerRow:8192
         fromRegion:MTLRegionMake2D(0, 0, 2048, impl->rows)
        mipmapLevel:0];
    for (unsigned i = 0; i < out.size(); i += 4)
        std::swap(out[i], out[i + 2]);
    return out;
}
} // namespace windsplat
