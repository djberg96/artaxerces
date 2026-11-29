#pragma once

#include <artaxerces/dom.hpp>

// Project the retained tree into events for the conformance tool's historical
// canonical output. End-element locations and original text fragmentation are
// not retained by the DOM and are not needed for canonical output checks.
template<class Handler> void dom_events(const artaxerces::Document& document, Handler&& handler) {
    using namespace artaxerces;
    Event event(std::pmr::get_default_resource());
    event.kind = EventKind::start_document;
    handler(event);
    if (const auto* xml = document.xml_declaration()) handler(*xml);
    auto emit = [&](const Node& node, EventKind kind) {
        event.kind = kind;
        event.name = node.name(); event.local_name = node.local_name(); event.namespace_uri = node.namespace_uri();
        event.text = node.value(); event.ignorable_whitespace = node.ignorable_whitespace();
        event.in_dtd = node.parent() && node.parent()->kind() == NodeKind::document_type;
        event.attributes.clear();
        if (kind == EventKind::start_element)
            event.attributes.assign(node.attributes().begin(), node.attributes().end());
        handler(event);
    };
    const auto* root = document.root();
    auto* node = root->first_child();
    while (node) {
        switch (node->kind()) {
            case NodeKind::element: emit(*node, EventKind::start_element); break;
            case NodeKind::text: emit(*node, EventKind::text); break;
            case NodeKind::comment: emit(*node, EventKind::comment); break;
            case NodeKind::processing_instruction: emit(*node, EventKind::processing_instruction); break;
            case NodeKind::document_type:
                emit(*node, EventKind::doctype);
                for (const auto& declaration : document.declarations()) handler(declaration);
                break;
            case NodeKind::entity_reference: emit(*node, EventKind::skipped_entity); break;
            case NodeKind::document: break;
        }
        if (node->first_child()) { node = node->first_child(); continue; }
        for (;;) {
            if (node->kind() == NodeKind::element) emit(*node, EventKind::end_element);
            if (node->next_sibling()) { node = node->next_sibling(); break; }
            node = node->parent();
            if (node == root) { node = nullptr; break; }
        }
    }
    event.kind = EventKind::end_document;
    handler(event);
}
