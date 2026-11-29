#include <artaxerces/dom.hpp>
#include "dom_storage.hpp"
#include "xml_chars.hpp"

#include <algorithm>
#include <cassert>
#include <type_traits>
#include <utility>

namespace artaxerces::detail {
namespace {
using SV = std::string_view;
constexpr SV xml_uri = "http://www.w3.org/XML/1998/namespace";
constexpr SV xmlns_uri = "http://www.w3.org/2000/xmlns/";
struct MutationFailure { Error error; };
[[noreturn]] void fail(ErrorCode code, SV message, const Node* node = nullptr) {
    throw MutationFailure{Error{code, std::string(message), node ? node->location() : Location{}, {}}};
}
char32_t scalar(SV value, std::size_t& pos) {
    const auto lead = static_cast<unsigned char>(value[pos++]);
    unsigned remaining = 0;
    char32_t result = lead;
    if (lead >= 128) {
        if (lead >= 0xc2 && lead <= 0xdf) { remaining = 1; result = lead & 31u; }
        else if (lead >= 0xe0 && lead <= 0xef) { remaining = 2; result = lead & 15u; }
        else if (lead >= 0xf0 && lead <= 0xf4) { remaining = 3; result = lead & 7u; }
        else fail(ErrorCode::syntax, "Invalid UTF-8 in DOM edit");
        const auto length = remaining;
        while (remaining--) {
            if (pos == value.size()) fail(ErrorCode::syntax, "Incomplete UTF-8 in DOM edit");
            const auto c = static_cast<unsigned char>(value[pos++]);
            if ((c & 0xc0) != 0x80) fail(ErrorCode::syntax, "Invalid UTF-8 continuation in DOM edit");
            result = (result << 6) | (c & 63u);
        }
        if ((length == 1 && result < 0x80) || (length == 2 && result < 0x800) ||
            (length == 3 && result < 0x10000)) fail(ErrorCode::syntax, "Overlong UTF-8 in DOM edit");
    }
    if (!xmlchar(result)) fail(ErrorCode::syntax, "Character outside XML 1.0 in DOM edit");
    return result;
}
void text(SV value) { for (std::size_t pos = 0; pos < value.size();) (void)scalar(value, pos); }
struct Name { SV prefix, local; };
Name name(SV value, bool namespaces, bool qualified = true) {
    if (value.empty()) fail(ErrorCode::syntax, "Empty XML name");
    std::size_t pos = 0;
    if (!name_start(scalar(value, pos))) fail(ErrorCode::syntax, "Invalid XML name start");
    while (pos < value.size()) if (!name_char(scalar(value, pos))) fail(ErrorCode::syntax, "Invalid XML name character");
    if (!namespaces) return {{}, value};
    const auto colon = value.find(':');
    if (colon == SV::npos) return {{}, value};
    if (!qualified || colon == 0 || colon + 1 == value.size() || value.find(':', colon + 1) != SV::npos)
        fail(ErrorCode::namespace_error, "Invalid namespace-qualified name");
    pos = colon + 1;
    if (!name_start(scalar(value, pos))) fail(ErrorCode::namespace_error, "Invalid local name start");
    return {value.substr(0, colon), value.substr(colon + 1)};
}
SV prefix(SV value) { const auto colon = value.find(':'); return colon == SV::npos ? SV{} : value.substr(0, colon); }
void binding(SV prefix_value, SV uri) {
    text(uri);
    if (prefix_value == "xmlns" || uri == xmlns_uri || (prefix_value == "xml" && uri != xml_uri) ||
        (prefix_value != "xml" && uri == xml_uri) || (!prefix_value.empty() && uri.empty()))
        fail(ErrorCode::namespace_error, "Illegal namespace binding");
}
void data(NodeKind kind, SV value) {
    text(value);
    if (kind == NodeKind::comment && (value.find("--") != SV::npos || value.ends_with('-')))
        fail(ErrorCode::syntax, "Invalid XML comment data");
    if (kind == NodeKind::processing_instruction && value.find("?>") != SV::npos)
        fail(ErrorCode::syntax, "Invalid processing-instruction data");
    if (kind != NodeKind::text && value.find('\r') != SV::npos)
        fail(ErrorCode::invalid_state, "Cannot preserve a carriage return in comment or PI data");
}
} // namespace

class DomEditor {
    using Attrs = std::pmr::vector<Attribute>;
    struct Edit {
        Node* node;
        Attrs attributes;
        Edit(Node* n, std::pmr::memory_resource* resource) : node(n), attributes(resource) {}
        Edit(Edit&&) noexcept = default;
        Edit(const Edit&) = delete;
    };
    DomStorage& storage_;
    std::pmr::vector<Edit> edits_;

    Node& owned(const Node& node, bool dtd = false) const {
        if (node.owner_ != &storage_) fail(ErrorCode::invalid_state, "Node belongs to another document", &node);
        for (auto* ancestor = &node; ancestor; ancestor = ancestor->parent())
            if (ancestor->kind() == NodeKind::document_type && !(dtd && ancestor == &node))
                fail(ErrorCode::invalid_state, "DTD contents are read-only", &node);
        return const_cast<Node&>(node);
    }
    std::size_t stage(Node& node) {
        for (std::size_t i = 0; i < edits_.size(); ++i) if (edits_[i].node == &node) return i;
        auto& edit = edits_.emplace_back(&node, &storage_.budget);
        edit.attributes.reserve(node.attribute_nodes().size() + 2);
        for (const auto& a : node.attribute_nodes()) {
            auto& copy = edit.attributes.emplace_back(&storage_.budget);
            copy.name = a.name; copy.local_name = a.local_name; copy.namespace_uri = a.namespace_uri;
            copy.value = a.value; copy.type = a.type; copy.defaulted = a.defaulted;
        }
        return edits_.size() - 1;
    }
    void commit() noexcept { for (auto& edit : edits_) edit.node->attribute_nodes().swap(edit.attributes); }
    static const Attribute* local_binding(std::span<const Attribute> attrs, SV p) {
        for (const auto& a : attrs) if (a.namespace_uri == xmlns_uri &&
            (p.empty() ? a.name == "xmlns" : SV(a.name).starts_with("xmlns:") && SV(a.name).substr(6) == p)) return &a;
        return nullptr;
    }
    static SV scope(const Node* node, SV p) {
        if (p == "xml") return xml_uri;
        for (; node; node = node->parent()) if (const auto* a = local_binding(node->attributes(), p)) return a->value;
        return {};
    }
    static SV proposed_scope(std::span<const Attribute> attrs, const Node* parent, SV p) {
        if (const auto* a = local_binding(attrs, p)) return a->value;
        return scope(parent, p);
    }
    void xmlns(Attrs& attrs, SV p, SV uri) {
        std::pmr::string spelling("xmlns", &storage_.budget);
        if (!p.empty()) { spelling += ':'; spelling += p; }
        Attribute* target = nullptr;
        for (auto& a : attrs) if (a.name == spelling) { target = &a; break; }
        if (!target) target = &attrs.emplace_back(&storage_.budget);
        target->name = spelling; target->local_name = p.empty() ? SV("xmlns") : p;
        target->namespace_uri = xmlns_uri; target->value = uri; target->type = "CDATA"; target->defaulted = false;
    }
    void freeze_children(Node& node, SV p, SV old_uri) {
        if (!p.empty() && old_uri.empty()) return;
        for (const auto* child : node.child_nodes()) if (child->kind() == NodeKind::element && !local_binding(child->attributes(), p)) {
            const auto index = stage(const_cast<Node&>(*child));
            xmlns(edits_[index].attributes, p, old_uri);
        }
    }
    void ensure_binding(Node& node, std::size_t index, SV p, SV uri, SV element_name, SV element_uri) {
        if (!storage_.namespaces || proposed_scope(edits_[index].attributes, node.parent_, p) == uri) return;
        if (prefix(element_name) == p && element_uri != uri)
            fail(ErrorCode::namespace_error, "Namespace prefix conflicts with the element name", &node);
        for (const auto& a : edits_[index].attributes) if (a.namespace_uri != xmlns_uri && !prefix(a.name).empty() &&
            prefix(a.name) == p && a.namespace_uri != uri)
            fail(ErrorCode::namespace_error, "Namespace prefix conflicts with an attribute", &node);
        const auto old_uri = scope(&node, p);
        xmlns(edits_[index].attributes, p, uri);
        freeze_children(node, p, old_uri);
    }
    void check_bindings(const Node& node, std::span<const Attribute> attrs) {
        if (proposed_scope(attrs, node.parent_, prefix(node.name())) != node.namespace_uri())
            fail(ErrorCode::namespace_error, "Namespace edit changes the element's expanded name", &node);
        for (const auto& a : attrs) if (a.namespace_uri != xmlns_uri && !prefix(a.name).empty() &&
            proposed_scope(attrs, node.parent_, prefix(a.name)) != a.namespace_uri)
            fail(ErrorCode::namespace_error, "Namespace edit changes an attribute's expanded name", &node);
    }
    void freeze_move(Node& node, const Node* destination) {
        if (!storage_.namespaces || node.kind_ != NodeKind::element || node.parent_ == destination) return;
        auto preserve = [&](SV p, SV uri) {
            if (p == "xml" || local_binding(node.attribute_nodes(), p) || scope(destination, p) == uri) return;
            const auto index = stage(node);
            if (!local_binding(edits_[index].attributes, p)) xmlns(edits_[index].attributes, p, uri);
        };
        preserve({}, scope(node.parent_, {}));
        for (auto* ancestor = node.parent_; ancestor; ancestor = ancestor->parent_)
            for (const auto& a : ancestor->attributes()) if (a.namespace_uri == xmlns_uri && a.name != "xmlns") {
                const auto p = SV(a.name).substr(6);
                preserve(p, scope(node.parent_, p));
            }
    }
    static std::size_t height(const Node& root) {
        std::size_t depth = 0, maximum = 0;
        auto* node = &root;
        for (;;) {
            if (node->kind() == NodeKind::element) maximum = std::max(maximum, ++depth);
            if (node->first_child()) { node = node->first_child(); continue; }
            for (;;) {
                if (node->kind() == NodeKind::element) --depth;
                if (node == &root) return maximum;
                if (node->next_sibling()) { node = node->next_sibling(); break; }
                node = node->parent();
            }
        }
    }
    void hierarchy(Node& parent, Node& child, const Node* reference) {
        if (parent.kind_ != NodeKind::element && parent.kind_ != NodeKind::document)
            fail(ErrorCode::invalid_state, "Node cannot have children", &parent);
        for (auto* n = &parent; n; n = n->parent_) if (n == &child) fail(ErrorCode::invalid_state, "DOM edit would create a cycle", &child);
        if (reference && reference->parent_ != &parent) fail(ErrorCode::invalid_state, "Reference is not a child of this parent", reference);
        if (child.kind_ == NodeKind::document || (parent.kind_ == NodeKind::element && child.kind_ == NodeKind::document_type) ||
            (parent.kind_ == NodeKind::document && child.kind_ != NodeKind::element && child.kind_ != NodeKind::document_type &&
             child.kind_ != NodeKind::comment && child.kind_ != NodeKind::processing_instruction))
            fail(ErrorCode::invalid_state, "Invalid document hierarchy", &child);
        if (parent.kind_ == NodeKind::document) {
            bool element = false, doctype = false;
            auto visit = [&](const Node* n) {
                if (n->kind() == NodeKind::element) { if (element) fail(ErrorCode::invalid_state, "Document already has a root element", n); element = true; }
                if (n->kind() == NodeKind::document_type) {
                    if (doctype || element) fail(ErrorCode::invalid_state, "DOCTYPE must occur once before the root element", n);
                    doctype = true;
                }
            };
            for (const auto* n : parent.child_nodes()) { if (n == reference) visit(&child); if (n != &child) visit(n); }
            if (!reference) visit(&child);
        }
        std::size_t parent_depth = 0;
        for (auto* n = &parent; n; n = n->parent_) if (n->kind_ == NodeKind::element) ++parent_depth;
        const auto subtree_height = height(child);
        if (subtree_height > storage_.depth_limit || parent_depth > storage_.depth_limit - subtree_height)
            fail(ErrorCode::resource_limit, "Element nesting limit exceeded by DOM edit", &child);
    }
    void unlink(Node& node) noexcept {
        if (!node.parent_) return;
        auto& siblings = node.parent_->child_nodes();
        // Text replacement detaches from the back. Avoid scanning every child
        // for each removal, which makes clearing a wide element quadratic.
        const auto position = siblings.back() == &node ? siblings.end() - 1 : std::find(siblings.begin(), siblings.end(), &node);
        assert(position != siblings.end());
        siblings.erase(position);
        if (node.previous_) node.previous_->next_ = node.next_;
        if (node.next_) node.next_->previous_ = node.previous_;
        if (&node == storage_.element) storage_.element = nullptr;
        if (&node == storage_.doctype) storage_.doctype = nullptr;
        node.parent_ = node.previous_ = node.next_ = nullptr;
    }
    static void link(Node& parent, Node& child, const Node* reference) {
        const auto position = reference ? std::find(parent.child_nodes().begin(), parent.child_nodes().end(), reference) : parent.child_nodes().end();
        child.previous_ = position == parent.child_nodes().begin() ? nullptr : const_cast<Node*>(*(position - 1));
        child.next_ = position == parent.child_nodes().end() ? nullptr : const_cast<Node*>(*position);
        parent.child_nodes().insert(position, &child); // Capacity is reserved before committing.
        child.parent_ = &parent;
        if (child.previous_) child.previous_->next_ = &child;
        if (child.next_) child.next_->previous_ = &child;
    }
    SV expanded_uri(Name parts, SV uri, bool attribute) {
        text(uri);
        if (!storage_.namespaces) { if (!uri.empty()) fail(ErrorCode::namespace_error, "Namespace processing is disabled"); return {}; }
        if (parts.prefix == "xml" && uri.empty()) uri = xml_uri;
        if (parts.prefix == "xmlns" || uri == xmlns_uri || (attribute && parts.prefix.empty() && !uri.empty()))
            fail(ErrorCode::namespace_error, "Illegal expanded name");
        binding(parts.prefix, uri);
        return uri;
    }
    Node* fresh(NodeKind kind, SV value, SV target = {}) {
        data(kind, value);
        if (kind == NodeKind::processing_instruction) {
            name(target, storage_.namespaces, false);
            if (target.size() == 3 && (target[0] == 'x' || target[0] == 'X') &&
                (target[1] == 'm' || target[1] == 'M') && (target[2] == 'l' || target[2] == 'L'))
                fail(ErrorCode::syntax, "XML is a reserved processing-instruction target");
        }
        auto* node = storage_.make_node(kind);
        try { node->mutable_value() = value; storage_.atoms.assign(node->mutable_name(), target); storage_.atoms.assign(node->source_, "<generated>"); }
        catch (...) { storage_.destroy_node(node); throw; }
        return node;
    }
public:
    explicit DomEditor(DomStorage& storage) : storage_(storage), edits_(&storage.budget) {}
    void root_source(SV source) { storage_.atoms.assign(storage_.root->source_, source); }
    const Node* create_element(SV spelling, SV uri) {
        const auto parts = name(spelling, storage_.namespaces);
        uri = expanded_uri(parts, uri, false);
        if (!storage_.depth_limit) fail(ErrorCode::resource_limit, "Element nesting limit is zero");
        auto* node = storage_.make_node(NodeKind::element);
        try {
            storage_.atoms.assign(node->mutable_name(), spelling); storage_.atoms.assign(node->data_.element.uri, uri); storage_.atoms.assign(node->source_, "<generated>");
            if (storage_.namespaces && !uri.empty() && parts.prefix != "xml") xmlns(node->attribute_nodes(), parts.prefix, uri);
        } catch (...) { storage_.destroy_node(node); throw; }
        return node;
    }
    const Node* create_data(NodeKind kind, SV value, SV target = {}) { return fresh(kind, value, target); }
    void insert(const Node& parent_arg, const Node& child_arg, const Node* reference) {
        auto& parent = owned(parent_arg);
        auto& child = owned(child_arg, true);
        if (reference) owned(*reference, true);
        hierarchy(parent, child, reference);
        if (reference == &child || (child.parent_ == &parent && !reference && !child.next_)) return;
        freeze_move(child, &parent);
        parent.child_nodes().reserve(parent.child_nodes().size() + (child.parent_ != &parent ? 1u : 0u));
        commit();
        unlink(child);
        link(parent, child, reference);
        if (&parent == storage_.root) {
            if (child.kind_ == NodeKind::element) storage_.element = &child;
            if (child.kind_ == NodeKind::document_type) storage_.doctype = &child;
        }
        if (child.kind_ == NodeKind::text) child.ignorable_whitespace_ = false;
    }
    void remove(const Node& parent_arg, const Node& child_arg) {
        auto& parent = owned(parent_arg);
        auto& child = owned(child_arg, true);
        if (child.parent_ != &parent) fail(ErrorCode::invalid_state, "Node is not a child of this parent", &child);
        freeze_move(child, nullptr);
        commit(); unlink(child);
    }
    void erase(const Node& argument) {
        auto& root = owned(argument, true);
        if (&root == storage_.root) fail(ErrorCode::invalid_state, "Cannot erase the document node", &root);
        unlink(root);
        if (&root == storage_.declaration_doctype) {
            storage_.declaration_doctype = nullptr;
            std::pmr::vector<Event> empty(&storage_.budget); storage_.declarations.swap(empty);
        }
        auto* node = &root;
        for (;;) {
            if (node->first_child()) { node = const_cast<Node*>(node->first_child()); continue; }
            for (;;) {
                const bool done = node == &root;
                auto* next = node->next_; auto* parent = node->parent_;
                storage_.destroy_node(node);
                if (done) return;
                if (next) { node = next; break; }
                node = parent;
            }
        }
    }
    void rename(const Node& argument, SV spelling, SV uri) {
        auto& node = owned(argument);
        if (node.kind_ != NodeKind::element) fail(ErrorCode::invalid_state, "Only element names can be changed", &node);
        const auto parts = name(spelling, storage_.namespaces);
        uri = expanded_uri(parts, uri, false);
        auto new_name = storage_.atoms.get(spelling);
        auto new_uri = storage_.atoms.get(uri);
        const auto index = stage(node);
        ensure_binding(node, index, parts.prefix, uri, spelling, uri);
        commit();
        new_name.swap_into(node.data_.element.name); new_uri.swap_into(node.data_.element.uri);
        for (const auto* child : node.child_nodes()) if (child->kind() == NodeKind::text) const_cast<Node*>(child)->ignorable_whitespace_ = false;
    }
    void attribute(const Node& argument, SV spelling, SV value, SV uri) {
        auto& node = owned(argument);
        if (node.kind_ != NodeKind::element) fail(ErrorCode::invalid_state, "Attributes require an element", &node);
        const auto parts = name(spelling, storage_.namespaces);
        text(value);
        const bool declaration = storage_.namespaces && (spelling == "xmlns" || parts.prefix == "xmlns");
        if (declaration) {
            if (!uri.empty() && uri != xmlns_uri) fail(ErrorCode::namespace_error, "Namespace declarations use the XMLNS namespace", &node);
            uri = xmlns_uri;
            binding(spelling == "xmlns" ? SV{} : parts.local, value);
        } else uri = expanded_uri(parts, uri, true);
        const auto index = stage(node);
        auto& attrs = edits_[index].attributes;
        Attribute* target = nullptr;
        for (auto& a : attrs) if (a.namespace_uri == uri && a.local_name == parts.local) { target = &a; break; }
        for (const auto& a : attrs) if (&a != target && a.name == spelling)
            fail(ErrorCode::namespace_error, "Duplicate qualified attribute name", &node);
        if (!target) target = &attrs.emplace_back(&storage_.budget);
        const bool same_name = target->name == spelling;
        target->name = spelling; target->local_name = parts.local; target->namespace_uri = uri; target->value = value;
        if (!same_name || target->type.empty()) target->type = "CDATA";
        target->defaulted = false;
        if (declaration) {
            check_bindings(node, attrs);
            const auto p = spelling == "xmlns" ? SV{} : parts.local;
            const auto old_uri = scope(&node, p);
            if (old_uri != value) freeze_children(node, p, old_uri);
        } else if (storage_.namespaces && !parts.prefix.empty()) ensure_binding(node, index, parts.prefix, uri, node.name(), node.namespace_uri());
        commit();
    }
    bool remove_attribute(const Node& argument, SV first, SV local, bool expanded) {
        auto& node = owned(argument);
        if (node.kind_ != NodeKind::element) fail(ErrorCode::invalid_state, "Attributes require an element", &node);
        const auto found = std::find_if(node.attribute_nodes().begin(), node.attribute_nodes().end(), [&](const auto& a) {
            return expanded ? a.namespace_uri == first && a.local_name == local : a.name == first;
        });
        if (found == node.attribute_nodes().end()) return false;
        const bool declaration = storage_.namespaces && found->namespace_uri == xmlns_uri;
        const SV p = declaration && found->name != "xmlns" ? SV(found->name).substr(6) : SV{};
        const auto index = stage(node);
        auto& attrs = edits_[index].attributes;
        attrs.erase(attrs.begin() + (found - node.attribute_nodes().begin()));
        if (declaration) {
            check_bindings(node, attrs);
            const auto old_uri = scope(&node, p);
            if (old_uri != proposed_scope(attrs, node.parent_, p)) freeze_children(node, p, old_uri);
        }
        commit(); return true;
    }
    void value(const Node& argument, SV value) {
        auto& node = owned(argument);
        if (node.kind_ != NodeKind::text && node.kind_ != NodeKind::comment && node.kind_ != NodeKind::processing_instruction)
            fail(ErrorCode::invalid_state, "Only text, comment, or PI data can be changed", &node);
        data(node.kind_, value);
        std::pmr::string replacement(value, &storage_.budget);
        node.mutable_value().swap(replacement); node.ignorable_whitespace_ = false;
    }
    void text_content(const Node& argument, SV value) {
        auto& node = owned(argument);
        if (node.kind_ != NodeKind::element) fail(ErrorCode::invalid_state, "Text-content replacement requires an element", &node);
        text(value);
        for (const auto* child : node.child_nodes()) freeze_move(const_cast<Node&>(*child), nullptr);
        Node* replacement = value.empty() ? nullptr : fresh(NodeKind::text, value);
        try { if (replacement) node.child_nodes().reserve(std::max<std::size_t>(1, node.child_nodes().size())); }
        catch (...) { if (replacement) storage_.destroy_node(replacement); throw; }
        commit();
        while (!node.child_nodes().empty()) unlink(*const_cast<Node*>(node.child_nodes().back()));
        if (replacement) link(node, *replacement, nullptr);
    }
};

template<class Function> auto edit(DomStorage* storage, Function&& function) -> Result<std::invoke_result_t<Function, DomEditor&>> {
    using Value = std::invoke_result_t<Function, DomEditor&>;
    try {
        if (!storage) fail(ErrorCode::invalid_state, "Cannot edit a moved-from document");
        DomEditor editor(*storage);
        if constexpr (std::is_void_v<Value>) { function(editor); return {}; }
        else return function(editor);
    } catch (MutationFailure& failure) { return std::unexpected(std::move(failure.error)); }
    catch (const std::bad_alloc&) { return std::unexpected(Error{ErrorCode::resource_limit, "DOM edit allocation limit exceeded", {}, {}}); }
}
} // namespace artaxerces::detail

namespace artaxerces {
Result<Document> Document::create(Options options) {
    if (!options.memory) return std::unexpected(Error{ErrorCode::invalid_state, "Missing memory resource", {}, {}});
    try {
        auto storage = std::make_unique<detail::DomStorage>(options);
        detail::DomEditor(*storage).root_source(options.source_name);
        return Document(std::move(storage));
    } catch (const std::bad_alloc&) { return std::unexpected(Error{ErrorCode::resource_limit, "DOM allocation limit exceeded", {}, {}}); }
}
Result<const Node*> Document::create_element(std::string_view name, std::string_view uri) { return detail::edit(storage_.get(), [&](auto& e) { return e.create_element(name, uri); }); }
Result<const Node*> Document::create_text(std::string_view value) { return detail::edit(storage_.get(), [&](auto& e) { return e.create_data(NodeKind::text, value); }); }
Result<const Node*> Document::create_comment(std::string_view value) { return detail::edit(storage_.get(), [&](auto& e) { return e.create_data(NodeKind::comment, value); }); }
Result<const Node*> Document::create_processing_instruction(std::string_view target, std::string_view data) { return detail::edit(storage_.get(), [&](auto& e) { return e.create_data(NodeKind::processing_instruction, data, target); }); }
Result<void> Document::append_child(const Node& parent, const Node& child) { return insert_before(parent, child, nullptr); }
Result<void> Document::insert_before(const Node& parent, const Node& child, const Node* reference) { return detail::edit(storage_.get(), [&](auto& e) { e.insert(parent, child, reference); }); }
Result<void> Document::remove_child(const Node& parent, const Node& child) { return detail::edit(storage_.get(), [&](auto& e) { e.remove(parent, child); }); }
Result<void> Document::erase(const Node& node) { return detail::edit(storage_.get(), [&](auto& e) { e.erase(node); }); }
Result<void> Document::rename_element(const Node& node, std::string_view name, std::string_view uri) { return detail::edit(storage_.get(), [&](auto& e) { e.rename(node, name, uri); }); }
Result<void> Document::set_attribute(const Node& node, std::string_view name, std::string_view value, std::string_view uri) { return detail::edit(storage_.get(), [&](auto& e) { e.attribute(node, name, value, uri); }); }
Result<bool> Document::remove_attribute(const Node& node, std::string_view name) { return detail::edit(storage_.get(), [&](auto& e) { return e.remove_attribute(node, name, {}, false); }); }
Result<bool> Document::remove_attribute(const Node& node, std::string_view uri, std::string_view local) { return detail::edit(storage_.get(), [&](auto& e) { return e.remove_attribute(node, uri, local, true); }); }
Result<void> Document::set_value(const Node& node, std::string_view value) { return detail::edit(storage_.get(), [&](auto& e) { e.value(node, value); }); }
Result<void> Document::set_text_content(const Node& node, std::string_view value) { return detail::edit(storage_.get(), [&](auto& e) { e.text_content(node, value); }); }
} // namespace artaxerces
