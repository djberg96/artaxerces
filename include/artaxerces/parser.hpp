#pragma once

#include <cstddef>
#include <cstdint>
#include <expected>
#include <functional>
#include <memory>
#include <memory_resource>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace artaxerces {

enum class ErrorCode { syntax, namespace_error, validity, unsupported_encoding, resolver,
                       resource_limit, cancelled, invalid_state, io };
struct Location {
    std::string source;
    std::uint64_t byte_offset = 0;
    std::uint64_t line = 1;
    std::uint64_t column = 1;
};
struct Error {
    ErrorCode code = ErrorCode::syntax;
    std::string message;
    Location location;
    std::vector<std::string> entity_context;
};
template<class T> using Result = std::expected<T, Error>;

enum class Validation { well_formed, dtd };
struct Limits {
    std::size_t element_depth = 256;
    std::size_t entity_depth = 32;
    std::size_t live_bytes = 64 * 1024 * 1024;
    std::size_t entity_bytes = 16 * 1024 * 1024;
    std::size_t entity_references = 100000;
    std::size_t model_positions = 4096;
};
struct MemoryStats {
    std::size_t live_bytes = 0;
    std::size_t peak_bytes = 0;
    std::size_t allocations = 0;
};

// A successful zero-byte read means EOF. Sources and resolvers may perform I/O;
// the parser itself never opens a file or a network connection.
class ByteSource {
public:
    virtual ~ByteSource() = default;
    virtual Result<std::size_t> read(std::span<std::byte> destination) = 0;
};
struct ResourceRequest {
    std::string_view public_id;
    std::string_view system_id;
    std::string_view base_uri;
};
struct ResolvedSource {
    std::unique_ptr<ByteSource> source;
    std::string identity;
};
using Resolver = std::function<Result<ResolvedSource>(const ResourceRequest&)>;
struct Options {
    explicit Options(Validation mode) : validation(mode) {}
    Validation validation;
    bool namespaces = true;
    Limits limits;
    Resolver resolver;
    std::string source_name = "<input>";
    std::pmr::memory_resource* memory = std::pmr::get_default_resource();
};

enum class EventKind { start_document, end_document, start_element, end_element,
                       text, comment, processing_instruction, doctype, declaration, skipped_entity };
enum class DeclarationKind { none, xml, element, attribute, entity, notation };
enum class AttributeDefault { none, implied, required, fixed, value };
struct Attribute {
    std::pmr::string name, local_name, namespace_uri, value, type;
    bool defaulted = false;
    explicit Attribute(std::pmr::memory_resource* r)
        : name(r), local_name(r), namespace_uri(r), value(r), type(r) {}
};
// All fields are borrowed from the parser: valid during a push callback or until
// the next pull operation. Copy the fields to retain them. Text may be fragmented.
struct Event {
    EventKind kind = EventKind::text;
    std::pmr::string name, local_name, namespace_uri, text;
    std::pmr::string owner_name, declared_type, public_id, system_id, notation;
    std::pmr::vector<std::pmr::string> enumeration;
    DeclarationKind declaration_kind = DeclarationKind::none;
    AttributeDefault attribute_default = AttributeDefault::none;
    bool parameter = false, external = false, has_public_id = false, has_system_id = false;
    std::pmr::vector<Attribute> attributes;
    bool ignorable_whitespace = false;
    bool in_dtd = false; // DTD declaration summaries, comments, and PIs
    std::uint64_t byte_offset = 0, line = 1, column = 1;
    std::pmr::string source;
    explicit Event(std::pmr::memory_resource* r)
        : name(r), local_name(r), namespace_uri(r), text(r), owner_name(r), declared_type(r), public_id(r), system_id(r), notation(r), enumeration(r), attributes(r), source(r) {}
};
using EventHandler = std::function<bool(const Event&)>; // false cancels parsing

namespace detail { class Engine; }
class PushParser {
public:
    PushParser(Options, EventHandler);
    ~PushParser();
    PushParser(PushParser&&) noexcept;
    PushParser& operator=(PushParser&&) noexcept;
    PushParser(const PushParser&) = delete;
    PushParser& operator=(const PushParser&) = delete;
    Result<void> feed(std::span<const std::byte> bytes, bool final = false);
    Result<void> feed(std::string_view bytes, bool final = false);
    MemoryStats memory_stats() const noexcept;
private:
    std::unique_ptr<detail::Engine> engine_;
    EventHandler handler_;
};
class PullReader {
public:
    PullReader(Options, std::unique_ptr<ByteSource>);
    ~PullReader();
    PullReader(PullReader&&) noexcept;
    PullReader& operator=(PullReader&&) noexcept;
    PullReader(const PullReader&) = delete;
    PullReader& operator=(const PullReader&) = delete;
    // nullptr indicates EOF; end_document is returned once before EOF.
    Result<const Event*> next();
    MemoryStats memory_stats() const noexcept;
private:
    std::unique_ptr<detail::Engine> engine_;
    std::unique_ptr<ByteSource> source_;
};
std::string_view error_code_name(ErrorCode) noexcept;
} // namespace artaxerces
