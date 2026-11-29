#include "test.hpp"
#include "../benchmarks/allocation_tracker.hpp"

#include <cstdint>
#include <cstring>
#include <limits>

TEST_CASE("benchmark.allocations.reallocate_preserves_data") {
    AllocationTracker tracker;
    void* other = tracker.allocate(1024);
    auto* value = static_cast<unsigned char*>(tracker.allocate(64));
    std::memset(value, 0x5a, 64);
    constexpr std::size_t large = 1024 * 1024;
    value = static_cast<unsigned char*>(tracker.reallocate(value, large));
    for (unsigned i = 0; i < 64; ++i) CHECK(value[i] == 0x5a);
    CHECK(reinterpret_cast<std::uintptr_t>(value) % alignof(std::max_align_t) == 0);
    // Reallocation replaces a logical allocation. The hook must not force and
    // count an additional live copy of the old payload during every growth.
    CHECK(tracker.stats.live_bytes == large + 1024);
    CHECK(tracker.stats.peak_bytes == large + 1024);
    value = static_cast<unsigned char*>(tracker.reallocate(value, 16));
    for (unsigned i = 0; i < 16; ++i) CHECK(value[i] == 0x5a);
    CHECK(tracker.stats.live_bytes == 16 + 1024);
    tracker.release(value);
    tracker.release(other);
    CHECK(tracker.stats.live_bytes == 0);
}

TEST_CASE("benchmark.allocations.failed_resize_preserves_old_block") {
    AllocationTracker tracker;
    auto* value = static_cast<unsigned char*>(tracker.allocate(64));
    std::memset(value, 0x5a, 64);
    const auto before = tracker.stats;
    bool threw = false;
    try { (void)tracker.reallocate(value, std::numeric_limits<std::size_t>::max()); }
    catch (const std::bad_alloc&) { threw = true; }
    CHECK(threw);
    for (unsigned i = 0; i < 64; ++i) CHECK(value[i] == 0x5a);
    CHECK(tracker.stats.live_bytes == before.live_bytes && tracker.stats.peak_bytes == before.peak_bytes);
    CHECK(tracker.stats.allocations == before.allocations);
    tracker.release(value);
    CHECK(tracker.stats.live_bytes == 0);
}

TEST_CASE("benchmark.allocations.null_and_zero_size") {
    AllocationTracker tracker;
    tracker.release(nullptr);
    void* value = tracker.reallocate(nullptr, 64);
    CHECK(value && tracker.stats.live_bytes == 64);
    value = tracker.reallocate(value, 0);
    CHECK(value && tracker.stats.live_bytes == 0);
    tracker.release(value);
    value = tracker.reallocate(nullptr, 0);
    CHECK(value && tracker.stats.live_bytes == 0);
    tracker.release(value);
    CHECK(tracker.stats.live_bytes == 0);
}

int main(int argc, char** argv) { return test::run(argc, argv); }
