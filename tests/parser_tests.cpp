#include "test.hpp"
#include <artaxerces/parser.hpp>
#include <algorithm>
#include <cstring>
#include <iostream>
#include <string>
#include <vector>
using namespace artaxerces;
struct StringSource final : ByteSource {
    std::string data; std::size_t cursor = 0, chunk;
    explicit StringSource(std::string s, std::size_t n = 8192) : data(std::move(s)), chunk(n) {}
    Result<std::size_t> read(std::span<std::byte> out) override {
        auto n = std::min({out.size(), chunk, data.size() - cursor}); std::memcpy(out.data(), data.data() + cursor, n); cursor += n; return n;
    }
};
struct Parsed { bool ok; ErrorCode code; std::string trace; MemoryStats stats; };
static void record(std::string& out, const Event& e) {
    if (e.kind == EventKind::text) { out += e.text; return; }
    out += '[' + std::to_string(static_cast<int>(e.kind)) + ':' + std::string(e.name) + ':' + std::string(e.namespace_uri);
    for (const auto& a : e.attributes) out += ' ' + std::string(a.name) + '=' + std::string(a.value) + (a.defaulted ? "*" : "");
    out += ']';
}
static Parsed parse_external(std::string_view document, std::string dtd, bool valid);
static Parsed parse(std::string_view xml, bool valid = false, std::size_t chunk = 8192, bool pull = false) {
    Options options(valid ? Validation::dtd : Validation::well_formed); Parsed p{true, ErrorCode::syntax, {}, {}};
    if (pull) {
        PullReader reader(options, std::make_unique<StringSource>(std::string(xml), chunk));
        for (;;) { auto e = reader.next(); if (!e) { p.ok = false; p.code = e.error().code; break; } if (!*e) break; record(p.trace, **e); } p.stats = reader.memory_stats();
    } else {
        PushParser parser(options, [&](const Event& e) { record(p.trace, e); return true; });
        std::size_t offset = 0;
        do { auto n = std::min(chunk, xml.size() - offset); auto result = parser.feed(xml.substr(offset, n), offset + n == xml.size()); offset += n; if (!result) { p.ok = false; p.code = result.error().code; break; } } while (offset < xml.size()); p.stats = parser.memory_stats();
    }
    return p;
}
struct FailingMemory final : std::pmr::memory_resource {
    std::size_t remaining, live = 0;
    explicit FailingMemory(std::size_t n) : remaining(n) {}
    void* do_allocate(std::size_t n, std::size_t align) override {
        if (!remaining) throw std::bad_alloc();
        --remaining;
        auto* p = std::pmr::new_delete_resource()->allocate(n, align); live += n; return p;
    }
    void do_deallocate(void* p, std::size_t n, std::size_t align) override { live -= n; std::pmr::new_delete_resource()->deallocate(p, n, align); }
    bool do_is_equal(const std::pmr::memory_resource& o) const noexcept override { return this == &o; }
};

static constexpr std::string_view validating_document = "<!DOCTYPE r [<!ELEMENT r (a+,b?)><!ELEMENT a (#PCDATA)><!ELEMENT b EMPTY><!ATTLIST a id ID #IMPLIED ref IDREF #IMPLIED kind (x|y) 'x'><!ENTITY word 'hello'>]><r><a id='one'>&word;</a><a ref='one'/><b/></r>";

static std::string utf16_document() {
    std::string utf16("\xff\xfe", 2); for (unsigned char c : std::string("<?xml version='1.0' encoding='UTF-16'?><r/>")) { utf16 += static_cast<char>(c); utf16 += '\0'; }
    return utf16;
}

static void check_chunk_boundaries(std::string_view xml, bool validating = false) {
    const auto baseline = parse(xml, validating);
    CHECK(baseline.ok);
    for (std::size_t chunk = 1; chunk <= xml.size(); ++chunk) {
        const auto push = parse(xml, validating, chunk);
        CHECK(push.ok && push.trace == baseline.trace);
        const auto pull = parse(xml, validating, chunk, true);
        CHECK(pull.ok && pull.trace == baseline.trace);
    }
}

TEST_CASE("parser.chunk_boundaries.empty_element") {
    check_chunk_boundaries("<r/>");
}

TEST_CASE("parser.chunk_boundaries.mixed_content") {
    check_chunk_boundaries("<?xml version='1.0'?><r a='&lt;&amp;&#9;'><x/>hi<![CDATA[<x>]]><!--ok--><?go now?></r>");
}

TEST_CASE("parser.chunk_boundaries.namespaces") {
    check_chunk_boundaries("<r xmlns='urn:r' xmlns:p='urn:p'><p:x p:a='v' a='w'/></r>");
}

TEST_CASE("parser.chunk_boundaries.references_and_unicode") {
    check_chunk_boundaries("<r>]]&gt; &#x1F600; é\r\nx</r>");
}

TEST_CASE("parser.chunk_boundaries.supplementary_character") {
    check_chunk_boundaries("<r>\xF0\x90\x80\x80</r>");
}

TEST_CASE("parser.chunk_boundaries.dtd_validation") {
    check_chunk_boundaries(validating_document, true);
}

TEST_CASE("parser.rejects.empty_document") {
    CHECK(!parse("").ok);
}

TEST_CASE("parser.rejects.unclosed_element") {
    CHECK(!parse("<r>").ok);
}

TEST_CASE("parser.rejects.multiple_roots") {
    CHECK(!parse("<r/><x/>").ok);
}

TEST_CASE("parser.rejects.duplicate_attribute") {
    CHECK(!parse("<r a='x' a='y'/>").ok);
}

TEST_CASE("parser.rejects.undeclared_entity") {
    CHECK(!parse("<r>&unknown;</r>").ok);
}

TEST_CASE("parser.rejects.literal_cdata_close") {
    CHECK(!parse("<r>]]></r>").ok);
}

TEST_CASE("parser.rejects.double_hyphen_comment") {
    CHECK(!parse("<r><!--x--x--></r>").ok);
}

TEST_CASE("parser.rejects.unbound_prefix") {
    CHECK(!parse("<p:r/>").ok);
}

TEST_CASE("parser.rejects.empty_prefixed_namespace") {
    CHECK(!parse("<r xmlns:p=''/>").ok);
}

TEST_CASE("parser.rejects.duplicate_expanded_attribute") {
    CHECK(!parse("<r xmlns:p='u' xmlns:q='u' p:a='1' q:a='2'/>").ok);
}

TEST_CASE("parser.rejects.misplaced_xml_declaration") {
    CHECK(!parse(" <?xml version='1.0'?><r/>").ok);
}

TEST_CASE("parser.rejects.invalid_character_reference") {
    CHECK(!parse("<r>&#0;</r>").ok);
}

TEST_CASE("parser.rejects.markup_in_attribute") {
    CHECK(!parse("<r a='<x'/>").ok);
}

TEST_CASE("parser.rejects.overlong_utf8") {
    CHECK(!parse("<r>\xC0\xAF</r>").ok);
}

TEST_CASE("parser.rejects.xml_1_1") {
    for (const char* version : {"1.1", "1.2", "1.7", "1.9", "1.00", "1.10", "2.0"}) {
        const auto rejected = parse("<?xml version='" + std::string(version) + "'?><r/>");
        CHECK(!rejected.ok && rejected.code == ErrorCode::syntax);
    }
    CHECK(parse("<?xml version='1.0'?><r/>").ok);
    CHECK(parse("<r/>").ok);
    const std::string_view document = "<!DOCTYPE r SYSTEM 'e.dtd'><r/>";
    CHECK(!parse_external(document, "<?xml version='1.1' encoding='UTF-8'?><!ELEMENT r EMPTY>\n", false).ok);
    CHECK(parse_external(document, "<?xml version='1.0' encoding='UTF-8'?><!ELEMENT r EMPTY>\n", false).ok);
    CHECK(parse_external(document, "<?xml encoding='UTF-8'?><!ELEMENT r EMPTY>\n", false).ok);
}

TEST_CASE("parser.rejects.unterminated_cdata") {
    CHECK(!parse("<r><![CDATA[x]</r>").ok);
}

TEST_CASE("parser.validity.missing_doctype") {
    const auto result = parse("<r/>", true);
    CHECK(!result.ok && result.code == ErrorCode::validity);
}

TEST_CASE("parser.validity.text_in_empty_element") {
    const auto result = parse("<!DOCTYPE r [<!ELEMENT r EMPTY>]><r>x</r>", true);
    CHECK(!result.ok && result.code == ErrorCode::validity);
}

TEST_CASE("parser.validity.missing_required_child") {
    const auto result = parse("<!DOCTYPE r [<!ELEMENT r (a)><!ELEMENT a EMPTY>]><r/>", true);
    CHECK(!result.ok && result.code == ErrorCode::validity);
}

TEST_CASE("parser.validity.unresolved_idref") {
    const auto result = parse("<!DOCTYPE r [<!ELEMENT r EMPTY><!ATTLIST r a IDREF #REQUIRED>]><r a='missing'/>", true);
    CHECK(!result.ok && result.code == ErrorCode::validity);
}

TEST_CASE("parser.validity.nondeterministic_model") {
    const auto result = parse("<!DOCTYPE r [<!ELEMENT r (a|a)><!ELEMENT a EMPTY>]><r><a/></r>", true);
    CHECK(!result.ok && result.code == ErrorCode::validity);
}

TEST_CASE("parser.validity.incorrect_fixed_attribute") {
    const auto result = parse("<!DOCTYPE r [<!ELEMENT r EMPTY><!ATTLIST r x CDATA #FIXED 'x'>]><r x='y'/>", true);
    CHECK(!result.ok && result.code == ErrorCode::validity);
}

TEST_CASE("parser.entity_recursion") {
    const auto content = parse("<!DOCTYPE r [<!ENTITY a '&a;'>]><r>&a;</r>");
    CHECK(!content.ok && content.code == ErrorCode::syntax);
    const auto attribute = parse("<!DOCTYPE r [<!ENTITY a '&a;'>]><r x='&a;'/>");
    CHECK(!attribute.ok && attribute.code == ErrorCode::syntax);
}

TEST_CASE("parser.entity_markup_balancing") {
    CHECK(parse("<!DOCTYPE r [<!ENTITY x '<a/>'>]><r>&x;</r>").ok);
    CHECK(!parse("<!DOCTYPE r [<!ENTITY x '<a>'>]><r>&x;</a></r>").ok);
}

TEST_CASE("parser.element_depth_limit") {
    Options o(Validation::well_formed); o.limits.element_depth = 2;
    PushParser p(o, [](const Event&) { return true; }); auto x = p.feed("<a><b><c/></b></a>", true); CHECK(!x && x.error().code == ErrorCode::resource_limit);
}

TEST_CASE("parser.callback_cancellation") {
    Options o(Validation::well_formed); PushParser p(o, [](const Event&) { return false; }); auto x = p.feed("<r/>", true); CHECK(!x && x.error().code == ErrorCode::cancelled); CHECK(!p.feed("", true));
}

TEST_CASE("parser.external_dtd_resolution") {
    Options o(Validation::dtd); o.resolver = [](const ResourceRequest&) -> Result<ResolvedSource> { return ResolvedSource{std::make_unique<StringSource>("<!ELEMENT r EMPTY>"), "external.dtd"}; };
    PushParser p(o, [](const Event&) { return true; }); CHECK(p.feed("<!DOCTYPE r SYSTEM 'r.dtd'><r/>", true).has_value());
}

TEST_CASE("parser.constructor_allocation_failure") {
    FailingMemory memory(0); bool threw = false;
    try {
        Options o(Validation::well_formed); o.memory = &memory; o.source_name = std::string(100, 's');
        PushParser p(o, [](const Event&) { return true; });
    } catch (const std::bad_alloc&) { threw = true; }
    CHECK(threw && memory.live == 0);
}

TEST_CASE("parser.allocation_failure_sweep") {
    // Sweep allocation failures through the complete validating workload.
    std::size_t failed_allocations = 0;
    for (std::size_t allowance = 0; allowance < 512; ++allowance) {
        FailingMemory memory(allowance); bool succeeded = false;
        try {
            Options o(Validation::dtd); o.memory = &memory;
            PushParser p(o, [](const Event&) { return true; }); auto result = p.feed(validating_document, true);
            succeeded = result.has_value();
            if (!result) { CHECK(result.error().code == ErrorCode::resource_limit); ++failed_allocations; CHECK(!p.feed("", true)); }
        }
        catch (const std::bad_alloc&) { ++failed_allocations; } // Empty containers may allocate during construction (MSVC).
        CHECK(memory.live == 0);
        if (succeeded) break;
    }
    CHECK(failed_allocations > 20 && failed_allocations < 512);
}

TEST_CASE("parser.bounded_streaming_memory") {
    Options o(Validation::well_formed); o.limits.live_bytes = 32768;
    PushParser p(o, [](const Event&) { return true; }); CHECK(p.feed("<r>").has_value());
    for (int i = 0; i < 1024; ++i) CHECK(p.feed("<a/>").has_value());
    auto peak = p.memory_stats().peak_bytes;
    for (int i = 0; i < 30000; ++i) CHECK(p.feed("<a/>").has_value());
    CHECK(p.memory_stats().peak_bytes == peak); CHECK(p.feed("</r>", true).has_value());
}

TEST_CASE("parser.entity_byte_limit") {
    Options o(Validation::well_formed); o.limits.entity_bytes = 3;
    PushParser p(o, [](const Event&) { return true; }); auto x = p.feed("<!DOCTYPE r [<!ENTITY a 'four'>]><r>&a;</r>", true);
    CHECK(!x && x.error().code == ErrorCode::resource_limit);
}

TEST_CASE("parser.error_location") {
    Options o(Validation::well_formed); o.source_name = "location.xml";
    PushParser p(o, [](const Event&) { return true; }); auto x = p.feed("<r>\r\n<x/></bad>", true);
    CHECK(!x && x.error().location.source == "location.xml" && x.error().location.line == 2 && x.error().location.column == 5 && x.error().location.byte_offset == 9);
}

TEST_CASE("parser.finalized_parser_state") {
    Options o(Validation::well_formed); PushParser p(o, [](const Event&) { return true; });
    CHECK(p.feed("", false).has_value()); CHECK(p.feed("<r/>", false).has_value()); CHECK(p.feed("", true).has_value());
    auto x = p.feed("", false); CHECK(!x && x.error().code == ErrorCode::invalid_state);
}

TEST_CASE("parser.missing_external_resolver") {
    Options o(Validation::well_formed);
    PushParser p(o, [](const Event&) { return true; }); auto x = p.feed("<!DOCTYPE r SYSTEM 'missing'><r/>", true);
    CHECK(!x && x.error().code == ErrorCode::resolver);
    o.resolver = [](const ResourceRequest&) -> Result<ResolvedSource> { return ResolvedSource{}; };
    PushParser q(o, [](const Event&) { return true; }); auto y = q.feed("<!DOCTYPE r SYSTEM 'missing'><r/>", true);
    CHECK(!y && y.error().code == ErrorCode::resolver);
}

TEST_CASE("parser.rejects.entity_reference_whitespace") {
    CHECK(!parse("<!DOCTYPE r [<!ENTITY a 'ok'>]><r v='&a ;'/>").ok);
}

TEST_CASE("parser.predefined_entity_redeclaration") {
    CHECK(parse("<!DOCTYPE r [<!ENTITY lt '&#38;#000060;'>]><r>&lt;</r>").ok);
}

TEST_CASE("parser.empty_public_notation") {
    CHECK(parse("<!DOCTYPE r [<!NOTATION n PUBLIC ''>]><r/>").ok);
}

TEST_CASE("parser.namespace_scope_restoration") {
    CHECK(parse("<r xmlns:p='old'><a xmlns:p='new'><p:b/></a><p:b/></r>").ok);
}

TEST_CASE("parser.external_dtd_error_location") {
    Options o(Validation::well_formed); o.resolver = [](const ResourceRequest&) -> Result<ResolvedSource> {
        return ResolvedSource{std::make_unique<StringSource>("\r\n<!ELEMENT r EMPTY>\r\n<!BOGUS x>", 1), "external.dtd"};
    };
    PushParser p(o, [](const Event&) { return true; }); auto x = p.feed("<!DOCTYPE r SYSTEM 'external.dtd'><r/>", true);
    CHECK(!x && x.error().location.source == "external.dtd" && x.error().location.line == 3 && x.error().location.byte_offset == 32);
}

TEST_CASE("parser.rejects.malformed_comment_delimiter") {
    CHECK(!parse("<r><!---></r>").ok);
}

TEST_CASE("parser.validity.xml_space_declaration") {
    CHECK(!parse("<!DOCTYPE r [<!ELEMENT r EMPTY><!ATTLIST r xml:space CDATA #IMPLIED>]><r/>", true).ok);
}

TEST_CASE("parser.entity_depth_limit") {
    Options o(Validation::well_formed); o.limits.entity_depth = 1;
    PushParser p(o, [](const Event&) { return true; });
    auto result = p.feed("<!DOCTYPE r [<!ENTITY a \"<a x='&b;'/>\"><!ENTITY b 'value'>]><r>&a;</r>", true);
    CHECK(!result && result.error().code == ErrorCode::resource_limit);
}

TEST_CASE("parser.empty_byte_feed") {
    Options o(Validation::well_formed); PushParser p(o, [](const Event&) { return true; });
    CHECK(p.feed(std::span<const std::byte>{}, false).has_value()); CHECK(p.feed("<r/>", true).has_value());
}

TEST_CASE("parser.external_utf16_error_location") {
    std::string ascii = "<?xml encoding='UTF-16'?>\r\n<a></wrong>";
    std::string bytes("\xff\xfe", 2); for (char c : ascii) { bytes += c; bytes += '\0'; }
    Options o(Validation::well_formed);
    o.resolver = [bytes](const ResourceRequest&) -> Result<ResolvedSource> { return ResolvedSource{std::make_unique<StringSource>(bytes, 1), "entity.ent"}; };
    PushParser p(o, [](const Event&) { return true; }); auto result = p.feed("<!DOCTYPE r [<!ENTITY e SYSTEM 'e.ent'>]><r>&e;</r>", true);
    CHECK(!result && result.error().location.source == "entity.ent" && result.error().location.line == 2 && result.error().location.column == 4 && result.error().location.byte_offset == 2 + 2 * ascii.find("</wrong>"));
}

TEST_CASE("parser.utf16_eof_error_order") {
    // EOF timing can expose truncated UTF-16 before or after a DTD violation.
    std::string ascii = "<!DOCTYPE r [<!ELEMENT r (a*)><!ELEMENT a EMPTY>]><r>x";
    std::string malformed("\xff\xfe", 2); for (char c : ascii) { malformed += c; malformed += '\0'; } malformed += '\0';
    CHECK(!parse(malformed, true, 8).ok); CHECK(!parse(malformed, true, 8, true).ok);
}

TEST_CASE("parser.large_text_chunk_boundaries") {
    std::string body(9000, 'x');
    std::string xml = "<r>" + body + "]]&#62;é\r\n<x/>" + body + "</r>";
    const auto expected = parse(xml);
    CHECK(expected.ok);
    for (std::size_t chunk : {1u, 2u, 7u, 8191u, 8192u, 8193u}) {
        const auto push = parse(xml, false, chunk); const auto pull = parse(xml, false, chunk, true);
        CHECK(push.ok && pull.ok && push.trace == expected.trace && pull.trace == expected.trace);
        CHECK(!parse("<r>" + body + "]]></r>", false, chunk).ok);
        CHECK(!parse("<r>" + body + std::string(1, '\1') + "</r>", false, chunk).ok);
    }
    Options o(Validation::well_formed); o.source_name = "ascii.xml";
    PushParser p(o, [](const Event&) { return true; }); auto result = p.feed("<r>" + body + "\r\n<x/></bad>", true);
    CHECK(!result && result.error().location.byte_offset == 9009 && result.error().location.line == 2 && result.error().location.column == 5);
}

TEST_CASE("parser.skipped_entity_chunk_boundaries") {
    const std::string text(1000, 'x');
    const std::string xml = "<!DOCTYPE r [<!ENTITY % p '<!ELEMENT r ANY>'>%p;]><r>" + text + "&unknown;" + text + "</r>";
    const auto whole = parse(xml);
    const auto fragmented = parse(xml, false, 17);
    const auto reader = parse(xml, false, 31, true);
    CHECK(whole.ok && fragmented.ok && reader.ok && whole.trace == fragmented.trace && whole.trace == reader.trace);
}

TEST_CASE("parser.attribute_duplicate_boundaries") {
    // Duplicate detection must cross the inline/hash boundary, including DTD
    // defaults and different prefixes that resolve to the same expanded name.
    for (unsigned count : {0u, 1u, 5u, 6u, 7u, 8u, 9u, 16u, 64u}) {
        std::string declarations = "<!DOCTYPE r [<!ELEMENT r EMPTY><!ATTLIST r xmlns:p CDATA #IMPLIED xmlns:q CDATA #IMPLIED p:alias CDATA #IMPLIED q:alias CDATA 'default'";
        std::string attrs;
        for (unsigned i = 0; i < count; ++i) {
            auto name = "a" + std::to_string(i);
            declarations += ' ' + name + " CDATA #FIXED 'value'";
            attrs += ' ' + name + "='value'";
        }
        declarations += ">]>";
        const std::string prefix = declarations + "<r xmlns:p='urn:p' xmlns:q='urn:q'" + attrs;
        const auto expected = parse(prefix + "/>", true);
        CHECK(expected.ok && expected.trace.find("q:alias=default*") != std::string::npos);
        for (bool validating : {false, true}) for (bool pull : {false, true}) for (std::size_t chunk : {1u, 17u, 8192u}) {
            const auto good = parse(prefix + "/>", validating, chunk, pull);
            CHECK(good.ok && good.trace == expected.trace);
            const auto duplicate = parse(prefix + " xmlns:p='other'/>", validating, chunk, pull);
            CHECK(!duplicate.ok && duplicate.code == ErrorCode::syntax);
            if (count) {
                const auto duplicate_last = parse(prefix + " a" + std::to_string(count - 1) + "='value'/>", validating, chunk, pull);
                CHECK(!duplicate_last.ok && duplicate_last.code == ErrorCode::syntax);
            }
            const auto collision = parse(declarations + "<r xmlns:p='same' xmlns:q='same'" + attrs + " p:alias='explicit'/>", validating, chunk, pull);
            CHECK(!collision.ok && collision.code == ErrorCode::namespace_error);
        }
    }
}

TEST_CASE("parser.event_metadata_reset") {
    // Every event must start with clean metadata after declarations, tags,
    // empty CDATA, comments and PIs, despite reusing the event object.
    Options o(Validation::well_formed);
    PushParser p(o, [](const Event& e) {
        if (e.kind != EventKind::declaration) {
            CHECK(e.declaration_kind == DeclarationKind::none && e.owner_name.empty() && e.enumeration.empty());
            CHECK(!e.parameter && !e.external && !e.has_public_id && !e.has_system_id);
        }
        if (e.kind != EventKind::start_element) CHECK(e.attributes.empty());
        if (e.kind != EventKind::declaration && e.kind != EventKind::comment && e.kind != EventKind::processing_instruction) CHECK(!e.in_dtd);
        if (e.kind == EventKind::comment || e.kind == EventKind::text) CHECK(e.name.empty() && e.local_name.empty() && e.namespace_uri.empty());
        if (e.kind == EventKind::processing_instruction) CHECK(e.local_name.empty() && e.namespace_uri.empty());
        return true;
    });
    CHECK(p.feed("<!DOCTYPE r [<!ELEMENT r ANY><!ENTITY e 'v'>]><r a='v'><![CDATA[]]><!--c--><?pi data?>text<a/><![CDATA[x]]></r>", true).has_value());
}

TEST_CASE("parser.attribute_allocation_failure_sweep") {
    std::string xml = "<r";
    for (unsigned i = 0; i < 20; ++i) xml += " a" + std::to_string(i) + "='v'";
    xml += "/>";
    bool succeeded = false;
    for (std::size_t allowance = 0; allowance < 256 && !succeeded; ++allowance) {
        FailingMemory memory(allowance);
        try {
            Options o(Validation::well_formed); o.memory = &memory;
            PushParser p(o, [](const Event&) { return true; }); auto result = p.feed(xml, true);
            succeeded = result.has_value();
            if (!result) CHECK(result.error().code == ErrorCode::resource_limit);
        } catch (const std::bad_alloc&) {}
        CHECK(memory.live == 0);
    }
    CHECK(succeeded);
}

TEST_CASE("parser.grammar_memory_budget") {
    // Cross a catalog capacity boundary without retaining or overlapping
    // spare declaration records. Use relative bounds across library layouts.
    std::string xml = "<!DOCTYPE r [<!ELEMENT r ANY>";
    for (unsigned i = 0; i < 4096; ++i) xml += "<!ELEMENT n" + std::to_string(i) + " EMPTY>";
    xml += "]><r/>";
    const auto catalog = parse(xml, true);
    CHECK(catalog.ok);
    CHECK(catalog.stats.peak_bytes <= catalog.stats.live_bytes + catalog.stats.live_bytes / 8 + 8192);
    const auto pull = parse(xml, true, 17, true);
    CHECK(pull.ok && pull.trace == catalog.trace);
    for (auto limit : {catalog.stats.peak_bytes, catalog.stats.peak_bytes - 1}) {
        Options o(Validation::dtd); o.limits.live_bytes = limit;
        PushParser p(o, [](const Event&) { return true; });
        Result<void> result;
        for (std::size_t offset = 0; offset < xml.size() && result; offset += 8192) {
            auto count = std::min<std::size_t>(8192, xml.size() - offset);
            result = p.feed(std::string_view(xml).substr(offset, count), offset + count == xml.size());
        }
        CHECK(result.has_value() == (limit == catalog.stats.peak_bytes));
        if (!result) CHECK(result.error().code == ErrorCode::resource_limit);
    }
}

TEST_CASE("parser.utf16_encoding_detection") {
    const auto utf16 = utf16_document();
    CHECK(parse(utf16, false, 1).ok);
    CHECK(!parse(std::string_view(utf16).substr(2), false, 1).ok);
}

static std::string grammar_fixture() {
    std::string xml = "<!DOCTYPE r [<!ELEMENT r ANY><!ELEMENT leaf EMPTY>";
    std::string body;
    for (unsigned i = 0; i < 4; ++i) {
        auto name = std::string(64, 'n') + std::to_string(i);
        xml += "<!ATTLIST " + name + " kind (x|y) 'x'><!ELEMENT " + name + " (leaf?)>";
        body += '<' + name + "><leaf/></" + name + '>';
    }
    xml += "]><r>" + body + "</r>";
    return xml;
}

TEST_CASE("parser.grammar_declaration_summaries") {
    const auto xml = grammar_fixture();
    CHECK(parse(xml, true).ok);
    std::size_t element_summaries = 0, attribute_summaries = 0;
    Options summary_options(Validation::dtd);
    PushParser summaries(summary_options, [&](const Event& e) {
        if (e.declaration_kind == DeclarationKind::element) {
            ++element_summaries;
            CHECK(e.declared_type == (e.name == "r" ? "ANY" : e.name == "leaf" ? "EMPTY" : "children"));
        } else if (e.declaration_kind == DeclarationKind::attribute) {
            ++attribute_summaries;
            CHECK(e.owner_name.starts_with(std::string(64, 'n')) && e.name == "kind" && e.declared_type == "ENUMERATION");
            CHECK(e.text == "x" && e.attribute_default == AttributeDefault::value);
            CHECK(e.enumeration.size() == 2 && e.enumeration[0] == "x" && e.enumeration[1] == "y");
        }
        return true;
    });
    CHECK(summaries.feed(xml, true).has_value());
    CHECK(element_summaries == 6 && attribute_summaries == 4);
}

TEST_CASE("parser.grammar_allocation_failure_sweep") {
    const auto xml = grammar_fixture();
    bool succeeded = false;
    for (std::size_t allowance = 0; allowance < 512 && !succeeded; ++allowance) {
        FailingMemory memory(allowance);
        try {
            Options o(Validation::dtd); o.memory = &memory;
            PushParser p(o, [](const Event&) { return true; }); auto result = p.feed(xml, true);
            succeeded = result.has_value();
            if (!result) CHECK(result.error().code == ErrorCode::resource_limit);
        } catch (const std::bad_alloc&) {}
        CHECK(memory.live == 0);
    }
    CHECK(succeeded);
}

TEST_CASE("parser.pull_reader.lazy_reads_and_eof") {
    struct ObservedSource final : ByteSource {
        StringSource source{"<r/>"};
        std::size_t& reads;
        bool& destroyed;
        ObservedSource(std::size_t& count, bool& dead) : reads(count), destroyed(dead) {}
        ~ObservedSource() override { destroyed = true; }
        Result<std::size_t> read(std::span<std::byte> out) override { ++reads; return source.read(out); }
    };
    std::size_t reads = 0;
    bool destroyed = false;
    {
        PullReader reader(Options{Validation::well_formed}, std::make_unique<ObservedSource>(reads, destroyed));
        CHECK(reads == 0 && !destroyed);
        auto event = reader.next();
        CHECK(event && *event && (*event)->kind == EventKind::start_document && reads == 0);
        for (auto kind : {EventKind::start_element, EventKind::end_element, EventKind::end_document}) {
            event = reader.next();
            CHECK(event && *event && (*event)->kind == kind);
        }
        const auto reads_at_end = reads;
        CHECK(reads_at_end > 0);
        for (unsigned i = 0; i < 3; ++i) { event = reader.next(); CHECK(event && !*event && reads == reads_at_end); }
        CHECK(!destroyed);
    }
    CHECK(destroyed);
}

TEST_CASE("parser.pull_reader.source_error_is_sticky") {
    struct ErrorSource final : ByteSource {
        std::size_t& reads;
        explicit ErrorSource(std::size_t& count) : reads(count) {}
        Result<std::size_t> read(std::span<std::byte>) override {
            ++reads;
            return std::unexpected(Error{ErrorCode::io, "read failed", {"source.xml", 42, 3, 4}, {"external"}});
        }
    };
    std::size_t reads = 0;
    PullReader reader(Options{Validation::well_formed}, std::make_unique<ErrorSource>(reads));
    auto event = reader.next();
    CHECK(event && *event && (*event)->kind == EventKind::start_document);
    for (unsigned i = 0; i < 3; ++i) {
        event = reader.next();
        CHECK(!event && event.error().code == ErrorCode::io && event.error().message == "read failed");
        CHECK(!event && event.error().location.source == "source.xml" && event.error().location.byte_offset == 42);
        CHECK(!event && event.error().entity_context == std::vector<std::string>{"external"});
        CHECK(reads == 1);
    }
}

TEST_CASE("parser.pull_reader.missing_source") {
    PullReader reader(Options{Validation::well_formed}, nullptr);
    const auto event = reader.next();
    CHECK(!event && event.error().code == ErrorCode::invalid_state);
}

TEST_CASE("parser.pull_reader.bounded_text_memory") {
    const std::string text(1024 * 1024, 'x');
    Options options(Validation::well_formed);
    options.limits.live_bytes = 64 * 1024;
    PullReader reader(options, std::make_unique<StringSource>("<r>" + text + "</r>"));
    std::size_t total = 0, chunks = 0;
    for (;;) {
        auto event = reader.next();
        CHECK(event.has_value()); if (!event || !*event) break;
        if ((*event)->kind == EventKind::text) {
            ++chunks;
            CHECK(!(*event)->text.empty() && (*event)->text.size() <= 8192);
            CHECK(std::all_of((*event)->text.begin(), (*event)->text.end(), [](char c) { return c == 'x'; }));
            total += (*event)->text.size();
        }
    }
    CHECK(total == text.size() && chunks > 1);
    CHECK(reader.memory_stats().peak_bytes <= options.limits.live_bytes);
}

TEST_CASE("parser.pull_reader.move_preserves_progress") {
    PullReader original(Options{Validation::well_formed}, std::make_unique<StringSource>("<r>text</r>", 1));
    const auto first = original.next();
    CHECK(first && *first && (*first)->kind == EventKind::start_document);
    const auto root = original.next();
    CHECK(root && *root && (*root)->kind == EventKind::start_element && (*root)->name == "r");
    PullReader moved(std::move(original));
    PullReader assigned(Options{Validation::well_formed}, std::make_unique<StringSource>("<other/>"));
    assigned = std::move(moved);
    std::string text;
    bool ended = false;
    for (;;) {
        auto event = assigned.next();
        CHECK(event.has_value()); if (!event || !*event) break;
        if ((*event)->kind == EventKind::text) text += (*event)->text;
        if ((*event)->kind == EventKind::end_document) ended = true;
    }
    CHECK(ended && text == "text");
}

static Parsed parse_external(std::string_view document, std::string dtd, bool valid) {
    Options options(valid ? Validation::dtd : Validation::well_formed);
    options.resolver = [dtd = std::move(dtd)](const ResourceRequest&) -> Result<ResolvedSource> {
        return ResolvedSource{std::make_unique<StringSource>(dtd), "memory:/e.dtd"};
    };
    Parsed parsed{true, ErrorCode::syntax, {}, {}};
    PushParser parser(options, [&](const Event& event) { record(parsed.trace, event); return true; });
    auto result = parser.feed(document, true);
    if (!result) { parsed.ok = false; parsed.code = result.error().code; }
    return parsed;
}

TEST_CASE("parser.conditional_sections") {
    const std::string_view document = "<!DOCTYPE r SYSTEM 'e.dtd'><r/>";
    for (bool valid : {false, true}) {
        const auto included = parse_external(document, "<![INCLUDE[<!ELEMENT r EMPTY>]]>\n", valid);
        CHECK(included.ok);
        const auto ignored = parse_external("<!DOCTYPE r SYSTEM 'e.dtd'><r><a/></r>",
            "<![IGNORE[<!ELEMENT r EMPTY>]]>\n<!ELEMENT r ANY><!ELEMENT a EMPTY>\n", valid);
        CHECK(ignored.ok);
        const auto nested = parse_external("<!DOCTYPE r SYSTEM 'e.dtd'><r><a/></r>",
            "<![IGNORE[<![INCLUDE[<!ELEMENT r EMPTY>]]>]]>\n<!ELEMENT r ANY><!ELEMENT a EMPTY>\n", valid);
        CHECK(nested.ok);
        const auto in_pe = parse_external(document, "<!ENTITY % pe \"<![INCLUDE[<!ELEMENT r EMPTY>]]>\">\n%pe;\n", valid);
        CHECK(in_pe.ok);
        const auto nested_pe = parse_external("<!DOCTYPE r SYSTEM 'e.dtd'><r><a/></r>",
            "<!ENTITY % inner \"<!ELEMENT a EMPTY>\">\n<!ENTITY % outer \"<![INCLUDE[%inner;<!ELEMENT r ANY>]]>\">\n%outer;\n", valid);
        CHECK(nested_pe.ok);
        const auto ignore_split = parse_external(document, "<!ENTITY % start \"<![IGNORE[\">\n%start;\nnot a declaration\n]]>\n<!ELEMENT r EMPTY>\n", valid);
        CHECK(!ignore_split.ok && ignore_split.code == ErrorCode::syntax);
        const auto include_split = parse_external("<!DOCTYPE r SYSTEM 'e.dtd'><r>&e;</r>", "<!ENTITY % start \"<![INCLUDE[\">\n%start;\n<!ENTITY e \"pwned\">\n]]>\n", valid);
        CHECK(!include_split.ok && include_split.code == ErrorCode::syntax && include_split.trace.find("pwned") == std::string::npos);
        const auto truncated = parse_external(document, "<![INCLUDE", valid);
        CHECK(!truncated.ok && truncated.code == ErrorCode::syntax);
        const auto truncated_ignore = parse_external(document, "<!ELEMENT doc (#PCDATA)>\r\n<![ IGNORE \r\n", valid);
        CHECK(!truncated_ignore.ok && truncated_ignore.code == ErrorCode::syntax);
    }
    CHECK(!parse("<!DOCTYPE r [<![INCLUDE[<!ELEMENT r ANY>]]> ]><r/>").ok);
    // The '[' delimiter alone may come from a parameter entity. That is a validity
    // constraint, so a non-validating parse still accepts the section.
    const auto keyword_split = "<!ENTITY % e \"INCLUDE[\">\n<!ELEMENT r EMPTY>\n<![ %e; ]]>\n";
    CHECK(parse_external(document, keyword_split, false).ok);
    const auto keyword_split_dtd = parse_external(document, keyword_split, true);
    CHECK(!keyword_split_dtd.ok && keyword_split_dtd.code == ErrorCode::validity);
}

TEST_CASE("parser.parameter_entity_group_nesting") {
    const auto element_split = "<!ENTITY % open \"(\">\n<!ENTITY % close \")\">\n<!ELEMENT r %open;a%close;>\n<!ELEMENT a EMPTY>\n";
    CHECK(parse_external("<!DOCTYPE r SYSTEM 'e.dtd'><r><a/></r>", element_split, false).ok);
    const auto element_dtd = parse_external("<!DOCTYPE r SYSTEM 'e.dtd'><r><a/></r>", element_split, true);
    CHECK(!element_dtd.ok && element_dtd.code == ErrorCode::validity);
    const auto attribute_split = "<!ELEMENT r EMPTY>\n<!ENTITY % open \"(\">\n<!ENTITY % close \")\">\n<!ATTLIST r a %open; yes | no %close; \"yes\">\n";
    CHECK(parse_external("<!DOCTYPE r SYSTEM 'e.dtd'><r a='yes'/>", attribute_split, false).ok);
    const auto attribute_dtd = parse_external("<!DOCTYPE r SYSTEM 'e.dtd'><r a='yes'/>", attribute_split, true);
    CHECK(!attribute_dtd.ok && attribute_dtd.code == ErrorCode::validity);
    const auto notation_split = "<!NOTATION n SYSTEM 'n'>\n<!ELEMENT r EMPTY>\n<!ENTITY % open \"(\">\n<!ENTITY % close \")\">\n<!ATTLIST r a NOTATION %open; n %close; #IMPLIED>\n";
    const auto notation_dtd = parse_external("<!DOCTYPE r SYSTEM 'e.dtd'><r a='n'/>", notation_split, true);
    CHECK(!notation_dtd.ok && notation_dtd.code == ErrorCode::validity);
    const auto whole_group = "<!ELEMENT r EMPTY>\n<!ENTITY % names \"(yes|no)\">\n<!ATTLIST r a %names; \"yes\">\n";
    CHECK(parse_external("<!DOCTYPE r SYSTEM 'e.dtd'><r a='no'/>", whole_group, true).ok);
}

int main(int argc, char** argv) { return test::run(argc, argv); }
