#pragma once

#include <artaxerces/parser.hpp>

namespace artaxerces {

enum class NodeKind { document, element, text, comment, processing_instruction,
                      document_type, entity_reference };

namespace detail { struct DomStorage; }

// Read-only nodes belong to their Document. Pointers and views remain valid
// across Document moves, until the owning document is destroyed or replaced.
class Node final {
public:
    Node(const Node&) = delete;
    Node& operator=(const Node&) = delete;
    NodeKind kind() const noexcept { return kind_; }
    std::string_view name() const noexcept { return name_; }
    std::string_view local_name() const noexcept { return local_name_; }
    std::string_view namespace_uri() const noexcept { return namespace_uri_; }
    // Text/comment/PI data; for document_type, the decoded DOCTYPE markup.
    std::string_view value() const noexcept { return value_; }
    bool ignorable_whitespace() const noexcept { return ignorable_whitespace_; }
    Location location() const;
    const Node* parent() const noexcept { return parent_; }
    std::span<const Node* const> children() const noexcept { return children_; }
    const Node* first_child() const noexcept { return children_.empty() ? nullptr : children_.front(); }
    const Node* last_child() const noexcept { return children_.empty() ? nullptr : children_.back(); }
    const Node* previous_sibling() const noexcept { return previous_; }
    const Node* next_sibling() const noexcept { return next_; }
    std::span<const Attribute> attributes() const noexcept { return attributes_; }
    const Attribute* attribute(std::string_view qualified_name) const noexcept;
    const Attribute* attribute(std::string_view namespace_uri, std::string_view local_name) const noexcept;
    // Element/document descendants' text, excluding comments and PIs. For text,
    // comment and PI nodes, returns their own value. Other kinds return empty.
    // The returned string is caller-owned and outside the document's budget.
    std::string text_content() const;
private:
    friend struct detail::DomStorage;
    explicit Node(NodeKind, std::pmr::memory_resource*);
    ~Node() = default;
    NodeKind kind_;
    std::pmr::string name_, local_name_, namespace_uri_, value_, source_;
    std::uint64_t byte_offset_ = 0, line_ = 1, column_ = 1;
    bool ignorable_whitespace_ = false;
    Node* parent_ = nullptr;
    Node* previous_ = nullptr;
    Node* next_ = nullptr;
    std::pmr::vector<const Node*> children_;
    std::pmr::vector<Attribute> attributes_;
};

class Document final {
public:
    ~Document();
    Document(Document&&) noexcept;
    Document& operator=(Document&&) noexcept;
    Document(const Document&) = delete;
    Document& operator=(const Document&) = delete;
    // root() is the document node; document_element() is the XML root element.
    // Moved-from documents return nullptr/empty spans/zero memory statistics.
    const Node* root() const noexcept;
    const Node* document_element() const noexcept;
    const Node* doctype() const noexcept;
    const Event* xml_declaration() const noexcept;
    std::span<const Event> declarations() const noexcept;
    // Live bytes are retained DOM storage; peak/allocations include parsing.
    MemoryStats memory_stats() const noexcept;
private:
    friend class DomParser;
    explicit Document(std::unique_ptr<detail::DomStorage>);
    std::unique_ptr<detail::DomStorage> storage_;
};

// Reusable parser configuration. Each successful parse returns an independent,
// owning document, only after all well-formedness/validation checks complete.
// Options::memory must outlive every returned document and be non-null.
class DomParser {
public:
    explicit DomParser(Options);
    Result<Document> parse(std::span<const std::byte>) const;
    Result<Document> parse(std::string_view) const;
    Result<Document> parse(std::unique_ptr<ByteSource>) const;
private:
    Options options_;
};

} // namespace artaxerces
