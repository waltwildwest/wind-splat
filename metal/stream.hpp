// SPDX-License-Identifier: MIT
#pragma once
#include "decoder.hpp"
#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <exception>
#include <mutex>
#include <pthread.h>
#include <stdexcept>
#include <thread>

namespace windsplat {
struct StreamStats {
    uint64_t requests = 0, waits = 0, waitUs = 0, longestUs = 0, peak = 0, discarded = 0;
    MetalTimings total;
    double slowMs = 0;
};
// Single producer, single consumer. The producer never enters Godot or GL.
// The consumer releases a lease only after its graphics fence has signalled.
class MetalStream {
    struct Slot {
        enum Phase { Free, Writing, Ready, Leased } phase = Free;
        int id = -1;
    };
    MetalDecoder decoder;
    std::vector<Slot> slots;
    int depth, first = 0, end = 0;
    unsigned leases = 0;
    mutable std::mutex mutex;
    std::condition_variable cv;
    std::thread worker;
    bool stop = false;
    std::exception_ptr error;
    StreamStats stats;
    bool valid(int i) const { return i >= 0 && i < int(index().size()); }
    int find(int id) const {
        for (unsigned j = 0; j < slots.size(); ++j)
            if (slots[j].phase == Slot::Ready && slots[j].id == id)
                return int(j);
        return -1;
    }
    int freeSlot() const {
        for (unsigned j = 0; j < slots.size(); ++j)
            if (slots[j].phase == Slot::Free)
                return int(j);
        return -1;
    }
    void window(int id, int count = -1) {
        first = id;
        end = std::min<int>(int(index().size()), id + (count < 0 ? depth : count));
        for (auto& s : slots)
            if (s.phase == Slot::Ready && (s.id < first || s.id >= end)) {
                s.phase = Slot::Free;
                stats.discarded++;
            }
        cv.notify_all();
    }
    int next() const {
        for (int i = first; i < end; i++)
            if (find(i) < 0)
                return i;
        return -1;
    }
    bool waiting = false;
    bool overlap;
    int availableJob() const {
        for (int i = first; i < end; i++) {
            if (find(i) >= 0)
                continue;
            bool submitted = false;
            for (auto& s : slots)
                if (s.phase == Slot::Writing && s.id == i)
                    submitted = true;
            if (!submitted)
                return i;
        }
        return -1;
    }
    void publish(int slot, int id, const MetalTimings& t) {
        std::lock_guard<std::mutex> lock(mutex);
        stats.total.prepareMs += t.prepareMs;
        stats.total.submitMs += t.submitMs;
        stats.total.cpuMs += t.cpuMs;
        stats.total.deviceMs += t.deviceMs;
        stats.total.wallMs += t.wallMs;
        stats.total.executions += t.executions;
        stats.slowMs = std::max(stats.slowMs, t.wallMs);
        if (id >= first && id < end) {
            slots[slot].phase = Slot::Ready;
            uint64_t live = 0;
            for (auto& q : slots)
                if (q.phase == Slot::Ready)
                    live += 16ull * index()[q.id].count;
            stats.peak = std::max(stats.peak, live);
        } else {
            slots[slot].phase = Slot::Free;
            stats.discarded++;
        }

        cv.notify_all();
    }
    void work() {
        pthread_set_qos_class_self_np(QOS_CLASS_USER_INITIATED, 0);
        std::unique_lock<std::mutex> lk(mutex);
        for (;;) {
            cv.wait(lk, [&] {
                return stop || decoder.pending() || (freeSlot() >= 0 && availableJob() >= 0);
            });
            if (stop)
                return;
            int slot = freeSlot(), id = availableJob();
            // Publish immediately under demand. While building lookahead
            // we can consume the next packet before the device barrier.
            bool drain = decoder.pending() && (slot < 0 || id < 0 || waiting || !overlap);
            if (!drain)
                slots[slot] = {Slot::Writing, id};
            lk.unlock();
            try {
                if (drain)
                    decoder.drain();
                else
                    decoder.submit(id, slot, [this, slot, id](const MetalTimings& t) {
                        publish(slot, id, t);
                    });
            } catch (...) {
                lk.lock();
                error = std::current_exception();
                cv.notify_all();
                return;
            }
            lk.lock();
        }
    }
    void ensure(int i) const {
        if (!valid(i))
            throw std::out_of_range("Invalid drawing index");
        if (error)
            std::rethrow_exception(error);
    }
    static unsigned numSlots(unsigned lead) {
        if (!lead)
            return 0; // choose a bounded horizon from the timeline
        if (lead > 8)
            throw std::invalid_argument("Invalid lookahead");
        return lead + 2;
    }

  public:
    MetalStream(const std::string& path, const std::string& kernel, unsigned lead, bool deviceDepth,
                bool pipeline = true, bool startAtZero = true)
        : decoder(path, kernel, numSlots(lead), deviceDepth), slots(decoder.budget().slots),
          depth(int(slots.size()) - 2), overlap(pipeline) {
        if (startAtZero)
            window(0);
        worker = std::thread(&MetalStream::work, this);
    }
    ~MetalStream() {
        {
            std::lock_guard<std::mutex> lk(mutex);
            stop = true;
            cv.notify_all();
        }
        if (worker.joinable())
            worker.join();
    }
    const std::vector<Entry>& index() const { return decoder.index(); }
    unsigned height() const { return decoder.height(); }
    void* surface(unsigned i) const { return decoder.surface(i); }
    MetalBudget budget() const { return decoder.budget(); }
    StreamStats counters() const {
        std::lock_guard<std::mutex> lk(mutex);
        return stats;
    }
    bool ready(int i) const {
        std::lock_guard<std::mutex> lk(mutex);
        ensure(i);
        return find(i) >= 0;
    }
    // At most two active consumer leases are allowed. The remaining
    // slots belong to the complete lookahead window, even on a seek.
    void prefetch(int i, bool prime = false) {
        std::unique_lock<std::mutex> lk(mutex);
        ensure(i);
        window(i);
        if (prime) {
            cv.wait(lk, [&] { return error || next() < 0; });
            ensure(i);
        }
    }
    unsigned take(int i, bool isolated = false) {
        std::unique_lock<std::mutex> lk(mutex);
        ensure(i);
        if (leases >= 2)
            throw std::logic_error("Release a surface before acquiring a third lease");
        window(i, isolated ? 1 : depth);
        stats.requests++;
        int slot = find(i);
        if (slot < 0) {
            auto t0 = std::chrono::steady_clock::now();
            waiting = true;
            cv.wait(lk, [&] { return error || find(i) >= 0; });
            waiting = false;
            ensure(i);
            slot = find(i);
            stats.waits++;
            uint64_t elapsed = std::chrono::duration_cast<std::chrono::microseconds>(
                                   std::chrono::steady_clock::now() - t0)
                                   .count();
            stats.waitUs += elapsed;
            stats.longestUs = std::max(stats.longestUs, elapsed);
        }
        slots[slot].phase = Slot::Leased;
        ++leases;
        window(i + 1, isolated ? 0 : depth);
        return unsigned(slot);
    }
    void release(unsigned slot) {
        std::lock_guard<std::mutex> lk(mutex);
        auto& s = slots.at(slot);
        if (s.phase != Slot::Leased)
            throw std::logic_error("Invalid surface release");
        s.phase = Slot::Free;
        --leases;
        cv.notify_all();
    }
};
} // namespace windsplat
