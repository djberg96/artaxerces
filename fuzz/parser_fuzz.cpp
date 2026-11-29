#include <artaxerces/parser.hpp>
#include <algorithm>
#include <cstring>
#include <cstdlib>
#include <string>
using namespace artaxerces;
namespace {
struct Source final : ByteSource {
    std::span<const std::byte> input; std::size_t chunk;
    Source(std::span<const std::byte> b, std::size_t n) : input(b), chunk(n) {}
    Result<std::size_t> read(std::span<std::byte> out) override {
        auto n = std::min({out.size(), input.size(), chunk}); if (n) std::memcpy(out.data(), input.data(), n); input = input.subspan(n); return n;
    }
};
void record(std::string& out, const Event& e) {
    if (e.kind == EventKind::text) { out += e.text; return; }
    out += '\0'; out += static_cast<char>(e.kind); out += e.name; out += '\0'; out += e.text;
    for (auto& a : e.attributes) { out += '\0'; out += a.name; out += '='; out += a.value; }
}
}
extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size) {
    if (size > 16384) return 0;
    auto bytes = std::as_bytes(std::span(data, size));
    const std::size_t chunk = size ? static_cast<std::size_t>(data[0] % 31 + 1) : 1;
    for (auto mode : {Validation::well_formed, Validation::dtd}) {
        Options options(mode); options.limits.live_bytes = 1024 * 1024; options.limits.entity_bytes = 65536; options.limits.entity_references = 1024;
        options.limits.element_depth = 32; options.limits.entity_depth = 8; options.limits.model_positions = 128;
        std::string push_trace, pull_trace;
        PushParser push(options, [&](const Event& e) { record(push_trace, e); return true; });
        bool push_ok = true;
        std::size_t offset = 0;
        do {
            auto n = std::min(chunk, size - offset); auto result = push.feed(bytes.subspan(offset, n), offset + n == size); offset += n;
            if (!result) { push_ok = false; break; }
        } while (offset < size);
        PullReader pull(options, std::make_unique<Source>(bytes, chunk));
        bool pull_ok = true;
        for (;;) { auto event = pull.next(); if (!event) { pull_ok = false; break; } if (!*event) break; record(pull_trace, **event); }
        // Malformed input can have multiple independent errors. Chunk/EOF timing
        // may change which error is reported first; agreement on rejection suffices.
        if (push_ok != pull_ok || (push_ok && push_trace != pull_trace)) std::abort();
    }
    return 0;
}
