#pragma once

#include <artaxerces/serializer.hpp>
#include <stdexcept>
#include <type_traits>

namespace mutation_cases {
using namespace artaxerces;
template<class T> T take(Result<T> result) {
    if (!result) throw std::runtime_error(result.error().message);
    if constexpr (!std::is_void_v<T>) return std::move(*result);
}
inline Document parse(std::string_view xml) { return take(DomParser(Options{Validation::well_formed}).parse(xml)); }
struct Case { std::string name, expected; Document document; };
inline std::vector<Case> cases() {
    std::vector<Case> result;
    {
        auto doc = take(Document::create(Options{Validation::well_formed}));
        const auto* root = take(doc.create_element("p:r", "urn:r"));
        take(doc.append_child(*doc.root(), *root));
        take(doc.set_attribute(*root, "attr", "\""));
        for (const auto* n : {take(doc.create_text("hello")), take(doc.create_element("leaf")),
                              take(doc.create_text("world")), take(doc.create_comment("c")),
                              take(doc.create_processing_instruction("pi"))}) take(doc.append_child(*root, *n));
        result.push_back({"build", "<p:r xmlns:p='urn:r' attr='&quot;'>hello<leaf/>world<!--c--><?pi?></p:r>", std::move(doc)});
    }
    {
        auto doc = parse("<r/>"); const auto* root = doc.document_element();
        const auto* child = take(doc.create_element("p:item", "urn:p"));
        take(doc.set_attribute(*child, "a", "<&\t\né"));
        take(doc.append_child(*root, *child));
        take(doc.set_text_content(*child, "hello & 😀"));
        result.push_back({"append", "<r><p:item xmlns:p='urn:p' a='&lt;&amp;&#9;&#10;é'>hello &amp; 😀</p:item></r>", std::move(doc)});
    }
    {
        auto doc = parse("<r><left xmlns='urn:left'><item/></left><right xmlns='urn:right'/></r>");
        const auto* root = doc.document_element();
        take(doc.append_child(*root->last_child(), *root->first_child()->first_child()));
        result.push_back({"move", "<r><left xmlns='urn:left'/><right xmlns='urn:right'><item xmlns='urn:left'/></right></r>", std::move(doc)});
    }
    {
        auto doc = parse("<r xmlns:p='urn:old'><box><p:item/></box></r>");
        take(doc.set_attribute(*doc.document_element(), "xmlns:p", "urn:new"));
        result.push_back({"rebind", "<r xmlns:p='urn:new'><box xmlns:p='urn:old'><p:item/></box></r>", std::move(doc)});
    }
    {
        auto doc = parse("<r xmlns='urn:old'><child/></r>");
        take(doc.rename_element(*doc.document_element(), "updated", "urn:new"));
        result.push_back({"rename", "<updated xmlns='urn:new'><child xmlns='urn:old'/></updated>", std::move(doc)});
    }
    {
        auto doc = parse("<r xmlns:p='urn:u' p:a='old'/>");
        take(doc.set_attribute(*doc.document_element(), "q:a", "new", "urn:u"));
        result.push_back({"attribute_prefix", "<r xmlns:p='urn:u' xmlns:q='urn:u' q:a='new'/>", std::move(doc)});
    }
    {
        auto doc = parse("<r>old<!--before--><?work old?><a>remove</a></r>");
        const auto* root = doc.document_element();
        take(doc.set_value(*root->children()[0], "A & \r"));
        take(doc.set_value(*root->children()[1], "after & literal"));
        take(doc.set_value(*root->children()[2], "new & < >"));
        take(doc.set_text_content(*root->last_child(), "x<é"));
        for (auto text : {"", "tail1", "tail2"}) take(doc.append_child(*root, *take(doc.create_text(text))));
        result.push_back({"text", "<r>A &amp; &#13;<!--after & literal--><?work new & < >?><a>x&lt;é</a>tail1tail2</r>", std::move(doc)});
    }
    return result;
}
} // namespace mutation_cases
