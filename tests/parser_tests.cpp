#include <artaxerces/parser.hpp>
#include <algorithm>
#include <cstring>
#include <iostream>
#include <string>
#include <vector>
using namespace artaxerces;
static int failures = 0;
#define CHECK(x) do { if (!(x)) { std::cerr << __LINE__ << ": " #x "\n"; ++failures; } } while (false)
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
int main() {
    std::vector<std::string> good = {
        "<r/>", "<?xml version='1.0'?><r a='&lt;&amp;&#9;'><x/>hi<![CDATA[<x>]]><!--ok--><?go now?></r>",
        "<r xmlns='urn:r' xmlns:p='urn:p'><p:x p:a='v' a='w'/></r>",
        "<r>]]&gt; &#x1F600; é\r\nx</r>", "<r>\xF0\x90\x80\x80</r>"
    };
    std::string dtd = "<!DOCTYPE r [<!ELEMENT r (a+,b?)><!ELEMENT a (#PCDATA)><!ELEMENT b EMPTY><!ATTLIST a id ID #IMPLIED ref IDREF #IMPLIED kind (x|y) 'x'><!ENTITY word 'hello'>]><r><a id='one'>&word;</a><a ref='one'/><b/></r>";
    for (const auto& xml : good) {
        auto baseline = parse(xml); CHECK(baseline.ok);
        for (std::size_t n = 1; n <= xml.size(); ++n) { auto p = parse(xml, false, n); CHECK(p.ok && p.trace == baseline.trace); auto q = parse(xml, false, n, true); CHECK(q.ok && q.trace == baseline.trace); }
    }
    auto baseline = parse(dtd, true); CHECK(baseline.ok);
    for (std::size_t n = 1; n <= dtd.size(); ++n) { auto p = parse(dtd, true, n); CHECK(p.ok && p.trace == baseline.trace); auto q = parse(dtd, true, n, true); CHECK(q.ok && q.trace == baseline.trace); }
    for (auto bad : {"", "<r>", "<r/><x/>", "<r a='x' a='y'/>", "<r>&unknown;</r>", "<r>]]></r>", "<r><!--x--x--></r>", "<p:r/>", "<r xmlns:p=''/>", "<r xmlns:p='u' xmlns:q='u' p:a='1' q:a='2'/>", " <?xml version='1.0'?><r/>", "<r>&#0;</r>", "<r a='<x'/>", "<r>\xC0\xAF</r>", "<?xml version='1.1'?><r/>", "<r><![CDATA[x]</r>"}) CHECK(!parse(bad).ok);
    for (auto bad : {"<r/>", "<!DOCTYPE r [<!ELEMENT r EMPTY>]><r>x</r>", "<!DOCTYPE r [<!ELEMENT r (a)><!ELEMENT a EMPTY>]><r/>", "<!DOCTYPE r [<!ELEMENT r EMPTY><!ATTLIST r a IDREF #REQUIRED>]><r a='missing'/>", "<!DOCTYPE r [<!ELEMENT r (a|a)><!ELEMENT a EMPTY>]><r><a/></r>", "<!DOCTYPE r [<!ELEMENT r EMPTY><!ATTLIST r x CDATA #FIXED 'x'>]><r x='y'/>"}) { auto p = parse(bad, true); CHECK(!p.ok && p.code == ErrorCode::validity); }
    CHECK(parse("<!DOCTYPE r [<!ENTITY a '&a;'>]><r>&a;</r>").code == ErrorCode::syntax);
    CHECK(parse("<!DOCTYPE r [<!ENTITY a '&a;'>]><r x='&a;'/>").code == ErrorCode::syntax);
    CHECK(parse("<!DOCTYPE r [<!ENTITY x '<a/>'>]><r>&x;</r>").ok);
    CHECK(!parse("<!DOCTYPE r [<!ENTITY x '<a>'>]><r>&x;</a></r>").ok);
    std::string utf16("\xff\xfe", 2); for (unsigned char c : std::string("<?xml version='1.0' encoding='UTF-16'?><r/>")) { utf16 += static_cast<char>(c); utf16 += '\0'; }
    CHECK(parse(utf16, false, 1).ok);
    {
        Options o(Validation::well_formed); o.limits.element_depth = 2;
        PushParser p(o, [](const Event&) { return true; }); auto x = p.feed("<a><b><c/></b></a>", true); CHECK(!x && x.error().code == ErrorCode::resource_limit);
    }
    {
        Options o(Validation::well_formed); PushParser p(o, [](const Event&) { return false; }); auto x = p.feed("<r/>", true); CHECK(!x && x.error().code == ErrorCode::cancelled); CHECK(!p.feed("", true));
    }
    {
        Options o(Validation::dtd); o.resolver = [](const ResourceRequest&) -> Result<ResolvedSource> { return ResolvedSource{std::make_unique<StringSource>("<!ELEMENT r EMPTY>"), "external.dtd"}; };
        PushParser p(o, [](const Event&) { return true; }); CHECK(p.feed("<!DOCTYPE r SYSTEM 'r.dtd'><r/>", true).has_value());
    }
    {
        FailingMemory memory(0); bool threw = false;
        try {
            Options o(Validation::well_formed); o.memory = &memory; o.source_name = std::string(100, 's');
            PushParser p(o, [](const Event&) { return true; });
        } catch (const std::bad_alloc&) { threw = true; }
        CHECK(threw && memory.live == 0);
    }
    // Sweep allocation failures through the complete validating workload.
    std::size_t failed_allocations = 0;
    for (std::size_t allowance = 0; allowance < 512; ++allowance) {
        FailingMemory memory(allowance); bool succeeded = false;
        try {
            Options o(Validation::dtd); o.memory = &memory;
            PushParser p(o, [](const Event&) { return true; }); auto result = p.feed(dtd, true);
            succeeded = result.has_value();
            if (!result) { CHECK(result.error().code == ErrorCode::resource_limit); ++failed_allocations; CHECK(!p.feed("", true)); }
        }
        catch (const std::bad_alloc&) { ++failed_allocations; } // Empty containers may allocate during construction (MSVC).
        CHECK(memory.live == 0);
        if (succeeded) break;
    }
    CHECK(failed_allocations > 20 && failed_allocations < 512);
    {
        Options o(Validation::well_formed); o.limits.live_bytes = 32768;
        PushParser p(o, [](const Event&) { return true; }); CHECK(p.feed("<r>").has_value());
        for (int i = 0; i < 1024; ++i) CHECK(p.feed("<a/>").has_value());
        auto peak = p.memory_stats().peak_bytes;
        for (int i = 0; i < 30000; ++i) CHECK(p.feed("<a/>").has_value());
        CHECK(p.memory_stats().peak_bytes == peak); CHECK(p.feed("</r>", true).has_value());
    }
    {
        Options o(Validation::well_formed); o.limits.entity_bytes = 3;
        PushParser p(o, [](const Event&) { return true; }); auto x = p.feed("<!DOCTYPE r [<!ENTITY a 'four'>]><r>&a;</r>", true);
        CHECK(!x && x.error().code == ErrorCode::resource_limit);
    }
    {
        Options o(Validation::well_formed); o.source_name = "location.xml";
        PushParser p(o, [](const Event&) { return true; }); auto x = p.feed("<r>\r\n<x/></bad>", true);
        CHECK(!x && x.error().location.source == "location.xml" && x.error().location.line == 2 && x.error().location.column == 5 && x.error().location.byte_offset == 9);
    }
    {
        Options o(Validation::well_formed); PushParser p(o, [](const Event&) { return true; });
        CHECK(p.feed("", false).has_value()); CHECK(p.feed("<r/>", false).has_value()); CHECK(p.feed("", true).has_value());
        auto x = p.feed("", false); CHECK(!x && x.error().code == ErrorCode::invalid_state);
    }
    {
        Options o(Validation::well_formed);
        PushParser p(o, [](const Event&) { return true; }); auto x = p.feed("<!DOCTYPE r SYSTEM 'missing'><r/>", true);
        CHECK(!x && x.error().code == ErrorCode::resolver);
        o.resolver = [](const ResourceRequest&) -> Result<ResolvedSource> { return ResolvedSource{}; };
        PushParser q(o, [](const Event&) { return true; }); auto y = q.feed("<!DOCTYPE r SYSTEM 'missing'><r/>", true);
        CHECK(!y && y.error().code == ErrorCode::resolver);
    }
    CHECK(!parse("<!DOCTYPE r [<!ENTITY a 'ok'>]><r v='&a ;'/>").ok);
    CHECK(parse("<!DOCTYPE r [<!ENTITY lt '&#38;#000060;'>]><r>&lt;</r>").ok);
    CHECK(parse("<!DOCTYPE r [<!NOTATION n PUBLIC ''>]><r/>").ok);
    CHECK(!parse(std::string_view(utf16).substr(2), false, 1).ok);
    CHECK(parse("<r xmlns:p='old'><a xmlns:p='new'><p:b/></a><p:b/></r>").ok);
    {
        Options o(Validation::well_formed); o.resolver = [](const ResourceRequest&) -> Result<ResolvedSource> {
            return ResolvedSource{std::make_unique<StringSource>("\r\n<!ELEMENT r EMPTY>\r\n<!BOGUS x>", 1), "external.dtd"};
        };
        PushParser p(o, [](const Event&) { return true; }); auto x = p.feed("<!DOCTYPE r SYSTEM 'external.dtd'><r/>", true);
        CHECK(!x && x.error().location.source == "external.dtd" && x.error().location.line == 3 && x.error().location.byte_offset == 32);
    }
    CHECK(!parse("<r><!---></r>").ok);
    CHECK(!parse("<!DOCTYPE r [<!ELEMENT r EMPTY><!ATTLIST r xml:space CDATA #IMPLIED>]><r/>", true).ok);
    {
        Options o(Validation::well_formed); o.limits.entity_depth = 1;
        PushParser p(o, [](const Event&) { return true; });
        auto result = p.feed("<!DOCTYPE r [<!ENTITY a \"<a x='&b;'/>\"><!ENTITY b 'value'>]><r>&a;</r>", true);
        CHECK(!result && result.error().code == ErrorCode::resource_limit);
    }
    {
        Options o(Validation::well_formed); PushParser p(o, [](const Event&) { return true; });
        CHECK(p.feed(std::span<const std::byte>{}, false).has_value()); CHECK(p.feed("<r/>", true).has_value());
    }
    {
        std::string ascii = "<?xml encoding='UTF-16'?>\r\n<a></wrong>";
        std::string bytes("\xff\xfe", 2); for (char c : ascii) { bytes += c; bytes += '\0'; }
        Options o(Validation::well_formed);
        o.resolver = [bytes](const ResourceRequest&) -> Result<ResolvedSource> { return ResolvedSource{std::make_unique<StringSource>(bytes, 1), "entity.ent"}; };
        PushParser p(o, [](const Event&) { return true; }); auto result = p.feed("<!DOCTYPE r [<!ENTITY e SYSTEM 'e.ent'>]><r>&e;</r>", true);
        CHECK(!result && result.error().location.source == "entity.ent" && result.error().location.line == 2 && result.error().location.column == 4 && result.error().location.byte_offset == 2 + 2 * ascii.find("</wrong>"));
    }
    {
        // EOF timing can expose truncated UTF-16 before or after a DTD violation.
        std::string ascii = "<!DOCTYPE r [<!ELEMENT r (a*)><!ELEMENT a EMPTY>]><r>x";
        std::string malformed("\xff\xfe", 2); for (char c : ascii) { malformed += c; malformed += '\0'; } malformed += '\0';
        CHECK(!parse(malformed, true, 8).ok); CHECK(!parse(malformed, true, 8, true).ok);
    }
    {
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
    {
        const std::string text(1000, 'x');
        const std::string xml = "<!DOCTYPE r [<!ENTITY % p '<!ELEMENT r ANY>'>%p;]><r>" + text + "&unknown;" + text + "</r>";
        const auto whole = parse(xml);
        const auto fragmented = parse(xml, false, 17);
        const auto reader = parse(xml, false, 31, true);
        CHECK(whole.ok && fragmented.ok && reader.ok && whole.trace == fragmented.trace && whole.trace == reader.trace);
    }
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
    {
        // Every event must start with clean metadata after declarations, tags,
        // empty CDATA, comments and PIs, despite reusing the event object.
        Options o(Validation::well_formed);
        PushParser p(o, [](const Event& e) {
            if (e.kind != EventKind::declaration) {
                CHECK(e.declaration_kind == DeclarationKind::none && e.owner_name.empty() && e.enumeration.empty());
                CHECK(!e.parameter && !e.external && !e.has_public_id && !e.has_system_id);
            }
            if (e.kind != EventKind::start_element) CHECK(e.attributes.empty());
            if (e.kind == EventKind::comment || e.kind == EventKind::text) CHECK(e.name.empty() && e.local_name.empty() && e.namespace_uri.empty());
            if (e.kind == EventKind::processing_instruction) CHECK(e.local_name.empty() && e.namespace_uri.empty());
            return true;
        });
        CHECK(p.feed("<!DOCTYPE r [<!ELEMENT r ANY><!ENTITY e 'v'>]><r a='v'><![CDATA[]]><!--c--><?pi data?>text<a/><![CDATA[x]]></r>", true).has_value());
    }
    {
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
    {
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
    {
        // Exercise PMR node construction, long-name assignment, table rehashing
        // and ATTLIST-before-ELEMENT replacement under every allocation failure.
        std::string xml = "<!DOCTYPE r [<!ELEMENT r ANY><!ELEMENT leaf EMPTY>";
        std::string body;
        for (unsigned i = 0; i < 4; ++i) {
            auto name = std::string(64, 'n') + std::to_string(i);
            xml += "<!ATTLIST " + name + " kind (x|y) 'x'><!ELEMENT " + name + " (leaf?)>";
            body += '<' + name + "><leaf/></" + name + '>';
        }
        xml += "]><r>" + body + "</r>";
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
    std::cout << "Failures: " << failures << '\n'; return failures ? 1 : 0;
}
