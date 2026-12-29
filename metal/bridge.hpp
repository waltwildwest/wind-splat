// SPDX-License-Identifier: MIT
#pragma once
#include "stream.hpp"
#ifndef GL_SILENCE_DEPRECATION
#define GL_SILENCE_DEPRECATION
#endif
#include <IOSurface/IOSurface.h>
#include <OpenGL/CGLIOSurface.h>
#include <OpenGL/OpenGL.h>
#include <OpenGL/gl3.h>
#include <time.h>

namespace windsplat {
// Compatibility renderer on macOS. GL_RECTANGLE is required by CGL for
// IOSurface. Copy on the GPU into a normal GL_TEXTURE_2D so the material
// can keep its existing nearest-sampled, integer texelFetch addressing.
class GLBridge {
    struct Binding {
        GLuint texture = 0, fbo = 0;
        GLsync fence = nullptr;
    };
    struct Restore {
        GLint read, draw, rect, dest;
        Restore() {
            glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &read);
            glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &draw);
            glGetIntegerv(GL_TEXTURE_BINDING_RECTANGLE, &rect);
            glGetIntegerv(GL_TEXTURE_BINDING_2D, &dest);
        }
        ~Restore() {
            glBindFramebuffer(GL_READ_FRAMEBUFFER, read);
            glBindFramebuffer(GL_DRAW_FRAMEBUFFER, draw);
            glBindTexture(GL_TEXTURE_RECTANGLE, rect);
            glBindTexture(GL_TEXTURE_2D, dest);
        }
    };
    CGLContextObj context = nullptr;
    MetalStream& stream;
    std::vector<Binding> slots;
    // Two output textures permit two outstanding GPU copies. Retire them
    // in submission order, irrespective of which source slots were used.
    unsigned inflight[2]{}, active = 0;
    static double cpuUs() { return clock_gettime_nsec_np(CLOCK_THREAD_CPUTIME_ID) * .001; }
    static double wallUs() { return clock_gettime_nsec_np(CLOCK_MONOTONIC_RAW) * .001; }
    void current() {
        auto c = CGLGetCurrentContext();
        if (!c || (context && context != c))
            throw std::runtime_error(
                "Use the same current Compatibility GL context on the render thread");
        if (!context)
            context = CGLRetainContext(c);
    }
    void init(unsigned j) {
        Binding& b = slots.at(j);
        if (b.fbo)
            return;
        glGenTextures(1, &b.texture);
        glBindTexture(GL_TEXTURE_RECTANGLE, b.texture);
        glTexParameteri(GL_TEXTURE_RECTANGLE, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_RECTANGLE, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        auto error = CGLTexImageIOSurface2D(context, GL_TEXTURE_RECTANGLE, GL_RGBA8, 2048,
                                            stream.height(), GL_BGRA, GL_UNSIGNED_INT_8_8_8_8_REV,
                                            static_cast<IOSurfaceRef>(stream.surface(j)), 0);
        if (error)
            throw std::runtime_error(CGLErrorString(error));
        glGenFramebuffers(1, &b.fbo);
        glBindFramebuffer(GL_FRAMEBUFFER, b.fbo);
        glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_RECTANGLE,
                               b.texture, 0);
        glReadBuffer(GL_COLOR_ATTACHMENT0);
        if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE)
            throw std::runtime_error("Incomplete shared read framebuffer");
    }
    void collect(unsigned i, bool wait) {
        auto& b = slots[i];
        if (!b.fence)
            return;
        auto result = glClientWaitSync(b.fence, wait ? GL_SYNC_FLUSH_COMMANDS_BIT : 0,
                                       wait ? 1000000000ull : 0);
        if (result == GL_TIMEOUT_EXPIRED && !wait)
            return;
        if (result != GL_ALREADY_SIGNALED && result != GL_CONDITION_SATISFIED)
            throw std::runtime_error("GL surface fence did not signal");
        glDeleteSync(b.fence);
        b.fence = nullptr;
        stream.release(i);
    }

  public:
    double transferUs = 0, transferCpuUs = 0, slowestUs = 0;
    uint64_t forced = 0, submitted = 0, priorGLErrors = 0;
    explicit GLBridge(MetalStream& source) : stream(source), slots(source.budget().slots) {}
    ~GLBridge() {
        // Normal teardown happens on the same thread before the GL context closes.
        if (!context)
            return;
        if (CGLGetCurrentContext() == context) {
            for (auto& b : slots) {
                if (b.fence)
                    glDeleteSync(b.fence);
                if (b.fbo)
                    glDeleteFramebuffers(1, &b.fbo);
                if (b.texture)
                    glDeleteTextures(1, &b.texture);
            }
        }
        CGLReleaseContext(context);
    }
    void warm() {
        current();
        Restore restore;
        for (unsigned j = 0; j < slots.size(); j++)
            init(j);
    }
    void poll(bool drain = false) {
        if (!context)
            return;
        current();
        while (active) {
            collect(inflight[0], drain);
            if (slots[inflight[0]].fence)
                break;
            inflight[0] = inflight[1];
            --active;
        }
    }
    void present(int i, GLuint name, bool isolated = false) {
        current();
        poll();
        if (active == 2) {
            // A backward seek might keep the entire ready window in range.
            // Never let a third lease borrow the last free producer slot.
            ++forced;
            collect(inflight[0], true);
            inflight[0] = inflight[1];
            --active;
        }
        unsigned slot = stream.take(i, isolated);
        double begin = wallUs(), c = cpuUs();
        try {
            Restore restore;
            if (!name || !glIsTexture(name))
                throw std::runtime_error("Invalid Godot OpenGL texture");
            // Some engine setups leave a GL error before entering the extension.
            // Do not attribute it to our copy.
            if (glGetError() != GL_NO_ERROR)
                ++priorGLErrors;
            init(slot);
            auto& b = slots[slot];
            glBindFramebuffer(GL_FRAMEBUFFER, b.fbo);
            glBindTexture(GL_TEXTURE_2D, name);
            glCopyTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 0, 0, 2048, stream.height());
            if (glGetError() != GL_NO_ERROR)
                throw std::runtime_error("GPU copy to Godot failed");
            b.fence = glFenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0);
            if (!b.fence)
                throw std::runtime_error("Cannot fence the GPU copy");
            inflight[active++] = slot;
            submitted++;
        } catch (...) {
            glFinish();
            stream.release(slot);
            throw;
        }
        double us = wallUs() - begin;
        transferCpuUs += cpuUs() - c;
        transferUs += us;
        slowestUs = std::max(slowestUs, us);
    }
};
} // namespace windsplat
