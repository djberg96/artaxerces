#pragma once

#include <artaxerces/parser.hpp>
#include <algorithm>

namespace artaxerces::detail {
class Budget final : public std::pmr::memory_resource {
    std::pmr::memory_resource* upstream_;
    std::size_t limit_;
    void* do_allocate(std::size_t n, std::size_t a) override {
        if (n > limit_ || stats.live_bytes > limit_ - n) throw std::bad_alloc();
        void* p = upstream_->allocate(n, a);
        stats.live_bytes += n;
        ++stats.allocations;
        stats.peak_bytes = std::max(stats.peak_bytes, stats.live_bytes);
        return p;
    }
    void do_deallocate(void* p, std::size_t n, std::size_t a) override {
        upstream_->deallocate(p, n, a);
        stats.live_bytes -= n;
    }
    bool do_is_equal(const std::pmr::memory_resource& rhs) const noexcept override { return this == &rhs; }
public:
    MemoryStats stats;
    Budget(std::pmr::memory_resource* r, std::size_t limit) : upstream_(r), limit_(limit) {}
};
} // namespace artaxerces::detail
