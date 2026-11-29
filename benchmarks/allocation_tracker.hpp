#pragma once

#include <artaxerces/parser.hpp>
#include <algorithm>
#include <cstdlib>
#include <new>

struct AllocationTracker {
    struct alignas(std::max_align_t) Header { std::size_t size; };
    artaxerces::MemoryStats stats;
    void* allocate(std::size_t n) {
        if (n > static_cast<std::size_t>(-1) - sizeof(Header)) throw std::bad_alloc();
        auto* p = static_cast<Header*>(std::malloc(n + sizeof(Header)));
        if (!p) throw std::bad_alloc();
        p->size = n;
        stats.live_bytes += n;
        ++stats.allocations;
        stats.peak_bytes = std::max(stats.peak_bytes, stats.live_bytes);
        return p + 1;
    }
    void* reallocate(void* memory, std::size_t n) {
        if (!memory) return allocate(n);
        if (n > static_cast<std::size_t>(-1) - sizeof(Header)) throw std::bad_alloc();
        auto* old = static_cast<Header*>(memory) - 1;
        const auto old_size = old->size;
        auto* replacement = static_cast<Header*>(std::realloc(old, n + sizeof(Header)));
        if (!replacement) throw std::bad_alloc(); // The old block remains valid.
        replacement->size = n;
        // Count logically live requested bytes. Allocator-internal relocation
        // and bookkeeping are outside this metric, as with ordinary malloc.
        stats.live_bytes = stats.live_bytes - old_size + n;
        ++stats.allocations;
        stats.peak_bytes = std::max(stats.peak_bytes, stats.live_bytes);
        return replacement + 1;
    }
    void release(void* memory) {
        if (!memory) return;
        auto* header = static_cast<Header*>(memory) - 1;
        stats.live_bytes -= header->size;
        std::free(header);
    }
};
