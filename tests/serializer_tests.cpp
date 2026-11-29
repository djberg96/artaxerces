#include "test.hpp"
#include <artaxerces/serializer.hpp>

#include <algorithm>
#include <cstring>
#include <stdexcept>
#include <utility>

using namespace artaxerces;
static Document parse_document(std::string_view xml, Options options = Options{Validation::well_formed}) {
    auto result = DomParser(std::move(options)).parse(xml);
    if (!result) throw std::runtime_error("Test input rejected: " + result.error().message);
    return std::move(*result);
}
static std::string output(const Document& document, SerializeOptions options = {}) {
    auto result = serialize(document, options);
    if (!result) throw std::runtime_error("Serialization failed: " + result.error().message);
    return std::move(*result);
}
static void field(std::string& out, std::string_view value) { out += std::to_string(value.size()) + ':'; out += value; }
static std::string signature(const Document& document, bool doctype = true) {
    std::string out;
    const auto* root = document.root();
    for (const auto* node = root; node;) {
        if (doctype || node->kind() != NodeKind::document_type) {
            out += static_cast<char>(node->kind());
            field(out, node->name()); field(out, node->local_name()); field(out, node->namespace_uri()); field(out, node->value());
            std::size_t children = 0;
            for (const auto* child : node->children()) if (doctype || child->kind() != NodeKind::document_type) ++children;
            field(out, std::to_string(children));
            std::vector<const Attribute*> attributes;
            for (const auto& attribute : node->attributes()) attributes.push_back(&attribute);
            std::sort(attributes.begin(), attributes.end(), [](auto* a, auto* b) { return a->name < b->name; });
            field(out, std::to_string(attributes.size()));
            for (const auto* a : attributes) {
                field(out, a->name); field(out, a->local_name); field(out, a->namespace_uri); field(out, a->value);
            }
        }
        if ((doctype || node->kind() != NodeKind::document_type) && node->first_child()) { node = node->first_child(); continue; }
        while (node != root && !node->next_sibling()) node = node->parent();
        node = node == root ? nullptr : node->next_sibling();
    }
    return out;
}
static void roundtrip(const Document& document, Options options = Options{Validation::well_formed}) {
    const auto xml = output(document);
    const auto reparsed = parse_document(xml, std::move(options));
    CHECK(signature(document) == signature(reparsed));
    CHECK(output(reparsed) == xml);
}
struct StringSink final : ByteSink {
    std::string value;
    std::size_t chunk, calls = 0, largest = 0;
    explicit StringSink(std::size_t count = 8192) : chunk(count) {}
    Result<std::size_t> write(std::span<const std::byte> bytes) override {
        ++calls;
        largest = std::max(largest, bytes.size());
        const auto count = std::min(bytes.size(), chunk);
        if (count) value.append(reinterpret_cast<const char*>(bytes.data()), count);
        return count;
    }
};
struct StringSource final : ByteSource {
    std::string value;
    std::size_t offset = 0;
    explicit StringSource(std::string text) : value(std::move(text)) {}
    Result<std::size_t> read(std::span<std::byte> bytes) override {
        const auto count = std::min<std::size_t>({bytes.size(), value.size() - offset, 1});
        if (count) std::memcpy(bytes.data(), value.data() + offset, count);
        offset += count;
        return count;
    }
};

TEST_CASE("serializer.utf8_declaration_and_empty_elements") {
    auto document = parse_document("<r><a></a><b/></r>");
    CHECK(output(document) == "<?xml version=\"1.0\" encoding=\"UTF-8\"?><r><a/><b/></r>");
    roundtrip(document);
}

TEST_CASE("serializer.omit_xml_declaration") {
    auto document = parse_document("<?xml version='1.0'?><r/>");
    SerializeOptions options; options.xml_declaration = false;
    CHECK(output(document, options) == "<r/>");
}

TEST_CASE("serializer.text_escaping_and_carriage_return") {
    auto document = parse_document("<r>&lt;&amp;&gt;]]&gt;&#13;\t\né😀</r>");
    const auto xml = output(document);
    CHECK(xml.find("<r>&lt;&amp;&gt;]]&gt;&#xD;\t\né😀</r>") != std::string::npos);
    roundtrip(document);
}

TEST_CASE("serializer.attribute_escaping_and_whitespace") {
    auto document = parse_document("<r a='&quot;&amp;&lt;&gt;&#9;&#10;&#13;&apos;'/>");
    CHECK(output(document).find("a=\"&quot;&amp;&lt;&gt;&#x9;&#xA;&#xD;'\"") != std::string::npos);
    roundtrip(document);
}

TEST_CASE("serializer.mixed_content_without_added_whitespace") {
    auto document = parse_document("<r>before<a>inside</a>between<b/>after<![CDATA[<raw>]]></r>");
    SerializeOptions options; options.xml_declaration = false;
    CHECK(output(document, options) == "<r>before<a>inside</a>between<b/>after&lt;raw&gt;</r>");
    roundtrip(document);
}

TEST_CASE("serializer.namespace_scopes_and_attributes") {
    auto document = parse_document("<r xmlns='urn:r' xmlns:p='urn:one' xmlns:q='urn:one' p:a='1' a='2'>"
                                   "<p:x xmlns:p='urn:two'><x xmlns=''/></p:x><q:x/></r>");
    roundtrip(document);
    CHECK(output(document).find("xmlns:p=\"urn:two\"") != std::string::npos);
    CHECK(output(document).find("xmlns=\"\"") != std::string::npos);
}

TEST_CASE("serializer.namespaces_disabled") {
    Options options(Validation::well_formed); options.namespaces = false;
    auto document = parse_document("<a:b:c p:x='v'/>", options);
    roundtrip(document, options);
}

TEST_CASE("serializer.comments_and_processing_instructions") {
    auto document = parse_document("<!--before & < >--><?start?><r><!--inside--><?go data & < >?></r><?end done?><!--after-->");
    const auto xml = output(document);
    CHECK(xml.find("<!--before & < >--><?start?>") != std::string::npos);
    CHECK(xml.find("<?go data & < >?>") != std::string::npos);
    roundtrip(document);
}

static constexpr std::string_view dtd_xml =
    "<!DOCTYPE r [<!--dtd--><?inside dtd?><!ELEMENT r (a*)><!ELEMENT a (#PCDATA)>"
    "<!ATTLIST a kind (x|y) 'x' tags NMTOKENS ' one   two '><!ENTITY word 'hello'>]><!--after-->"
    "<r><a>&word;</a><a kind='y'>other</a></r>";

TEST_CASE("serializer.doctype_defaults_and_expanded_entities") {
    Options options(Validation::dtd);
    auto document = parse_document(dtd_xml, options);
    const auto xml = output(document);
    CHECK(xml.find(document.doctype()->value()) != std::string::npos);
    CHECK(xml.find("<a kind=\"x\" tags=\"one two\">hello</a>") != std::string::npos);
    CHECK(xml.find("&word;</a>") == std::string::npos);
    roundtrip(document, options);
}

TEST_CASE("serializer.doctype_misc_not_duplicated") {
    auto document = parse_document(dtd_xml, Options{Validation::dtd});
    const auto xml = output(document);
    const auto comment = xml.find("<!--dtd-->");
    const auto pi = xml.find("<?inside dtd?>");
    CHECK(comment != std::string::npos && xml.find("<!--dtd-->", comment + 1) == std::string::npos);
    CHECK(pi != std::string::npos && xml.find("<?inside dtd?>", pi + 1) == std::string::npos);
}

TEST_CASE("serializer.doctype_retains_parameter_entity_carriage_return") {
    auto document = parse_document("<!DOCTYPE r [<!ENTITY % p '<!--a&#13;b-->'>%p;]><r/>");
    CHECK(document.doctype()->first_child()->value() == "a\rb");
    roundtrip(document); // The raw DTD keeps its character-reference spelling.
}

TEST_CASE("serializer.omit_doctype_with_explicit_defaults") {
    auto document = parse_document(dtd_xml, Options{Validation::dtd});
    SerializeOptions options; options.doctype = false;
    const auto xml = output(document, options);
    CHECK(xml.find("<!DOCTYPE") == std::string::npos && xml.find("<!--dtd-->") == std::string::npos);
    const auto reparsed = parse_document(xml);
    CHECK(signature(document, false) == signature(reparsed, false));
}

TEST_CASE("serializer.xml_standalone_and_version_normalization") {
    for (auto standalone : {"yes", "no"}) {
        auto document = parse_document("<?xml version='1.9' encoding='utf-8' standalone = '" + std::string(standalone) + "'?><r/>");
        CHECK(output(document) == "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"" + std::string(standalone) + "\"?><r/>");
        roundtrip(document);
    }
}

static std::string utf16(std::u16string_view text) {
    std::string bytes("\xff\xfe", 2);
    for (auto c : text) { bytes += static_cast<char>(c & 255); bytes += static_cast<char>(c >> 8); }
    return bytes;
}

TEST_CASE("serializer.utf16_input_becomes_utf8") {
    auto document = parse_document(utf16(u"<?xml version='1.0' encoding='UTF-16' standalone='yes'?><r a='é'>漢字😀</r>"));
    const auto xml = output(document);
    CHECK(xml.starts_with("<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>"));
    CHECK(xml.find("a=\"é\">漢字😀</r>") != std::string::npos);
    roundtrip(document);
}

TEST_CASE("serializer.external_resources_and_inherited_namespace") {
    Options options(Validation::dtd); options.source_name = "memory:/document.xml";
    unsigned resolved = 0;
    options.resolver = [&](const ResourceRequest& request) -> Result<ResolvedSource> {
        ++resolved;
        if (request.system_id == "r.dtd")
            return ResolvedSource{std::make_unique<StringSource>(
                "<!--external--><?external dtd?><!ELEMENT r (p:x)><!ATTLIST r xmlns:p CDATA #REQUIRED>"
                "<!ELEMENT p:x (#PCDATA)><!ATTLIST p:x a CDATA #REQUIRED><!ENTITY g SYSTEM 'g.ent'>"), "memory:/r.dtd"};
        CHECK(request.system_id == "g.ent" && request.base_uri == "memory:/r.dtd");
        return ResolvedSource{std::make_unique<StringSource>(utf16(u"<?xml encoding='UTF-16'?><p:x a='v'>é</p:x>")), "memory:/g.ent"};
    };
    auto document = parse_document("<!DOCTYPE r SYSTEM 'r.dtd'><r xmlns:p='urn:p'>&g;</r>", options);
    CHECK(resolved == 2);
    const auto xml = output(document);
    CHECK(resolved == 2); // Serialization performs no resolution.
    CHECK(xml.find("<!--external-->") == std::string::npos && xml.find("<?external") == std::string::npos);
    CHECK(xml.find("<p:x a=\"v\">é</p:x>") != std::string::npos);
    const auto reparsed = parse_document(xml, options);
    CHECK(resolved == 3 && signature(document) == signature(reparsed));
    SerializeOptions flat; flat.doctype = false;
    const auto without_dtd = parse_document(output(document, flat));
    CHECK(signature(document, false) == signature(without_dtd, false));
}

TEST_CASE("serializer.skipped_entity_reference_preserved") {
    auto document = parse_document("<!DOCTYPE r [<!ENTITY % p '<!ELEMENT r ANY>'>%p;]><r>a&unknown;b</r>");
    CHECK(output(document).find("<r>a&unknown;b</r>") != std::string::npos);
    roundtrip(document);
}

TEST_CASE("serializer.unresolved_reference_requires_doctype") {
    auto document = parse_document("<!DOCTYPE r [<!ENTITY % p '<!ELEMENT r ANY>'>%p;]><r>&unknown;</r>");
    SerializeOptions options; options.doctype = false;
    StringSink sink;
    const auto result = serialize(document, sink, options);
    CHECK(!result && result.error().code == ErrorCode::invalid_state && sink.calls == 0);
}

TEST_CASE("serializer.comment_carriage_return_rejected_without_output") {
    auto document = parse_document("<!DOCTYPE r [<!ENTITY e '<!--a&#13;b-->'>]><r>&e;</r>");
    CHECK(document.document_element()->first_child()->value() == "a\rb");
    StringSink sink;
    const auto result = serialize(document, sink);
    CHECK(!result && result.error().code == ErrorCode::invalid_state && sink.calls == 0);
}

TEST_CASE("serializer.pi_carriage_return_rejected_without_output") {
    auto document = parse_document("<!DOCTYPE r [<!ENTITY e '<?pi a&#13;b?>'>]><r>&e;</r>");
    CHECK(document.document_element()->first_child()->value() == "a\rb");
    StringSink sink;
    const auto result = serialize(document, sink);
    CHECK(!result && result.error().code == ErrorCode::invalid_state && sink.calls == 0);
}

TEST_CASE("serializer.partial_writes_and_utf8_byte_splits") {
    auto document = parse_document("<r a='&quot;&#9;'>é漢字😀&amp;&lt;</r>");
    const auto expected = output(document);
    for (auto chunk : {1u, 2u, 3u, 7u, 8192u}) {
        StringSink sink(chunk);
        const auto result = serialize(document, sink);
        CHECK(result && sink.value == expected && sink.calls > 0);
        CHECK(sink.largest <= 8192);
    }
    auto reparsed = DomParser(Options{Validation::well_formed}).parse(std::make_unique<StringSource>(expected));
    CHECK(reparsed && signature(*reparsed) == signature(document));
}

TEST_CASE("serializer.invalid_sink_byte_counts") {
    struct BadSink final : ByteSink {
        bool oversized;
        unsigned calls = 0;
        explicit BadSink(bool over) : oversized(over) {}
        Result<std::size_t> write(std::span<const std::byte> bytes) override { ++calls; return oversized ? bytes.size() + 1 : 0; }
    };
    auto document = parse_document("<r/>");
    for (bool oversized : {false, true}) {
        BadSink sink(oversized);
        const auto result = serialize(document, sink);
        CHECK(!result && result.error().code == ErrorCode::io && sink.calls == 1);
    }
}

TEST_CASE("serializer.sink_error_and_cancellation_details") {
    struct FailingSink final : ByteSink {
        ErrorCode code;
        unsigned calls = 0;
        explicit FailingSink(ErrorCode error) : code(error) {}
        Result<std::size_t> write(std::span<const std::byte> bytes) override {
            if (++calls == 1) return bytes.size();
            return std::unexpected(Error{code, "sink failed", {"output.xml", 8192, 2, 3}, {"sink context"}});
        }
    };
    auto document = parse_document("<r>" + std::string(30000, 'x') + "</r>");
    for (auto code : {ErrorCode::io, ErrorCode::cancelled}) {
        FailingSink sink(code);
        const auto result = serialize(document, sink);
        CHECK(!result && result.error().code == code && result.error().message == "sink failed");
        CHECK(!result && result.error().location.source == "output.xml" && result.error().location.byte_offset == 8192);
        CHECK(!result && result.error().entity_context == std::vector<std::string>{"sink context"});
        CHECK(sink.calls == 2);
    }
    roundtrip(document);
}

TEST_CASE("serializer.sink_exceptions") {
    struct ThrowingSink final : ByteSink {
        bool allocation;
        explicit ThrowingSink(bool bad_alloc) : allocation(bad_alloc) {}
        Result<std::size_t> write(std::span<const std::byte>) override {
            if (allocation) throw std::bad_alloc();
            throw std::runtime_error("custom sink failure");
        }
    };
    auto document = parse_document("<r/>");
    ThrowingSink allocation(true);
    const auto result = serialize(document, allocation);
    CHECK(!result && result.error().code == ErrorCode::resource_limit);
    ThrowingSink other(false);
    bool threw = false;
    try { (void)serialize(document, other); }
    catch (const std::runtime_error& error) { threw = std::string_view(error.what()) == "custom sink failure"; }
    CHECK(threw);
}

TEST_CASE("serializer.exact_output_limit") {
    auto document = parse_document("<r a='&amp;&#10;'>" + std::string(10000, 'x') + "é😀&lt;</r>");
    const auto expected = output(document);
    for (const auto limit : {expected.size(), expected.size() - 1, std::size_t{0}}) {
        SerializeOptions options; options.max_output_bytes = limit;
        StringSink sink;
        const auto result = serialize(document, sink, options);
        CHECK(result.has_value() == (limit == expected.size()));
        if (!result) CHECK(result.error().code == ErrorCode::resource_limit);
        CHECK(sink.value.size() <= limit);
        if (result) CHECK(sink.value == expected);
    }
}

TEST_CASE("serializer.moved_from_document") {
    auto original = parse_document("<r/>");
    Document moved(std::move(original));
    StringSink sink;
    const auto result = serialize(original, sink);
    CHECK(!result && result.error().code == ErrorCode::invalid_state && sink.calls == 0);
    roundtrip(moved);
}

TEST_CASE("serializer.large_output_uses_bounded_sink_chunks") {
    struct CountingSink final : ByteSink {
        std::size_t total = 0, largest = 0;
        Result<std::size_t> write(std::span<const std::byte> bytes) override {
            CHECK(!bytes.empty());
            total += bytes.size(); largest = std::max(largest, bytes.size()); return bytes.size();
        }
    };
    const std::string text(1024 * 1024, 'x');
    auto document = parse_document("<r>" + text + "</r>");
    CountingSink sink;
    SerializeOptions options; options.xml_declaration = false;
    const auto before = document.memory_stats();
    const auto result = serialize(document, sink, options);
    CHECK(result && sink.total == text.size() + 7 && sink.largest == 8192);
    CHECK(document.memory_stats().allocations == before.allocations && document.memory_stats().live_bytes == before.live_bytes);
}

TEST_CASE("serializer.deep_tree_iterative_roundtrip") {
    std::string xml;
    for (unsigned i = 0; i < 2048; ++i) xml += "<r>";
    xml += "text";
    for (unsigned i = 0; i < 2048; ++i) xml += "</r>";
    Options options(Validation::well_formed); options.limits.element_depth = 2048;
    auto document = parse_document(xml, options);
    roundtrip(document, options);
}

int main(int argc, char** argv) { return test::run(argc, argv); }
