#include <artaxerces/parser.hpp>
#include <array>
#include <fstream>
#include <iostream>
#include <map>
#include <memory_resource>
#include <stdexcept>
#include <string>

using namespace artaxerces;
using Histogram = std::map<std::size_t, std::size_t>;

// Profiling metadata uses the ordinary allocator, outside the parser resource.
// Request-size histograms distinguish retained blocks from overlapping growth
// allocations. This executable measures allocation, not throughput or RSS.
class ProfileResource final : public std::pmr::memory_resource {
    void* do_allocate(std::size_t bytes, std::size_t alignment) override {
        auto& count = live_blocks[bytes];
        ++count;
        void* result;
        try { result = std::pmr::new_delete_resource()->allocate(bytes, alignment); }
        catch (...) { --count; throw; }
        if (live_bytes + bytes > peak_bytes) {
            try { peak_blocks = live_blocks; }
            catch (...) { --count; std::pmr::new_delete_resource()->deallocate(result, bytes, alignment); throw; }
            peak_bytes = live_bytes + bytes;
        }
        live_bytes += bytes; ++allocations;
        return result;
    }
    void do_deallocate(void* p, std::size_t bytes, std::size_t alignment) override {
        std::pmr::new_delete_resource()->deallocate(p, bytes, alignment);
        --live_blocks.find(bytes)->second; live_bytes -= bytes;
    }
    bool do_is_equal(const std::pmr::memory_resource& other) const noexcept override { return this == &other; }
public:
    Histogram live_blocks, peak_blocks;
    std::size_t live_bytes = 0, peak_bytes = 0, allocations = 0;
};

struct Snapshot {
    std::size_t live = 0, peak = 0, allocations = 0;
    Histogram blocks;
    explicit Snapshot(const ProfileResource& r) : live(r.live_bytes), peak(r.peak_bytes), allocations(r.allocations), blocks(r.live_blocks) {}
};
static void histogram(const Histogram& blocks) {
    std::cout << '['; bool first = true;
    for (auto [bytes, count] : blocks) if (count) {
        if (!first) std::cout << ',';
        first = false;
        std::cout << "{\"request_bytes\":" << bytes << ",\"count\":" << count << ",\"total_bytes\":" << bytes * count << '}';
    }
    std::cout << ']';
}
static void snapshot(const Snapshot& s) {
    std::cout << "{\"live_bytes\":" << s.live << ",\"peak_bytes\":" << s.peak << ",\"allocations\":" << s.allocations << ",\"live_blocks\":";
    histogram(s.blocks); std::cout << '}';
}
int main(int argc, char** argv) try {
    if (argc < 3 || argc > 4 || (std::string_view(argv[1]) != "wf" && std::string_view(argv[1]) != "dtd"))
        throw std::runtime_error("Usage: artaxerces-memory wf|dtd FILE [CHUNK_BYTES]");
    const auto chunk = argc == 4 ? std::stoull(argv[3]) : 8192;
    if (!chunk || chunk > 8192) throw std::runtime_error("CHUNK_BYTES must be in 1..8192");
    std::ifstream file(argv[2], std::ios::binary);
    if (!file) throw std::runtime_error("Cannot open input");
    ProfileResource resource;
    std::map<std::string, Snapshot> checkpoints;
    std::size_t elements = 0, declarations = 0;
    {
        Options options(std::string_view(argv[1]) == "dtd" ? Validation::dtd : Validation::well_formed);
        options.memory = &resource;
        PushParser parser(options, [&](const Event& e) {
            if (e.kind == EventKind::doctype) checkpoints.emplace("doctype", Snapshot(resource));
            if (e.kind == EventKind::declaration) ++declarations;
            if (e.kind == EventKind::start_element && !elements++) checkpoints.emplace("first_element", Snapshot(resource));
            return true;
        });
        std::array<char, 8192> buffer;
        do {
            file.read(buffer.data(), static_cast<std::streamsize>(chunk));
            if (file.bad()) throw std::runtime_error("Input read failed");
            auto result = parser.feed(std::string_view(buffer.data(), static_cast<std::size_t>(file.gcount())), file.eof());
            if (!result) throw std::runtime_error(result.error().message);
        } while (!file.eof());
        const auto stats = parser.memory_stats();
        if (stats.live_bytes != resource.live_bytes || stats.peak_bytes != resource.peak_bytes || stats.allocations != resource.allocations)
            throw std::runtime_error("Profiler disagrees with parser counters");
        checkpoints.emplace("finished", Snapshot(resource));
    }
    if (resource.live_bytes) throw std::runtime_error("Parser retained allocations after destruction");
    std::cout << "{\"elements\":" << elements << ",\"declarations\":" << declarations << ",\"peak_bytes\":" << resource.peak_bytes << ",\"live_after_destruction\":" << resource.live_bytes << ",\"peak_blocks\":";
    histogram(resource.peak_blocks); std::cout << ",\"checkpoints\":{";
    bool first = true;
    for (const auto& [name, value] : checkpoints) {
        if (!first) std::cout << ',';
        first = false; std::cout << '"' << name << "\":"; snapshot(value);
    }
    std::cout << "}}\n";
} catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 1; }
