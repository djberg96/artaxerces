#pragma once

#include <artaxerces/dom.hpp>
#include "budget.hpp"
#include "dom_atoms.hpp"
#include <new>
#include <optional>
#include <utility>

namespace artaxerces::detail {
struct DomStorage {
    // The resource precedes every object which allocates from it. Destruction is
    // flat, so even documents parsed with a large depth limit need no recursion.
    Budget budget;
    DomAtoms atoms;
    std::pmr::vector<Node*> nodes;
    std::pmr::vector<Event> declarations;
    std::optional<Event> xml_declaration;
    Node* root = nullptr;
    Node* element = nullptr;
    Node* doctype = nullptr;
    Node* current = nullptr;
    Node* declaration_doctype = nullptr;
    bool namespaces;
    std::size_t depth_limit;

    explicit DomStorage(const Options& options)
        : budget(options.memory, options.limits.live_bytes), atoms(&budget), nodes(&budget), declarations(&budget),
          namespaces(options.namespaces), depth_limit(options.limits.element_depth) {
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
            node->owner_ = this;
            node->ownership_index_ = nodes.size() - 1;
        } catch (...) {
            if (node) node->~Node();
            budget.deallocate(memory, sizeof(Node), alignof(Node));
            throw;
        }
        return node;
    }
    void destroy_node(Node* node) noexcept {
        atoms.release(node->source_);
        atoms.release(node->mutable_name());
        if (node->kind_ == NodeKind::element) atoms.release(node->data_.element.uri);
        const auto index = node->ownership_index_;
        nodes[index] = nodes.back();
        nodes[index]->ownership_index_ = index;
        nodes.pop_back();
        node->~Node();
        budget.deallocate(node, sizeof(Node), alignof(Node));
    }
    Node* append(NodeKind kind, const Event& event, Node* parent) {
        auto* node = make_node(kind);
        atoms.assign(node->mutable_name(), event.name);
        if (kind == NodeKind::element) atoms.assign(node->data_.element.uri, event.namespace_uri);
        else node->mutable_value() = event.text;
        atoms.assign(node->source_, event.source);
        node->byte_offset_ = event.byte_offset;
        node->line_ = event.line;
        node->column_ = event.column;
        node->ignorable_whitespace_ = event.ignorable_whitespace;
        node->parent_ = parent;
        if (kind == NodeKind::element) node->attribute_nodes().reserve(event.attributes.size());
        for (const auto& attribute : event.attributes) {
            auto& copy = node->attribute_nodes().emplace_back(&budget);
            copy.name = attribute.name;
            copy.local_name = attribute.local_name;
            copy.namespace_uri = attribute.namespace_uri;
            copy.value = attribute.value;
            copy.type = attribute.type;
            copy.defaulted = attribute.defaulted;
        }
        auto& children = parent->child_nodes();
        children.push_back(node);
        if (children.size() > 1) {
            auto* previous = const_cast<Node*>(children[children.size() - 2]);
            previous->next_ = node;
            node->previous_ = previous;
        }
        return node;
    }
    void accept(const Event& event) {
        switch (event.kind) {
            case EventKind::start_document: atoms.assign(root->source_, event.source); break;
            case EventKind::end_document: break;
            case EventKind::start_element:
                current = append(NodeKind::element, event, current);
                if (!element) element = current;
                break;
            case EventKind::end_element: current = current->parent_; break;
            case EventKind::text:
                if (auto* last = current->last_child(); last && last->kind() == NodeKind::text) {
                    auto* text = const_cast<Node*>(last);
                    text->mutable_value() += event.text;
                    text->ignorable_whitespace_ = text->ignorable_whitespace_ && event.ignorable_whitespace;
                } else append(NodeKind::text, event, current);
                break;
            case EventKind::comment:
            case EventKind::processing_instruction:
                append(event.kind == EventKind::comment ? NodeKind::comment : NodeKind::processing_instruction,
                       event, event.in_dtd ? doctype : current);
                break;
            case EventKind::doctype: declaration_doctype = doctype = append(NodeKind::document_type, event, root); break;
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

} // namespace artaxerces::detail
