#include <artaxerces/dom.hpp>
#include "dom_storage.hpp"

#include <algorithm>
#include <cstring>
#include <new>
#include <utility>

namespace artaxerces {
Node::Node(NodeKind kind, std::pmr::memory_resource* r)
    : kind_(kind), name_(r), local_name_(r), namespace_uri_(r), value_(r), source_(r),
      children_(r), attributes_(r) {}
Location Node::location() const { return {std::string(source_), byte_offset_, line_, column_}; }
const Attribute* Node::attribute(std::string_view name) const noexcept {
    for (const auto& a : attributes_) if (a.name == name) return &a;
    return nullptr;
}
const Attribute* Node::attribute(std::string_view uri, std::string_view local) const noexcept {
    for (const auto& a : attributes_) if (a.namespace_uri == uri && a.local_name == local) return &a;
    return nullptr;
}
std::string Node::text_content() const {
    if (kind_ == NodeKind::text || kind_ == NodeKind::comment || kind_ == NodeKind::processing_instruction)
        return std::string(value_);
    std::string out;
    if (kind_ != NodeKind::element && kind_ != NodeKind::document) return out;
    auto* node = first_child();
    while (node) {
        if (node->kind_ == NodeKind::text) out += node->value_;
        if (node->kind_ == NodeKind::element && node->first_child()) { node = node->first_child(); continue; }
        while (node != this && !node->next_) node = node->parent_;
        if (node == this) break;
        node = node->next_;
    }
    return out;
}
} // namespace artaxerces

namespace artaxerces::detail {
class SpanSource final : public ByteSource {
    std::span<const std::byte> bytes_;
public:
    explicit SpanSource(std::span<const std::byte> bytes) : bytes_(bytes) {}
    Result<std::size_t> read(std::span<std::byte> destination) override {
        auto count = std::min(bytes_.size(), destination.size());
        if (count) std::memcpy(destination.data(), bytes_.data(), count);
        bytes_ = bytes_.subspan(count);
        return count;
    }
};
} // namespace artaxerces::detail

namespace artaxerces {
Document::Document(std::unique_ptr<detail::DomStorage> storage) : storage_(std::move(storage)) {}
Document::~Document() = default;
Document::Document(Document&&) noexcept = default;
Document& Document::operator=(Document&&) noexcept = default;
const Node* Document::root() const noexcept { return storage_ ? storage_->root : nullptr; }
const Node* Document::document_element() const noexcept { return storage_ ? storage_->element : nullptr; }
const Node* Document::doctype() const noexcept { return storage_ ? storage_->doctype : nullptr; }
const Event* Document::xml_declaration() const noexcept {
    return storage_ && storage_->xml_declaration ? &*storage_->xml_declaration : nullptr;
}
std::span<const Event> Document::declarations() const noexcept {
    return storage_ && storage_->doctype ? std::span<const Event>(storage_->declarations) : std::span<const Event>{};
}
MemoryStats Document::memory_stats() const noexcept { return storage_ ? storage_->budget.stats : MemoryStats{}; }
bool Document::namespaces() const noexcept { return storage_ && storage_->namespaces; }

DomParser::DomParser(Options options) : options_(std::move(options)) {}
Result<Document> DomParser::parse(std::span<const std::byte> bytes) const {
    try {
        return parse(std::make_unique<detail::SpanSource>(bytes));
    } catch (const std::bad_alloc&) {
        return std::unexpected(Error{ErrorCode::resource_limit, "DOM allocation limit exceeded", {options_.source_name}, {}});
    }
}
Result<Document> DomParser::parse(std::string_view bytes) const {
    return parse(std::as_bytes(std::span(bytes.data(), bytes.size())));
}
Result<Document> DomParser::parse(std::unique_ptr<ByteSource> source) const {
    if (!source) return std::unexpected(Error{ErrorCode::invalid_state, "Missing input source", {options_.source_name}, {}});
    // Keep storage alive until after the reader is destroyed, including errors.
    std::unique_ptr<detail::DomStorage> storage;
    try {
        storage = std::make_unique<detail::DomStorage>(options_);
        Options options = options_;
        options.memory = &storage->budget;
        PullReader reader(std::move(options), std::move(source));
        for (;;) {
            auto event = reader.next();
            if (!event) return std::unexpected(std::move(event.error()));
            if (!*event) break;
            storage->accept(**event);
        }
        return Document(std::move(storage));
    } catch (const std::bad_alloc&) {
        return std::unexpected(Error{ErrorCode::resource_limit, "DOM allocation limit exceeded", {options_.source_name}, {}});
    }
}
} // namespace artaxerces
