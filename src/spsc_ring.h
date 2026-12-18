#ifndef __SRT_MOD_SPSC_RING_H__
#define __SRT_MOD_SPSC_RING_H__

// Lock-free single-producer / single-consumer ring of floats. The producer
// (JACK process callback) never blocks or allocates.

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstring>
#include <vector>

class SpscRing {
public:
    explicit SpscRing(size_t min_capacity) {
        size_t cap = 1;
        while (cap < min_capacity) cap <<= 1;
        buf.assign(cap, 0.0f);
        mask = cap - 1;
    }

    size_t capacity() const { return mask + 1; }

    size_t readable() const {
        return head.load(std::memory_order_acquire) - tail.load(std::memory_order_relaxed);
    }

    // producer: all-or-nothing write, returns false if there is no room
    bool push(const float* data, size_t n) {
        size_t h = head.load(std::memory_order_relaxed);
        size_t t = tail.load(std::memory_order_acquire);
        if (capacity() - (h - t) < n) return false;
        copy_in(h, data, n);
        head.store(h + n, std::memory_order_release);
        return true;
    }

    // producer: reserve-free variant that writes channel-interleaved data
    // from planar JACK port buffers
    bool push_interleaved(float* const* planes, size_t channels, size_t frames) {
        size_t n = channels * frames;
        size_t h = head.load(std::memory_order_relaxed);
        size_t t = tail.load(std::memory_order_acquire);
        if (capacity() - (h - t) < n) return false;
        for (size_t f = 0; f < frames; f++)
            for (size_t c = 0; c < channels; c++)
                buf[(h + f * channels + c) & mask] = planes[c][f];
        head.store(h + n, std::memory_order_release);
        return true;
    }

    // consumer
    size_t pop(float* out, size_t n) {
        size_t t = tail.load(std::memory_order_relaxed);
        size_t h = head.load(std::memory_order_acquire);
        n = std::min(n, h - t);
        size_t first = std::min(n, capacity() - (t & mask));
        memcpy(out, &buf[t & mask], first * sizeof(float));
        memcpy(out + first, &buf[0], (n - first) * sizeof(float));
        tail.store(t + n, std::memory_order_release);
        return n;
    }

    // consumer
    void discard() {
        tail.store(head.load(std::memory_order_acquire), std::memory_order_release);
    }

private:
    void copy_in(size_t h, const float* data, size_t n) {
        size_t first = std::min(n, capacity() - (h & mask));
        memcpy(&buf[h & mask], data, first * sizeof(float));
        memcpy(&buf[0], data + first, (n - first) * sizeof(float));
    }

    std::vector<float> buf;
    size_t mask;
    std::atomic<size_t> head{0};
    std::atomic<size_t> tail{0};
};

#endif
