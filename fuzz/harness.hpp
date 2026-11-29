#pragma once
#include <artaxerces/parser.hpp>
#include <artaxerces/dom.hpp>
#include <artaxerces/serializer.hpp>
#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <string>

namespace fuzz_harness {
using namespace artaxerces;
class Schedule {
    std::uint32_t state_;
public:
    explicit Schedule(std::uint32_t seed) : state_(seed ? seed : 1) {}
    std::size_t next(std::size_t available) {
        state_ ^= state_ << 13; state_ ^= state_ >> 17; state_ ^= state_ << 5;
        return std::min<std::size_t>(available, 1 + state_ % 97);
    }
};
inline std::uint32_t seed(std::span<const std::byte> bytes) {
    std::uint32_t value = 2166136261u;
    for (auto b : bytes) value = (value ^ std::to_integer<unsigned char>(b)) * 16777619u;
    return value;
}
struct Source final : ByteSource {
    std::span<const std::byte> input;
    Schedule schedule;
    Source(std::span<const std::byte> bytes, std::uint32_t value) : input(bytes), schedule(value) {}
    Result<std::size_t> read(std::span<std::byte> out) override {
        auto n = schedule.next(std::min(out.size(), input.size()));
        if (n) std::memcpy(out.data(), input.data(), n);
        input = input.subspan(n); return n;
    }
};
struct Trace {
    std::string data;
    bool text = false, ignorable = false;
    void field(std::string_view s) { data += std::to_string(s.size()); data += ':'; data += s; }
    void accept(const Event& e) {
        if (e.kind == EventKind::text) {
            if (!text || ignorable != e.ignorable_whitespace) {
                data += '\0'; data += 'T'; data += e.ignorable_whitespace ? '1' : '0';
            }
            text = true; ignorable = e.ignorable_whitespace; data += e.text; return;
        }
        text = false; data += '\0'; data += 'E'; data += static_cast<char>(e.kind);
        field(e.name); field(e.local_name); field(e.namespace_uri); field(e.text);
        field(e.owner_name); field(e.declared_type); field(e.public_id); field(e.system_id); field(e.notation);
        data += static_cast<char>(e.declaration_kind); data += static_cast<char>(e.attribute_default);
        for (bool flag : {e.parameter,e.external,e.has_public_id,e.has_system_id,e.in_dtd}) data += flag ? '1' : '0';
        field(e.source); field(std::to_string(e.byte_offset)); field(std::to_string(e.line)); field(std::to_string(e.column));
        for (const auto& value : e.enumeration) { data += 'V'; field(value); }
        for (const auto& a : e.attributes) {
            data += 'A'; field(a.name); field(a.local_name); field(a.namespace_uri); field(a.value); field(a.type); data += a.defaulted ? '1' : '0';
        }
        data += ';';
    }
};
inline Options options(Validation mode, std::uint32_t value) {
    Options o(mode); o.namespaces = (value & 1u) != 0;
    o.limits.live_bytes = 2 * 1024 * 1024; o.limits.entity_bytes = 65536;
    o.limits.entity_references = 1024; o.limits.element_depth = 32;
    o.limits.entity_depth = 8; o.limits.model_positions = 128;
    return o;
}
struct Outcome { bool ok = true; ErrorCode error = ErrorCode::syntax; Trace trace; };
inline Outcome push(const Options& options, std::span<const std::byte> bytes, std::uint32_t value, bool fragmented) {
    Outcome out;
    PushParser parser(options,[&](const Event& e) { out.trace.accept(e);return true; });
    Schedule schedule(value);
    if (fragmented && !parser.feed(std::span<const std::byte>{},false)) { out.ok=false;return out; }
    std::size_t offset=0;
    do {
        auto n=fragmented ? schedule.next(bytes.size()-offset) : bytes.size()-offset;
        auto result=parser.feed(bytes.subspan(offset,n),offset+n==bytes.size());offset+=n;
        if (!result) { out.ok=false;out.error=result.error().code;break; }
    } while (offset<bytes.size());
    return out;
}
inline Outcome pull(const Options& options, std::span<const std::byte> bytes, std::uint32_t value) {
    Outcome out;
    PullReader reader(options,std::make_unique<Source>(bytes,value));
    for (;;) {
        auto result=reader.next();
        if (!result) { out.ok=false;out.error=result.error().code;break; }
        if (!*result) break;
        out.trace.accept(**result);
    }
    return out;
}
inline std::string semantic_tree(const Document& document) {
    Trace trace;
    const auto* root = document.root();
    for (const auto* node = root; node;) {
        trace.data += static_cast<char>(node->kind());
        trace.field(node->name()); trace.field(node->local_name()); trace.field(node->namespace_uri()); trace.field(node->value());
        trace.field(std::to_string(node->children().size())); trace.field(std::to_string(node->attributes().size()));
        for (const auto& attribute : node->attributes()) {
            trace.field(attribute.name); trace.field(attribute.local_name); trace.field(attribute.namespace_uri); trace.field(attribute.value);
        }
        if (node->first_child()) { node = node->first_child(); continue; }
        while (node != root && !node->next_sibling()) node = node->parent();
        node = node == root ? nullptr : node->next_sibling();
    }
    return trace.data;
}
inline void roundtrip(const Options& options, const Document& document) {
    SerializeOptions serialization; serialization.max_output_bytes = 1024 * 1024;
    auto encoded = serialize(document, serialization);
    if (!encoded) {
        if (encoded.error().code == ErrorCode::resource_limit) return;
        if (encoded.error().code == ErrorCode::invalid_state &&
            encoded.error().message == "Cannot preserve a carriage return in comment or PI data") return;
        std::abort();
    }
    auto decoded = DomParser(options).parse(*encoded);
    if (!decoded && decoded.error().code == ErrorCode::resource_limit) return;
    if (!decoded || semantic_tree(document) != semantic_tree(*decoded)) std::abort();
}
inline Outcome dom(const Options& options, std::span<const std::byte> bytes, std::uint32_t value, bool fragmented) {
    Outcome out;
    DomParser parser(options);
    auto result = fragmented ? parser.parse(std::make_unique<Source>(bytes,value)) : parser.parse(bytes);
    if (!result) { out.ok=false;out.error=result.error().code;return out; }
    if (result->memory_stats().peak_bytes > options.limits.live_bytes) std::abort();
    const auto* root=result->root();
    if (!root || !result->document_element() || root->parent()) std::abort();
    for (const auto* node=root; node;) {
        out.trace.data += static_cast<char>(node->kind());
        out.trace.field(node->name()); out.trace.field(node->local_name());
        out.trace.field(node->namespace_uri()); out.trace.field(node->value());
        out.trace.data += node->ignorable_whitespace() ? '1' : '0';
        out.trace.field(std::to_string(node->children().size()));
        out.trace.field(std::to_string(node->attributes().size()));
        for (const auto& a : node->attributes()) {
            out.trace.field(a.name); out.trace.field(a.local_name); out.trace.field(a.namespace_uri);
            out.trace.field(a.value); out.trace.field(a.type); out.trace.data += a.defaulted ? '1' : '0';
        }
        const Node* previous=nullptr;
        for (const auto* child : node->children()) {
            if (child->parent()!=node || child->previous_sibling()!=previous ||
                (previous && previous->next_sibling()!=child)) std::abort();
            previous=child;
        }
        if (node->last_child()!=previous || (previous && previous->next_sibling())) std::abort();
        if (node->kind()==NodeKind::text && node->next_sibling() && node->next_sibling()->kind()==NodeKind::text) std::abort();
        if (node->first_child()) { node=node->first_child();continue; }
        while (node!=root && !node->next_sibling()) node=node->parent();
        node=node==root ? nullptr : node->next_sibling();
    }
    if (const auto* xml=result->xml_declaration()) out.trace.accept(*xml);
    for (const auto& declaration : result->declarations()) out.trace.accept(declaration);
    if (!fragmented) roundtrip(options, *result);
    return out;
}
inline void check(const Options& options, std::span<const std::byte> bytes, std::uint32_t value) {
    const auto whole=push(options,bytes,value,false);
    const auto fragmented=push(options,bytes,value,true);
    const auto reader=pull(options,bytes,value);
    // Buffer capacities depend on chunking, so configured allocation exhaustion
    // is an operational outcome rather than evidence of XML disagreement.
    if ((!whole.ok && whole.error==ErrorCode::resource_limit) ||
        (!fragmented.ok && fragmented.error==ErrorCode::resource_limit) ||
        (!reader.ok && reader.error==ErrorCode::resource_limit)) return;
    // Multiple malformed-input errors can be observed in different orders as
    // chunks arrive. Require equal acceptance and complete traces on success.
    if (whole.ok!=fragmented.ok || whole.ok!=reader.ok ||
        (whole.ok && (whole.trace.data!=fragmented.trace.data || whole.trace.data!=reader.trace.data))) std::abort();
    const auto tree=dom(options,bytes,value,false);
    const auto fragmented_tree=dom(options,bytes,value,true);
    if ((!tree.ok && tree.error==ErrorCode::resource_limit) ||
        (!fragmented_tree.ok && fragmented_tree.error==ErrorCode::resource_limit)) return;
    if (whole.ok!=tree.ok || tree.ok!=fragmented_tree.ok ||
        (tree.ok && tree.trace.data!=fragmented_tree.trace.data)) std::abort();
}
} // namespace fuzz_harness
