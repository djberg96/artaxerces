#include <artaxerces/parser.hpp>
#include <artaxerces/serializer.hpp>
#include "canonical.hpp"
#include "dom_events.hpp"
#include <algorithm>
#include <array>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
using namespace artaxerces;
namespace fs = std::filesystem;
class FileSource final : public ByteSource {
    std::ifstream file_; std::size_t chunk_;
public:
    explicit FileSource(const fs::path& p, std::size_t chunk = 8192) : file_(p, std::ios::binary), chunk_(chunk) {}
    bool good() const { return file_.is_open(); }
    Result<std::size_t> read(std::span<std::byte> out) override {
        out = out.first(std::min(out.size(), chunk_));
        file_.read(reinterpret_cast<char*>(out.data()), static_cast<std::streamsize>(out.size()));
        if (file_.bad()) return std::unexpected(Error{ErrorCode::io, "File read failed", {}, {}});
        return static_cast<std::size_t>(file_.gcount());
    }
};
static std::string json(std::string_view s) {
    std::string out = "\"";
    constexpr char hex[] = "0123456789abcdef";
    for (unsigned char c : s) {
        if (c == '"' || c == '\\') { out += '\\'; out += static_cast<char>(c); }
        else if (c < 32) { out += "\\u00"; out += hex[c >> 4]; out += hex[c & 15]; }
        else out += static_cast<char>(c);
    }
    return out + '"';
}
int main(int argc, char** argv) {
    Options options(Validation::well_formed); bool pull = false, dom = false, roundtrip = false, canonical_output = false; Canonical canonical; std::size_t chunk = 8192; fs::path file, root;
    for (int i = 1; i < argc; ++i) {
        std::string_view arg = argv[i];
        if (arg == "--validate") options.validation = Validation::dtd;
        else if (arg == "--no-namespaces") options.namespaces = false;
        else if (arg == "--pull") pull = true;
        else if (arg == "--dom") dom = true;
        else if (arg == "--roundtrip") roundtrip = true;
        else if (arg == "--canonical") canonical_output = true;
        else if (arg == "--root" && i + 1 < argc) root = argv[++i];
        else if (arg == "--chunk" && i + 1 < argc) chunk = std::stoull(argv[++i]);
        else if (!arg.starts_with('-')) file = argv[i];
        else { std::cerr << "Usage: artaxerces-check [--validate] [--no-namespaces] [--pull|--dom|--roundtrip] [--canonical] [--root DIR] [--chunk N] FILE\n"; return 2; }
    }
    if (file.empty() || !chunk || chunk > 1024 * 1024 || (static_cast<int>(pull) + static_cast<int>(dom) + static_cast<int>(roundtrip) > 1)) return 2;
    file = fs::weakly_canonical(fs::absolute(file)); options.source_name = file.string();
    if (!root.empty()) {
        root = fs::weakly_canonical(fs::absolute(root));
        options.resolver = [root, chunk](const ResourceRequest& req) -> Result<ResolvedSource> {
            std::string system(req.system_id);
            if (system.find(':') != std::string::npos) return std::unexpected(Error{ErrorCode::resolver, "Only relative filesystem identifiers are allowed by this CLI", {}, {}});
            std::string decoded;
            for (std::size_t i = 0; i < system.size(); ++i) {
                if (system[i] == '%' && i + 2 < system.size()) {
                    auto digit = [](char c) { return c >= '0' && c <= '9' ? c - '0' : c >= 'A' && c <= 'F' ? c - 'A' + 10 : c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1; };
                    int a = digit(system[i + 1]), b = digit(system[i + 2]);
                    if (a >= 0 && b >= 0) { decoded += static_cast<char>(a * 16 + b); i += 2; continue; }
                }
                decoded += system[i];
            }
            if (decoded.find('\0') != std::string::npos) return std::unexpected(Error{ErrorCode::resolver, "NUL in filesystem resource identifier", {}, {}});
            auto path = fs::weakly_canonical(fs::path(std::string(req.base_uri)).parent_path() / decoded);
            auto rel = path.lexically_relative(root);
            if (rel.empty() || *rel.begin() == ".." || rel.is_absolute()) return std::unexpected(Error{ErrorCode::resolver, "Resource escapes resolver root", {}, {}});
            auto source = std::make_unique<FileSource>(path, chunk);
            if (!source->good()) return std::unexpected(Error{ErrorCode::resolver, "Cannot open external resource: " + path.string(), {}, {}});
            return ResolvedSource{std::move(source), path.string()};
        };
    }
    auto source = std::make_unique<FileSource>(file, chunk);
    if (!source->good()) { std::cerr << "Cannot open " << file << '\n'; return 2; }
    std::size_t events = 0; Result<void> result; MemoryStats stats;
    if (dom || roundtrip) {
        auto document = DomParser(options).parse(std::move(source));
        if (roundtrip && document) {
            Canonical before;
            dom_events(*document, [&](const Event& event) { before.accept(event); });
            auto xml = serialize(*document);
            if (!xml) document = std::unexpected(std::move(xml.error()));
            else {
                document = DomParser(options).parse(*xml);
                if (document) {
                    Canonical after;
                    dom_events(*document, [&](const Event& event) { after.accept(event); });
                    if (before.output != after.output)
                        document = std::unexpected(Error{ErrorCode::invalid_state, "Serialization changed normalized document output", {options.source_name}, {}});
                }
            }
        }
        if (!document) result = std::unexpected(document.error());
        else {
            stats = document->memory_stats();
            dom_events(*document, [&](const Event& event) { ++events; if (canonical_output) canonical.accept(event); });
        }
    } else if (pull) {
        PullReader reader(std::move(options), std::move(source));
        for (;;) { auto event = reader.next(); if (!event) { result = std::unexpected(event.error()); break; } if (!*event) break; ++events; if (canonical_output) canonical.accept(**event); }
        stats = reader.memory_stats();
    } else {
        PushParser parser(std::move(options), [&](const Event& event) { ++events; if (canonical_output) canonical.accept(event); return true; });
        std::vector<std::byte> buffer(chunk);
        for (;;) { auto n = source->read(buffer); if (!n) { result = std::unexpected(n.error()); break; } result = parser.feed(std::span(buffer).first(*n), *n == 0); if (!result || !*n) break; }
        stats = parser.memory_stats();
    }
    std::cout << "{\"ok\":" << (result ? "true" : "false") << ",\"events\":" << events << ",\"peak_bytes\":" << stats.peak_bytes << ",\"allocations\":" << stats.allocations;
    if (canonical_output && result) std::cout << ",\"canonical\":" << json(canonical.output);
    if (!result) {
        const auto& err = result.error(); std::cout << ",\"code\":" << json(error_code_name(err.code)) << ",\"message\":" << json(err.message) << ",\"source\":" << json(err.location.source) << ",\"line\":" << err.location.line << ",\"column\":" << err.location.column << ",\"byte_offset\":" << err.location.byte_offset;
    }
    std::cout << "}\n"; return result ? 0 : 1;
}
