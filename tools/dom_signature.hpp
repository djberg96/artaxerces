#pragma once

#include <artaxerces/dom.hpp>
#include <algorithm>
#include <utility>

namespace artaxerces_tools {
inline void signature_field(std::string& out, std::string_view value) {
    out += std::to_string(value.size()); out += ':'; out += value;
}

// A test representation, not XML canonicalization. Includes comments, PIs,
// namespace declarations, retained DTD markup, and effective declarations.
// Attribute order, source coordinates, XML declaration spelling, and defaulted
// provenance are excluded. Omitting the DTD also excludes attribute types.
inline std::string dom_signature(const artaxerces::Document& document, bool doctype = true, bool normalize_text = false) {
    using namespace artaxerces;
    std::string out;
    const auto* root = document.root();
    if (!root) return out;
    for (const auto* node = root; node;) {
        if (normalize_text && node->kind() == NodeKind::text) {
            std::string combined(node->value());
            while (node->next_sibling() && node->next_sibling()->kind() == NodeKind::text) {
                node = node->next_sibling(); combined += node->value();
            }
            if (!combined.empty()) {
                out += static_cast<char>(NodeKind::text);
                signature_field(out, {}); signature_field(out, {}); signature_field(out, {});
                signature_field(out, combined); signature_field(out, "0"); signature_field(out, "0");
            }
        } else if (doctype || node->kind() != NodeKind::document_type) {
            out += static_cast<char>(node->kind());
            signature_field(out, node->name()); signature_field(out, node->local_name());
            signature_field(out, node->namespace_uri()); signature_field(out, node->value());
            std::size_t children = 0;
            bool in_text = false;
            for (const auto* child : node->children()) {
                if (!doctype && child->kind() == NodeKind::document_type) continue;
                if (normalize_text && child->kind() == NodeKind::text) {
                    if (!child->value().empty()) { if (!in_text) ++children; in_text = true; }
                } else { ++children; in_text = false; }
            }
            signature_field(out, std::to_string(children));
            std::vector<const Attribute*> attributes;
            for (const auto& attribute : node->attributes()) attributes.push_back(&attribute);
            std::sort(attributes.begin(), attributes.end(), [](auto* a, auto* b) { return a->name < b->name; });
            signature_field(out, std::to_string(attributes.size()));
            for (const auto* a : attributes) {
                signature_field(out, a->name); signature_field(out, a->local_name);
                signature_field(out, a->namespace_uri); signature_field(out, a->value);
                if (doctype) signature_field(out, a->type);
            }
        }
        if ((doctype || node->kind() != NodeKind::document_type) && node->first_child()) { node = node->first_child(); continue; }
        while (node != root && !node->next_sibling()) node = node->parent();
        node = node == root ? nullptr : node->next_sibling();
    }
    if (doctype) {
        std::vector<std::string> declarations;
        for (const auto& declaration : document.declarations()) {
            std::string value;
            value += static_cast<char>(declaration.declaration_kind);
            value += static_cast<char>(declaration.attribute_default);
            signature_field(value, declaration.name); signature_field(value, declaration.owner_name);
            signature_field(value, declaration.declared_type); signature_field(value, declaration.text);
            signature_field(value, declaration.public_id); signature_field(value, declaration.system_id);
            signature_field(value, declaration.notation);
            for (bool flag : {declaration.parameter, declaration.external, declaration.has_public_id, declaration.has_system_id})
                value += flag ? '1' : '0';
            signature_field(value, std::to_string(declaration.enumeration.size()));
            for (const auto& item : declaration.enumeration) signature_field(value, item);
            declarations.push_back(std::move(value));
        }
        std::sort(declarations.begin(), declarations.end());
        signature_field(out, std::to_string(declarations.size()));
        for (const auto& declaration : declarations) signature_field(out, declaration);
    }
    return out;
}
} // namespace artaxerces_tools
