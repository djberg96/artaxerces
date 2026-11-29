#include <artaxerces/dom.hpp>
#include "dom_storage.hpp"

#include <algorithm>
#include <cassert>
#include <cstring>
#include <new>
#include <utility>

namespace artaxerces {
Node::Node(NodeKind kind, std::pmr::memory_resource* r)
    : kind_(kind) {
    if (kind == NodeKind::element) new (&data_.element) ElementData(r);
    else if (kind == NodeKind::document || kind == NodeKind::document_type) new (&data_.container) ContainerData(r);
    else new (&data_.content) ContentData(r);
}
Node::~Node() {
    if (kind_ == NodeKind::element) data_.element.~ElementData();
    else if (kind_ == NodeKind::document || kind_ == NodeKind::document_type) data_.container.~ContainerData();
    else data_.content.~ContentData();
}
std::string_view Node::name() const noexcept {
    const auto* atom = kind_ == NodeKind::element ? data_.element.name :
        kind_ == NodeKind::document || kind_ == NodeKind::document_type ? data_.container.name : data_.content.name;
    return detail::DomAtoms::view(atom);
}
std::string_view Node::local_name() const noexcept {
    if (kind_ != NodeKind::element) return {};
    const auto qualified = name();
    const auto colon = owner_->namespaces ? qualified.find(':') : std::string_view::npos;
    return colon == std::string_view::npos ? qualified : qualified.substr(colon + 1);
}
std::string_view Node::namespace_uri() const noexcept { return kind_ == NodeKind::element ? detail::DomAtoms::view(data_.element.uri) : std::string_view{}; }
std::string_view Node::value() const noexcept {
    if (kind_ == NodeKind::element) return {};
    return kind_ == NodeKind::document || kind_ == NodeKind::document_type ? std::string_view(data_.container.value) : std::string_view(data_.content.value);
}
Location Node::location() const { return {std::string(detail::DomAtoms::view(source_)), byte_offset_, line_, column_}; }
const Attribute* Node::attribute(std::string_view name) const noexcept {
    for (const auto& a : attributes()) if (a.name == name) return &a;
    return nullptr;
}
const Attribute* Node::attribute(std::string_view uri, std::string_view local) const noexcept {
    for (const auto& a : attributes()) if (a.namespace_uri == uri && a.local_name == local) return &a;
    return nullptr;
}
std::string Node::text_content() const {
    if (kind_ == NodeKind::text || kind_ == NodeKind::comment || kind_ == NodeKind::processing_instruction)
        return std::string(value());
    std::string out;
    if (kind_ != NodeKind::element && kind_ != NodeKind::document) return out;
    auto* node = first_child();
    while (node) {
        if (node->kind_ == NodeKind::text) out += node->value();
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
