#include "test.hpp"
#include <artaxerces/dom.hpp>

#include <algorithm>
#include <cstring>
#include <iostream>
#include <stdexcept>
#include <utility>

using namespace artaxerces;

struct StringSource final : ByteSource {
    std::string data;
    std::size_t cursor = 0, chunk;
    explicit StringSource(std::string text, std::size_t size = 8192) : data(std::move(text)), chunk(size) {}
    Result<std::size_t> read(std::span<std::byte> out) override {
        auto count = std::min({out.size(), chunk, data.size() - cursor});
        if (count) std::memcpy(out.data(), data.data() + cursor, count);
        cursor += count;
        return count;
    }
};

struct TrackingMemory final : std::pmr::memory_resource {
    std::size_t remaining, live = 0, peak = 0, allocations = 0;
    explicit TrackingMemory(std::size_t count = static_cast<std::size_t>(-1)) : remaining(count) {}
    void* do_allocate(std::size_t n, std::size_t alignment) override {
        if (!remaining) throw std::bad_alloc();
        --remaining;
        void* p = std::pmr::new_delete_resource()->allocate(n, alignment);
        live += n;
        peak = std::max(peak, live);
        ++allocations;
        return p;
    }
    void do_deallocate(void* p, std::size_t n, std::size_t alignment) override {
        live -= n;
        std::pmr::new_delete_resource()->deallocate(p, n, alignment);
    }
    bool do_is_equal(const std::pmr::memory_resource& other) const noexcept override { return this == &other; }
};

static void field(std::string& out, std::string_view value) {
    out += std::to_string(value.size()) + ':';
    out += value;
}
static void snapshot(std::string& out, const Node& node) {
    out += '[' + std::to_string(static_cast<int>(node.kind()));
    field(out, node.name()); field(out, node.local_name()); field(out, node.namespace_uri()); field(out, node.value());
    out += node.ignorable_whitespace() ? '1' : '0';
    for (const auto& a : node.attributes()) {
        field(out, a.name); field(out, a.local_name); field(out, a.namespace_uri); field(out, a.value); field(out, a.type);
        out += a.defaulted ? '1' : '0';
    }
    auto location = node.location();
    field(out, location.source);
    field(out, std::to_string(location.byte_offset));
    field(out, std::to_string(location.line));
    field(out, std::to_string(location.column));
    const Node* previous = nullptr;
    for (const auto* child : node.children()) {
        CHECK(child->parent() == &node && child->previous_sibling() == previous);
        if (previous) CHECK(previous->next_sibling() == child);
        snapshot(out, *child);
        previous = child;
    }
    CHECK(!previous || !previous->next_sibling());
    CHECK(node.first_child() == (node.children().empty() ? nullptr : node.children().front()));
    CHECK(node.last_child() == previous);
    out += ']';
}

static Result<Document> tree_fixture() {
    std::string input = "<?xml version='1.0'?><!--before--><?start now?>"
                        "<r xmlns='urn:r' xmlns:p='urn:p' a='&lt;&amp;&#9;' p:a='namespaced'>"
                        "A&amp;<![CDATA[B]]>é\r\n<x>nested</x>tail<!--inside--><?pi data?></r><!--after-->";
    DomParser parser(Options{Validation::well_formed});
    return parser.parse(input);
}

TEST_CASE("dom.document_metadata_and_order") {
    auto result = tree_fixture();
    CHECK(result.has_value()); if (!result) return;
    auto& doc = *result;
    const auto* root = doc.root();
    const auto* element = doc.document_element();
    CHECK(root && root->kind() == NodeKind::document && root->parent() == nullptr);
    CHECK(root->children().size() == 4 && root->children()[2] == element);
    CHECK(!doc.doctype() && doc.declarations().empty());
    CHECK(doc.xml_declaration() && doc.xml_declaration()->declaration_kind == DeclarationKind::xml);
    CHECK(doc.xml_declaration()->text == " version='1.0'");
    CHECK(!doc.xml_declaration()->in_dtd);
}

TEST_CASE("dom.namespace_attributes") {
    auto result = tree_fixture();
    CHECK(result.has_value()); if (!result) return;
    auto& doc = *result;
    const auto* element = doc.document_element();
    CHECK(element->name() == "r" && element->local_name() == "r" && element->namespace_uri() == "urn:r");
    CHECK(element->attributes().size() == 4);
    CHECK(element->attribute("a") && element->attribute("a")->value == "<&\t");
    CHECK(element->attribute("urn:p", "a") && element->attribute("urn:p", "a")->name == "p:a");
    CHECK(element->attribute("", "a") == element->attribute("a"));
    CHECK(element->attribute("http://www.w3.org/2000/xmlns/", "p"));
    CHECK(!element->attribute("missing") && !element->attribute("urn:missing", "a"));
}

TEST_CASE("dom.mixed_content_and_tree_links") {
    auto result = tree_fixture();
    CHECK(result.has_value()); if (!result) return;
    auto& doc = *result;
    const auto* root = doc.root();
    const auto* element = doc.document_element();
    CHECK(element->children().size() == 5);
    CHECK(element->first_child()->kind() == NodeKind::text && element->first_child()->value() == "A&Bé\n");
    CHECK(element->children()[1]->kind() == NodeKind::element && element->children()[1]->name() == "x");
    CHECK(element->children()[2]->value() == "tail");
    CHECK(element->children()[3]->kind() == NodeKind::comment && element->children()[3]->text_content() == "inside");
    CHECK(element->last_child()->kind() == NodeKind::processing_instruction && element->last_child()->name() == "pi");
    CHECK(element->last_child()->text_content() == "data");
    CHECK(root->text_content() == "A&Bé\nnestedtail" && element->text_content() == root->text_content());
    CHECK(root->first_child()->text_content() == "before");
    std::string trace;
    snapshot(trace, *root);
}

TEST_CASE("dom.ownership_and_moves") {
    auto result = tree_fixture();
    CHECK(result.has_value()); if (!result) return;
    auto& doc = *result;
    const auto* element = doc.document_element();
    const auto* text = element->first_child();
    Document moved(std::move(doc));
    CHECK(moved.document_element() == element && text->parent() == element);
    CHECK(!doc.root() && !doc.document_element() && !doc.doctype() && !doc.xml_declaration());
    CHECK(doc.declarations().empty() && doc.memory_stats().live_bytes == 0);
    auto other = DomParser(Options{Validation::well_formed}).parse("<other/>");
    CHECK(other.has_value()); if (!other) return;
    *other = std::move(moved);
    CHECK(other->document_element() == element && text->value() == "A&Bé\n");
    CHECK(!moved.root());
}

static constexpr std::string_view dtd_document =
    "<?xml version='1.0'?><!--before--><!DOCTYPE r [<!--dtd--><?in dtd?>"
    "<!ELEMENT r (a*)><!ELEMENT a (#PCDATA)>"
    "<!ATTLIST a id ID #IMPLIED ref IDREF #IMPLIED kind (x|y) 'x'>"
    "<!ENTITY word 'hello'><!ENTITY markup '<a>entity</a>'>"
    "<!NOTATION image PUBLIC ''><!ENTITY logo SYSTEM 'logo.bin' NDATA image>]><!--between-->"
    "<r>\n<a id='one'>&word;<![CDATA[ world]]>&amp;é</a>\n<a ref='one'/>&markup;</r><?end done?>";

TEST_CASE("dom.doctype_and_misc_nodes") {
    const auto xml = dtd_document;
    DomParser parser(Options{Validation::dtd});
    auto baseline = parser.parse(xml);
    CHECK(baseline.has_value()); if (!baseline) return;
    CHECK(baseline->root()->children().size() == 5);
    const auto* doctype = baseline->doctype();
    CHECK(doctype && doctype->kind() == NodeKind::document_type && doctype->name() == "r");
    CHECK(doctype->value().starts_with("<!DOCTYPE r [") && doctype->text_content().empty());
    CHECK(doctype->children().size() == 2 && doctype->first_child()->value() == "dtd");
    CHECK(doctype->last_child()->name() == "in" && doctype->last_child()->value() == "dtd");
    CHECK(doctype->next_sibling()->value() == "between");
}

TEST_CASE("dom.declaration_summaries") {
    const auto xml = dtd_document;
    DomParser parser(Options{Validation::dtd});
    auto baseline = parser.parse(xml);
    CHECK(baseline.has_value()); if (!baseline) return;
    CHECK(baseline->declarations().size() == 9);
    bool enumeration = false, notation = false, entity = false, unparsed = false;
    for (const auto& d : baseline->declarations()) {
        CHECK(d.in_dtd && d.attributes.empty() && d.source == "<input>");
        if (d.declaration_kind == DeclarationKind::attribute && d.name == "kind") {
            enumeration = true;
            CHECK(d.owner_name == "a" && d.declared_type == "ENUMERATION" && d.text == "x");
            CHECK(d.enumeration.size() == 2 && d.enumeration[0] == "x" && d.enumeration[1] == "y");
            CHECK(d.attribute_default == AttributeDefault::value);
        }
        if (d.declaration_kind == DeclarationKind::notation) {
            notation = true;
            CHECK(d.name == "image" && d.has_public_id && d.public_id.empty() && !d.has_system_id);
        }
        if (d.declaration_kind == DeclarationKind::entity && d.name == "word") {
            entity = true; CHECK(d.text == "hello" && !d.external && !d.parameter);
        }
        if (d.declaration_kind == DeclarationKind::entity && d.name == "logo") {
            unparsed = true; CHECK(d.external && d.system_id == "logo.bin" && d.notation == "image");
        }
    }
    CHECK(enumeration && notation && entity && unparsed);
}

TEST_CASE("dom.dtd_text_and_attribute_defaults") {
    const auto xml = dtd_document;
    DomParser parser(Options{Validation::dtd});
    auto baseline = parser.parse(xml);
    CHECK(baseline.has_value()); if (!baseline) return;
    const auto* root = baseline->document_element();
    CHECK(root->first_child()->ignorable_whitespace());
    CHECK(root->text_content() == "\nhello world&é\nentity");
    const auto* first = root->children()[1];
    CHECK(first->children().size() == 1 && first->first_child()->value() == "hello world&é");
    CHECK(first->attribute("kind") && first->attribute("kind")->defaulted);
    CHECK(first->attribute("kind")->type == "ENUMERATION");
}

TEST_CASE("dom.chunked_tree_equivalence") {
    const auto xml = dtd_document;
    DomParser parser(Options{Validation::dtd});
    auto baseline = parser.parse(xml);
    CHECK(baseline.has_value()); if (!baseline) return;
    std::string expected;
    snapshot(expected, *baseline->root());
    for (std::size_t chunk = 1; chunk <= xml.size(); ++chunk) {
        auto parsed = parser.parse(std::make_unique<StringSource>(std::string(xml), chunk));
        CHECK(parsed.has_value()); if (!parsed) continue;
        std::string actual;
        snapshot(actual, *parsed->root());
        CHECK(actual == expected && parsed->declarations().size() == baseline->declarations().size());
    }
}

TEST_CASE("dom.doctype_without_declarations") {
    // DTD miscellaneous events also need correct ownership without summaries.
    auto misc = DomParser(Options{Validation::well_formed}).parse("<!DOCTYPE r [<!--dtd--><?dtd?>]><!--after--><r/>");
    CHECK(misc && misc->doctype()->children().size() == 2 && misc->root()->children().size() == 3);
    CHECK(misc && misc->declarations().empty());
}

TEST_CASE("dom.utf16_source_locations") {
    std::string utf16("\xff\xfe", 2);
    const std::u16string input = u"<?xml version='1.0' encoding='UTF-16'?><r>é\r\n😀<x/></r>";
    for (char16_t c : input) { utf16 += static_cast<char>(c & 255); utf16 += static_cast<char>(c >> 8); }
    Options options(Validation::well_formed); options.source_name = "utf16.xml";
    DomParser parser(options);
    for (std::size_t chunk : {1u, 2u, 3u, 17u, 8192u}) {
        auto result = parser.parse(std::make_unique<StringSource>(utf16, chunk));
        CHECK(result.has_value()); if (!result) continue;
        CHECK(result->document_element()->text_content() == "é\n😀");
        auto location = result->document_element()->last_child()->location();
        CHECK(location.source == "utf16.xml" && location.line == 2 && location.column == 2);
        CHECK(location.byte_offset == 2 + 2 * input.find(u"<x/>"));
    }
    auto span = parser.parse(std::as_bytes(std::span(utf16.data(), utf16.size())));
    CHECK(span && span->document_element()->text_content() == "é\n😀");
}

TEST_CASE("dom.external_entities_and_locations") {
    Options options(Validation::dtd);
    options.resolver = [](const ResourceRequest& request) -> Result<ResolvedSource> {
        if (request.system_id == "r.dtd")
            return ResolvedSource{std::make_unique<StringSource>("<!ELEMENT r (x)><!ELEMENT x (#PCDATA)><!ENTITY e SYSTEM 'e.xml'>", 1), "resolved/r.dtd"};
        CHECK(request.base_uri == "resolved/r.dtd");
        return ResolvedSource{std::make_unique<StringSource>("<x>external</x>", 1), "resolved/e.xml"};
    };
    options.validation = Validation::dtd;
    auto external = DomParser(options).parse("<!DOCTYPE r SYSTEM 'r.dtd'><r>&e;</r>");
    CHECK(external.has_value()); if (!external) return;
    CHECK(external->document_element()->text_content() == "external");
    auto location = external->document_element()->first_child()->location();
    CHECK(location.source == "resolved/e.xml" && location.byte_offset == 0);
    CHECK(external->declarations().size() == 3);
}

TEST_CASE("dom.rejects_malformed_input") {
    DomParser parser(Options{Validation::well_formed});
    for (auto xml : {"", "<r>", "<r/><x/>", "<p:r/>", "<r a='a' a='b'/>", "<r>&missing;</r>", "<r>\0</r>"}) {
        auto result = parser.parse(xml);
        CHECK(!result);
    }
    std::string nul("<r>\0</r>", 8);
    CHECK(!parser.parse(nul));
}

TEST_CASE("dom.parser_reuse") {
    DomParser parser(Options{Validation::well_formed});
    auto first = parser.parse("<first/>");
    auto second = parser.parse("<second/>");
    CHECK(first && second && first->document_element()->name() == "first" && second->document_element()->name() == "second");
    CHECK(!first->xml_declaration() && first->declarations().empty() && !first->doctype());
}

TEST_CASE("dom.missing_source") {
    DomParser parser(Options{Validation::well_formed});
    auto no_source = parser.parse(std::unique_ptr<ByteSource>{});
    CHECK(!no_source && no_source.error().code == ErrorCode::invalid_state);
}

TEST_CASE("dom.missing_external_resolver") {
    DomParser parser(Options{Validation::well_formed});
    auto unresolved = parser.parse("<!DOCTYPE r SYSTEM 'no.dtd'><r/>");
    CHECK(!unresolved && unresolved.error().code == ErrorCode::resolver);
}

TEST_CASE("dom.unresolved_idref") {
    auto late_failure = DomParser(Options{Validation::dtd}).parse(
        "<!DOCTYPE r [<!ELEMENT r EMPTY><!ATTLIST r ref IDREF #REQUIRED>]><r ref='missing'/>");
    CHECK(!late_failure && late_failure.error().code == ErrorCode::validity);
}

TEST_CASE("dom.skipped_entity_nodes") {
    DomParser parser(Options{Validation::well_formed});
    auto skipped = parser.parse("<!DOCTYPE r [<!ENTITY % p '<!ELEMENT r ANY>'>%p;]><r>a&unknown;b</r>");
    CHECK(skipped && skipped->document_element()->children().size() == 3);
    if (skipped) {
        const auto* reference = skipped->document_element()->children()[1];
        CHECK(reference->kind() == NodeKind::entity_reference && reference->name() == "unknown");
        CHECK(reference->text_content().empty() && skipped->document_element()->text_content() == "ab");
    }
}

TEST_CASE("dom.invalid_source_byte_count") {
    DomParser parser(Options{Validation::well_formed});
    struct BadCount final : ByteSource {
        Result<std::size_t> read(std::span<std::byte> out) override { return out.size() + 1; }
    };
    auto bad_count = parser.parse(std::make_unique<BadCount>());
    CHECK(!bad_count && bad_count.error().code == ErrorCode::io);
}

TEST_CASE("dom.source_error_details") {
    DomParser parser(Options{Validation::well_formed});
    struct ReadError final : ByteSource {
        Result<std::size_t> read(std::span<std::byte>) override {
            return std::unexpected(Error{ErrorCode::io, "read failed", {"source.xml", 42, 3, 4}, {"entity"}});
        }
    };
    auto read_error = parser.parse(std::make_unique<ReadError>());
    CHECK(!read_error && read_error.error().message == "read failed" && read_error.error().location.byte_offset == 42);
    CHECK(!read_error && read_error.error().entity_context == std::vector<std::string>{"entity"});
}

TEST_CASE("dom.source_exception") {
    DomParser parser(Options{Validation::well_formed});
    struct ThrowSource final : ByteSource {
        Result<std::size_t> read(std::span<std::byte>) override { throw std::runtime_error("source exception"); }
    };
    bool threw = false;
    try { (void)parser.parse(std::make_unique<ThrowSource>()); }
    catch (const std::runtime_error&) { threw = true; }
    CHECK(threw);
}

TEST_CASE("dom.namespaces_disabled") {
    Options options(Validation::well_formed); options.namespaces = false;
    auto no_namespaces = DomParser(options).parse("<p:r p:a='v'/>");
    CHECK(no_namespaces && no_namespaces->document_element()->name() == "p:r");
    CHECK(no_namespaces && no_namespaces->document_element()->local_name() == "p:r" && no_namespaces->document_element()->namespace_uri().empty());
}

TEST_CASE("dom.syntax_error_location") {
    Options options(Validation::well_formed);
    options.namespaces = true; options.source_name = "error.xml";
    auto syntax = DomParser(options).parse("<r>\r\n</wrong>");
    CHECK(!syntax && syntax.error().location.source == "error.xml" && syntax.error().location.line == 2);
}

TEST_CASE("dom.element_depth_limit") {
    Options options(Validation::well_formed);
    options.limits.element_depth = 2;
    auto depth = DomParser(options).parse("<r><a><b/></a></r>");
    CHECK(!depth && depth.error().code == ErrorCode::resource_limit);
}

TEST_CASE("dom.entity_byte_limit") {
    Options options(Validation::well_formed);
    options.limits.entity_bytes = 2;
    auto expansion = DomParser(options).parse("<!DOCTYPE r [<!ENTITY e 'long'>]><r>&e;</r>");
    CHECK(!expansion && expansion.error().code == ErrorCode::resource_limit);
}

static std::string allocation_fixture() {
    std::string xml = "<?xml version='1.0'?><!DOCTYPE r [<!ELEMENT r ANY><!ELEMENT leaf EMPTY>";
    std::string body;
    for (unsigned i = 0; i < 5; ++i) {
        const auto name = std::string(40, 'n') + std::to_string(i);
        xml += "<!ELEMENT " + name + " (leaf?)><!ATTLIST " + name + " kind (long_enum_value|other_enum_value) 'long_enum_value'>";
        body += '<' + name + "><leaf/></" + name + '>';
    }
    xml += "]><r>" + body + std::string(20000, 'x') + "</r>";
    return xml;
}

TEST_CASE("dom.allocation_failure_sweep") {
    const auto xml = allocation_fixture();
    bool succeeded = false;
    for (std::size_t allowance = 0; allowance < 2048 && !succeeded; ++allowance) {
        TrackingMemory memory(allowance);
        {
            Options options(Validation::dtd); options.memory = &memory; options.source_name = std::string(80, 's');
            auto result = DomParser(options).parse(xml);
            succeeded = result.has_value();
            if (!result) CHECK(result.error().code == ErrorCode::resource_limit);
            else {
                auto stats = result->memory_stats();
                CHECK(stats.live_bytes == memory.live && stats.peak_bytes == memory.peak && stats.allocations == memory.allocations);
                CHECK(result->document_element()->last_child()->value().size() == 20000);
            }
        }
        CHECK(memory.live == 0);
    }
    CHECK(succeeded);
}

TEST_CASE("dom.combined_memory_budget") {
    const auto xml = allocation_fixture();
    auto baseline = DomParser(Options{Validation::dtd}).parse(xml);
    CHECK(baseline.has_value()); if (!baseline) return;
    const auto peak = baseline->memory_stats().peak_bytes;
    for (auto limit : {std::size_t{0}, peak - 1, peak}) {
        TrackingMemory memory;
        {
            Options options(Validation::dtd); options.memory = &memory; options.limits.live_bytes = limit;
            auto result = DomParser(options).parse(xml);
            CHECK(result.has_value() == (limit == peak));
            if (!result) CHECK(result.error().code == ErrorCode::resource_limit);
            CHECK(memory.peak <= limit);
        }
        CHECK(memory.live == 0);
    }
}

TEST_CASE("dom.wide_tree_under_two_mebibyte_budget") {
    std::string xml = "<r>";
    for (unsigned i = 0; i < 8192; ++i) xml += "<a/>";
    xml += "</r>";
    TrackingMemory memory;
    {
        Options options(Validation::well_formed); options.memory = &memory;
        options.limits.live_bytes = 2 * 1024 * 1024;
        auto document = DomParser(options).parse(xml);
        CHECK(document && document->document_element()->children().size() == 8192);
        CHECK(memory.peak <= options.limits.live_bytes);
        if (document) CHECK(document->memory_stats().live_bytes == memory.live);
    }
    CHECK(memory.live == 0);
}

TEST_CASE("dom.large_text_single_byte_reads") {
    // Text fragmentation must not produce one DOM node per read or token.
    std::string long_text(100000, 'x');
    auto text = DomParser(Options{Validation::well_formed}).parse(std::make_unique<StringSource>("<r>" + long_text + "</r>", 1));
    CHECK(text && text->document_element()->children().size() == 1 && text->document_element()->text_content() == long_text);
}

TEST_CASE("dom.deep_tree_traversal_and_destruction") {
    // Traversal, text collection and destruction use bounded call stacks.
    std::string deep;
    for (unsigned i = 0; i < 2048; ++i) deep += "<r>";
    deep += "text";
    for (unsigned i = 0; i < 2048; ++i) deep += "</r>";
    Options options(Validation::well_formed); options.limits.element_depth = 2048;
    auto result = DomParser(options).parse(deep);
    CHECK(result && result->document_element()->text_content() == "text");
}

int main(int argc, char** argv) { return test::run(argc, argv); }
