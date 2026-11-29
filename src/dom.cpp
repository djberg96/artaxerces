#include <artaxerces/dom.hpp>
#include "budget.hpp"

#include <algorithm>
#include <cstring>
#include <new>
#include <optional>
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
struct DomStorage {
    // The resource precedes every object which allocates from it. Destruction is
    // flat, so even documents parsed with a large depth limit need no recursion.
    Budget budget;
    std::pmr::vector<Node*> nodes;
    std::pmr::vector<Event> declarations;
    std::optional<Event> xml_declaration;
    Node* root = nullptr;
    Node* element = nullptr;
    Node* doctype = nullptr;
    Node* current = nullptr;

    explicit DomStorage(const Options& options)
        : budget(options.memory, options.limits.live_bytes), nodes(&budget), declarations(&budget) {
        root = make_node(NodeKind::document);
        current = root;
    }
    ~DomStorage() {
        for (auto* node : nodes) {
            node->~Node();
            budget.deallocate(node, sizeof(Node), alignof(Node));
        }
    }
    Node* make_node(NodeKind kind) {
        void* memory = budget.allocate(sizeof(Node), alignof(Node));
        Node* node = nullptr;
        try {
            node = new (memory) Node(kind, &budget);
            nodes.push_back(node);
        } catch (...) {
            if (node) node->~Node();
            budget.deallocate(memory, sizeof(Node), alignof(Node));
            throw;
        }
        return node;
    }
    Node* append(NodeKind kind, const Event& event, Node* parent) {
        auto* node = make_node(kind);
        node->name_ = event.name;
        node->local_name_ = event.local_name;
        node->namespace_uri_ = event.namespace_uri;
        node->value_ = event.text;
        node->source_ = event.source;
        node->byte_offset_ = event.byte_offset;
        node->line_ = event.line;
        node->column_ = event.column;
        node->ignorable_whitespace_ = event.ignorable_whitespace;
        node->parent_ = parent;
        node->attributes_.reserve(event.attributes.size());
        for (const auto& attribute : event.attributes) {
            auto& copy = node->attributes_.emplace_back(&budget);
            copy.name = attribute.name;
            copy.local_name = attribute.local_name;
            copy.namespace_uri = attribute.namespace_uri;
            copy.value = attribute.value;
            copy.type = attribute.type;
            copy.defaulted = attribute.defaulted;
        }
        parent->children_.push_back(node);
        if (parent->children_.size() > 1) {
            auto* previous = const_cast<Node*>(parent->children_[parent->children_.size() - 2]);
            previous->next_ = node;
            node->previous_ = previous;
        }
        return node;
    }
    void accept(const Event& event) {
        switch (event.kind) {
            case EventKind::start_document: root->source_ = event.source; break;
            case EventKind::end_document: break;
            case EventKind::start_element:
                current = append(NodeKind::element, event, current);
                if (!element) element = current;
                break;
            case EventKind::end_element: current = current->parent_; break;
            case EventKind::text:
                if (auto* last = current->last_child(); last && last->kind() == NodeKind::text) {
                    auto* text = const_cast<Node*>(last);
                    text->value_ += event.text;
                    text->ignorable_whitespace_ = text->ignorable_whitespace_ && event.ignorable_whitespace;
                } else append(NodeKind::text, event, current);
                break;
            case EventKind::comment:
            case EventKind::processing_instruction:
                append(event.kind == EventKind::comment ? NodeKind::comment : NodeKind::processing_instruction,
                       event, event.in_dtd ? doctype : current);
                break;
            case EventKind::doctype: doctype = append(NodeKind::document_type, event, root); break;
            case EventKind::declaration:
                // Declaration summaries have no attributes. Explicitly select
                // the document resource before copying the borrowed event.
                if (event.declaration_kind == DeclarationKind::xml) {
                    xml_declaration.emplace(&budget);
                    *xml_declaration = event;
                } else {
                    declarations.emplace_back(&budget);
                    declarations.back() = event;
                }
                break;
            case EventKind::skipped_entity: append(NodeKind::entity_reference, event, current); break;
        }
    }
};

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
    return storage_ ? std::span<const Event>(storage_->declarations) : std::span<const Event>{};
}
MemoryStats Document::memory_stats() const noexcept { return storage_ ? storage_->budget.stats : MemoryStats{}; }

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
