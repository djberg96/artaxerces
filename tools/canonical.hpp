#pragma once
#include <artaxerces/parser.hpp>
#include <algorithm>
#include <map>
#include <string>
#include <vector>

// The W3C suite's historical Second Canonical Form, not modern XML C14N.
class Canonical {
    std::string root_;
    std::map<std::string, std::string> notations_;
    bool emitted_ = false;
    static std::string escape(std::string_view s) {
        std::string out;
        for (char c : s) {
            switch (c) {
                case '&': out += "&amp;"; break; case '<': out += "&lt;"; break;
                case '>': out += "&gt;"; break; case '"': out += "&quot;"; break;
                case '\t': out += "&#9;"; break; case '\n': out += "&#10;"; break;
                case '\r': out += "&#13;"; break; default: out += c;
            }
        }
        return out;
    }
public:
    std::string output;
    void accept(const artaxerces::Event& e) {
        using namespace artaxerces;
        if (e.kind == EventKind::doctype) root_ = e.name;
        else if (e.kind == EventKind::declaration && e.declaration_kind == DeclarationKind::notation) {
            std::string value = "<!NOTATION " + std::string(e.name);
            if (e.has_public_id) value += " PUBLIC '" + std::string(e.public_id) + "'";
            else value += " SYSTEM";
            if (e.has_system_id) value += " '" + std::string(e.system_id) + "'";
            value += ">\n"; notations_[std::string(e.name)] = value;
        } else if (e.kind == EventKind::start_element) {
            if (!emitted_) {
                emitted_ = true;
                if (!notations_.empty()) { output += "<!DOCTYPE " + root_ + " [\n"; for (const auto& [key, value] : notations_) { (void)key; output += value; } output += "]>\n"; }
            }
            output += '<'; output += e.name;
            std::vector<const Attribute*> attrs;
            for (const auto& a : e.attributes) attrs.push_back(&a);
            std::sort(attrs.begin(), attrs.end(), [](auto a, auto b) { return a->name < b->name; });
            for (const auto* a : attrs) output += ' ' + std::string(a->name) + "=\"" + escape(a->value) + '"';
            output += '>';
        } else if (e.kind == EventKind::end_element) output += "</" + std::string(e.name) + '>';
        else if (e.kind == EventKind::text) output += escape(e.text);
        else if (e.kind == EventKind::processing_instruction) output += "<?" + std::string(e.name) + ' ' + std::string(e.text) + "?>";
    }
};
