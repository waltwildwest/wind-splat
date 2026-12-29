// SPDX-License-Identifier: MIT
#pragma once
// One consumer. Each worker owns a private decoder and the complete set of
// deltas for each of its keys. Play, prime and seek share one bounded ring.
#include "windsplat/codec.hpp"
#include <algorithm>
#include <array>
#include <chrono>
#include <condition_variable>
#include <exception>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <thread>
#if defined(__APPLE__)
#include <pthread/qos.h>
#endif

namespace windsplat::example {
struct PlaybackStats {
    std::int64_t calls = 0, waits = 0, wait_us = 0, longest_us = 0, peak = 0;
    unsigned workers = 0;
};
class Prefetch {
    struct Slot {
        int id = -1;
        Bytes bytes;
        std::exception_ptr error;
    };
    static constexpr int capacity = 8;
    static constexpr size_t budget = 32u << 20;
    std::array<std::unique_ptr<Decoder>, 2> readers;
    std::array<std::thread, 2> jobs;
    std::array<Slot, capacity> pages;
    std::vector<unsigned char> owner;
    int begin = 0, end = 0;
    // Logical queue size is controlled by budget. Cap retained capacity
    // separately so a single enormous drawing cannot pin eight huge pages.
    size_t highWater = 0;
    mutable std::mutex mutex;
    std::condition_variable cv;
    bool closing = false;
    PlaybackStats counters;
    bool valid(int i) const { return i >= 0 && i < int(owner.size()); }
    void prioritize(int i) {
        begin = end = i;
        size_t total = 0;
        int depth = counters.workers == 1 ? 6 : capacity;
        for (; valid(end) && end - i < depth; ++end) {
            total += size_t(index()[end].count) * readers[0]->options().stride;
            if (end != i && total > budget)
                break;
        }
        for (auto& p : pages)
            if (p.id >= 0 && (p.id < begin || p.id >= end))
                p = Slot{};
        cv.notify_all();
    }
    int next(unsigned worker) const {
        for (int i = begin; i < end; ++i)
            if (owner[i] == worker && pages[i % capacity].id != i)
                return i;
        return -1;
    }
    void loop(unsigned worker) {
#if defined(__APPLE__)
        // This queue feeds a running cutscene, even in an embedded view.
        pthread_set_qos_class_self_np(QOS_CLASS_USER_INITIATED, 0);
#endif
        std::unique_lock<std::mutex> lock(mutex);
        for (;;) {
            cv.wait(lock, [&] { return closing || next(worker) >= 0; });
            if (closing)
                return;
            int i = next(worker);
            // Reuse a page returned by the consumer. A worker owns the
            // buffer exclusively during the copy, outside the queue lock.
            Slot p;
            auto& empty = pages[i % capacity];
            if (empty.id < 0)
                p.bytes.swap(empty.bytes);
            lock.unlock();
            p.id = i;
            try {
                p.bytes.reserve(highWater);
                p.bytes = readers[worker]->decode(i);
            } catch (...) {
                p.error = std::current_exception();
            }
            lock.lock();
            if (closing)
                return;
            // A seek may have cancelled or reprioritized this read.
            if (i == next(worker)) {
                pages[i % capacity] = std::move(p);
                std::int64_t total = 0;
                for (const auto& slot : pages)
                    total += slot.bytes.size();
                if (total > counters.peak)
                    counters.peak = total;
                cv.notify_all();
            }
        }
    }
    void stop() {
        {
            std::lock_guard<std::mutex> lock(mutex);
            closing = true;
        }
        cv.notify_all();
        for (auto& t : jobs)
            if (t.joinable())
                t.join();
    }

  public:
    explicit Prefetch(const std::string& path, unsigned maxWorkers = 2) {
        if (maxWorkers < 1 || maxWorkers > 2)
            throw std::invalid_argument("Worker limit must be 1 or 2");
        readers[0] = std::make_unique<Decoder>(path);
        const auto& entries = index();
        // Parallelize only dense WSP4 and later sequences with independent groups.
        // Small clips and the original reader profiles keep one worker.
        size_t keys = 0;
        unsigned peak = 0;
        for (unsigned i = 0; i < entries.size(); ++i) {
            keys += entries[i].key == i;
            if (entries[i].count > peak)
                peak = entries[i].count;
        }
        counters.workers =
            maxWorkers > 1 && readers[0]->version() >= 4 && keys > 1 && peak >= 131072 ? 2 : 1;
        if (counters.workers == 2) {
            readers[1] = std::make_unique<Decoder>(path);
            const auto& second = readers[1]->index();
            if (entries.size() != second.size() || readers[1]->version() != readers[0]->version())
                throw std::runtime_error("File changed at open");
            for (unsigned i = 0; i < entries.size(); ++i)
                if (second[i].key != entries[i].key || second[i].count != entries[i].count ||
                    second[i].packet_crc != entries[i].packet_crc ||
                    second[i].crc != entries[i].crc)
                    throw std::runtime_error("Drawing changed at open");
        }
        unsigned group = 0;
        for (unsigned i = 0; i < entries.size(); ++i) {
            if (i && entries[i].key == i)
                ++group;
            owner.push_back(group % counters.workers);
        }
        highWater = std::min<size_t>(peak * readers[0]->options().stride, budget / 6);
        prioritize(0);
        try {
            for (unsigned i = 0; i < counters.workers; ++i)
                jobs[i] = std::thread(&Prefetch::loop, this, i);
        } catch (...) {
            stop();
            throw;
        }
    }
    ~Prefetch() { stop(); }
    const std::vector<Entry>& index() const { return readers[0]->index(); }
    bool prefetch(int i) {
        std::lock_guard<std::mutex> lock(mutex);
        if (!valid(i))
            return false;
        prioritize(i);
        return true;
    }
    bool prime(int i) {
        std::unique_lock<std::mutex> lock(mutex);
        if (!valid(i))
            return false;
        prioritize(i);
        cv.wait(lock, [&] { return next(0) < 0 && next(1) < 0; });
        for (const auto& p : pages)
            if (p.error)
                return false;
        return true;
    }
    bool ready(int i) const {
        std::lock_guard<std::mutex> lock(mutex);
        return valid(i) && pages[i % capacity].id == i && !pages[i % capacity].error;
    }
    PlaybackStats stats() const {
        std::lock_guard<std::mutex> lock(mutex);
        return counters;
    }
    Bytes get(int i) {
        Bytes page;
        get(i, page);
        return page;
    }
    // A consumer can return its previous page for use on a later drawing.
    void get(int i, Bytes& page) {
        std::unique_lock<std::mutex> lock(mutex);
        if (!valid(i))
            throw std::out_of_range("Drawing index");
        prioritize(i);
        ++counters.calls;
        auto& slot = pages[i % capacity];
        if (slot.id != i) {
            ++counters.waits;
            const auto start = std::chrono::steady_clock::now();
            cv.wait(lock, [&] { return slot.id == i; });
            auto us = std::chrono::duration_cast<std::chrono::microseconds>(
                          std::chrono::steady_clock::now() - start)
                          .count();
            counters.wait_us += us;
            if (us > counters.longest_us)
                counters.longest_us = us;
        }
        auto error = slot.error;
        page.swap(slot.bytes);
        slot.id = -1;
        slot.error = {};
        slot.bytes.clear();
        if (slot.bytes.capacity() > highWater)
            slot.bytes = Bytes{};
        prioritize(i + 1);
        if (error)
            std::rethrow_exception(error);
    }
};
} // namespace windsplat::example
