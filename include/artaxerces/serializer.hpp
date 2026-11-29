#pragma once

#include <artaxerces/dom.hpp>

namespace artaxerces {

// Writes may be partial: return the number of bytes accepted, in 1..bytes.size(),
// or an error. The span is borrowed for the call. A zero or oversized count is
// an I/O error; the serializer never calls write with an empty span.
class ByteSink {
public:
    virtual ~ByteSink() = default;
    virtual Result<std::size_t> write(std::span<const std::byte> bytes) = 0;
};

struct SerializeOptions {
    bool xml_declaration = true;
    bool doctype = true;
    std::size_t max_output_bytes = 64 * 1024 * 1024;
};

// Serialize an owning document as compact XML 1.0 UTF-8, without a BOM or added
// whitespace. Namespace declarations and all attributes (including defaults)
// are emitted. The optional DOCTYPE retains its decoded source markup; external
// identifiers still require the original resolver/base context when reparsed.
// A missing document, unresolved entity with an omitted DOCTYPE, or CR in an
// ordinary comment/PI returns invalid_state before writing any bytes.
// Sink errors are forwarded unchanged; other sink exceptions propagate except
// bad_alloc, which becomes resource_limit. Errors may leave partial output.
Result<void> serialize(const Document&, ByteSink&, SerializeOptions = {});

// Convenience output owned by the caller, subject to the same byte limit.
Result<std::string> serialize(const Document&, SerializeOptions = {});

} // namespace artaxerces
