#pragma once

#include <artaxerces/parser.hpp>
#include <cassert>

namespace artaxerces {

enum class NodeKind { document, element, text, comment, processing_instruction,
                      document_type, entity_reference };

namespace detail { struct DomStorage; struct DomAtom; class DomEditor; }

// Nodes belong to their Document and are edited through it. Node pointers stay
// valid across moves and detachment, until erased or the document is replaced.
// Successful edits may invalidate affected string views, attributes, and spans;
// namespace repair may also change descendant attributes. Reacquire those views.
class Node final {
public:
    Node(const Node&) = delete;
    Node& operator=(const Node&) = delete;
    NodeKind kind() const noexcept { return kind_; }
    std::string_view name() const noexcept;
    std::string_view local_name() const noexcept;
    std::string_view namespace_uri() const noexcept;
    // Text/comment/PI data; for document_type, the decoded DOCTYPE markup.
    std::string_view value() const noexcept;
    bool ignorable_whitespace() const noexcept { return ignorable_whitespace_; }
    Location location() const;
    const Node* parent() const noexcept { return parent_; }
    std::span<const Node* const> children() const noexcept {
        if (kind_ == NodeKind::element) return data_.element.children;
        if (kind_ == NodeKind::document || kind_ == NodeKind::document_type) return data_.container.children;
        return {};
    }
    const Node* first_child() const noexcept { const auto c = children(); return c.empty() ? nullptr : c.front(); }
    const Node* last_child() const noexcept { const auto c = children(); return c.empty() ? nullptr : c.back(); }
    const Node* previous_sibling() const noexcept { return previous_; }
    const Node* next_sibling() const noexcept { return next_; }
    std::span<const Attribute> attributes() const noexcept { return kind_ == NodeKind::element ? std::span<const Attribute>(data_.element.attributes) : std::span<const Attribute>{}; }
    const Attribute* attribute(std::string_view qualified_name) const noexcept;
    const Attribute* attribute(std::string_view namespace_uri, std::string_view local_name) const noexcept;
    // Element/document descendants' text, excluding comments and PIs. For text,
    // comment and PI nodes, returns their own value. Other kinds return empty.
    // The returned string is caller-owned and outside the document's budget.
    std::string text_content() const;
private:
    friend struct detail::DomStorage;
    friend class detail::DomEditor;
    explicit Node(NodeKind, std::pmr::memory_resource*);
    ~Node();
    std::pmr::vector<const Node*>& child_nodes() noexcept {
        assert(kind_ == NodeKind::element || kind_ == NodeKind::document || kind_ == NodeKind::document_type);
        return kind_ == NodeKind::element ? data_.element.children : data_.container.children;
    }
    std::pmr::vector<Attribute>& attribute_nodes() noexcept { assert(kind_ == NodeKind::element); return data_.element.attributes; }
    std::pmr::string& mutable_value() noexcept {
        assert(kind_ != NodeKind::element);
        return kind_ == NodeKind::document || kind_ == NodeKind::document_type ? data_.container.value : data_.content.value;
    }
    const detail::DomAtom*& mutable_name() noexcept {
        if (kind_ == NodeKind::element) return data_.element.name;
        return kind_ == NodeKind::document || kind_ == NodeKind::document_type ? data_.container.name : data_.content.name;
    }
    NodeKind kind_;
    bool ignorable_whitespace_ = false;
    const detail::DomAtom* source_ = nullptr;
    std::uint64_t byte_offset_ = 0, line_ = 1, column_ = 1;
    Node* parent_ = nullptr;
    Node* previous_ = nullptr;
    Node* next_ = nullptr;
    detail::DomStorage* owner_ = nullptr;
    std::size_t ownership_index_ = 0;
    struct ElementData {
        const detail::DomAtom* name = nullptr;
        const detail::DomAtom* uri = nullptr;
        std::pmr::vector<const Node*> children;
        std::pmr::vector<Attribute> attributes;
        explicit ElementData(std::pmr::memory_resource* r) : children(r), attributes(r) {}
    };
    struct ContainerData {
        const detail::DomAtom* name = nullptr;
        std::pmr::string value;
        std::pmr::vector<const Node*> children;
        explicit ContainerData(std::pmr::memory_resource* r) : value(r), children(r) {}
    };
    struct ContentData {
        const detail::DomAtom* name = nullptr;
        std::pmr::string value;
        explicit ContentData(std::pmr::memory_resource* r) : value(r) {}
    };
    // kind_ is the discriminator. Element names/URIs share the same footprint
    // with leaf data; leaves carry no child or attribute vector objects.
    union Data {
        ElementData element;
        ContainerData container;
        ContentData content;
        Data() {}
        ~Data() {}
    } data_;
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
    // Live bytes are retained DOM storage; peak/allocations include parsing and edits.
    MemoryStats memory_stats() const noexcept;
    bool namespaces() const noexcept;

    // Create an empty document under the same allocation/depth/namespace policy
    // as parsing. Mutations enforce XML syntax and hierarchy, not DTD validity.
    // Options::memory must be non-null and outlive the document. Failed edits
    // preserve tree contents/links, though capacities and peak stats may grow.
    static Result<Document> create(Options);
    // Created nodes are detached and owned by this document. Names/values are
    // UTF-8. Prefixed names require a URI (xml is implicit); namespace bindings
    // are maintained automatically. Cross-document insertion is not supported.
    Result<const Node*> create_element(std::string_view qualified_name, std::string_view namespace_uri = {});
    Result<const Node*> create_text(std::string_view);
    Result<const Node*> create_comment(std::string_view);
    Result<const Node*> create_processing_instruction(std::string_view target, std::string_view data = {});
    Result<void> append_child(const Node& parent, const Node& child);
    // nullptr appends; an already attached child is moved, not copied.
    Result<void> insert_before(const Node& parent, const Node& child, const Node* reference);
    Result<void> remove_child(const Node& parent, const Node& child);
    // Explicitly destroys a subtree, including detached nodes; its pointers and
    // views become invalid. remove_child instead keeps the subtree alive.
    Result<void> erase(const Node&);
    Result<void> rename_element(const Node&, std::string_view qualified_name, std::string_view namespace_uri = {});
    Result<void> set_attribute(const Node&, std::string_view qualified_name, std::string_view value,
                               std::string_view namespace_uri = {});
    Result<bool> remove_attribute(const Node&, std::string_view qualified_name);
    Result<bool> remove_attribute(const Node&, std::string_view namespace_uri, std::string_view local_name);
    Result<void> set_value(const Node&, std::string_view); // text/comment/PI data
    // Replaces element children with text (or clears them for an empty value).
    // Replaced children are detached; erase them explicitly to reclaim storage.
    Result<void> set_text_content(const Node&, std::string_view);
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
