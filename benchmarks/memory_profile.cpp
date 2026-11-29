#include <artaxerces/parser.hpp>
#include <artaxerces/dom.hpp>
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
class DomSource final : public ByteSource {
    std::ifstream& file_;
    std::size_t chunk_;
public:
    DomSource(std::ifstream& file, std::size_t chunk) : file_(file), chunk_(chunk) {}
    Result<std::size_t> read(std::span<std::byte> out) override {
        file_.read(reinterpret_cast<char*>(out.data()), static_cast<std::streamsize>(std::min(chunk_, out.size())));
        if (file_.bad()) throw std::runtime_error("Input read failed");
        return static_cast<std::size_t>(file_.gcount());
    }
};
static void dom_profile(std::string_view mode, const char* path, std::size_t chunk) {
    std::ifstream file(path, std::ios::binary);
    if (!file) throw std::runtime_error("Cannot open input");
    ProfileResource resource;
    std::size_t nodes = 0, elements = 0, attributes = 0, child_slots = 0;
    std::map<std::string, Snapshot> checkpoints;
    {
        Options options(mode == "dtd" ? Validation::dtd : Validation::well_formed);
        options.memory = &resource; options.limits.live_bytes = 512ull * 1024 * 1024;
        auto document = DomParser(options).parse(std::make_unique<DomSource>(file, chunk));
        if (!document) throw std::runtime_error(document.error().message);
        const auto stats = document->memory_stats();
        if (stats.live_bytes != resource.live_bytes || stats.peak_bytes != resource.peak_bytes || stats.allocations != resource.allocations)
            throw std::runtime_error("Profiler disagrees with DOM counters");
        checkpoints.emplace("retained", Snapshot(resource));
        const auto* root = document->root();
        for (const auto* node = root; node;) {
            ++nodes; elements += node->kind() == NodeKind::element; attributes += node->attributes().size(); child_slots += node->children().size();
            if (node->first_child()) { node = node->first_child(); continue; }
            while (node != root && !node->next_sibling()) node = node->parent();
            node = node == root ? nullptr : node->next_sibling();
        }
    }
    if (resource.live_bytes) throw std::runtime_error("DOM retained allocations after destruction");
    std::cout << "{\"api\":\"dom\",\"nodes\":" << nodes << ",\"elements\":" << elements << ",\"attributes\":" << attributes
              << ",\"child_slots\":" << child_slots << ",\"node_object_bytes\":" << sizeof(Node)
              << ",\"attribute_object_bytes\":" << sizeof(Attribute) << ",\"string_object_bytes\":" << sizeof(std::pmr::string)
              << ",\"vector_object_bytes\":" << sizeof(std::pmr::vector<const Node*>)
              << ",\"peak_bytes\":" << resource.peak_bytes << ",\"live_after_destruction\":" << resource.live_bytes << ",\"peak_blocks\":";
    histogram(resource.peak_blocks); std::cout << ",\"checkpoints\":{";
    std::cout << "\"retained\":"; snapshot(checkpoints.at("retained")); std::cout << "}}\n";
}
int main(int argc, char** argv) try {
    if (argc >= 2 && std::string_view(argv[1]) == "--dom") {
        if (argc < 4 || argc > 5 || (std::string_view(argv[2]) != "wf" && std::string_view(argv[2]) != "dtd"))
            throw std::runtime_error("Usage: artaxerces-memory --dom wf|dtd FILE [CHUNK_BYTES]");
        const auto chunk = argc == 5 ? std::stoull(argv[4]) : 8192;
        if (!chunk || chunk > 8192) throw std::runtime_error("CHUNK_BYTES must be in 1..8192");
        dom_profile(argv[2], argv[3], static_cast<std::size_t>(chunk)); return 0;
    }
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
