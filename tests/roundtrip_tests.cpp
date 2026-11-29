#include "test.hpp"
#include "mutation_cases.hpp"
#include "../tools/dom_signature.hpp"
#include <artaxerces/serializer.hpp>

#include <cstring>
#include <stdexcept>
#include <utility>

using namespace artaxerces;
namespace {
enum class Encoding { utf8, utf8_bom, utf16le, utf16be };
std::string_view encoding_name(Encoding encoding) {
    switch (encoding) {
        case Encoding::utf8: return "utf8";
        case Encoding::utf8_bom: return "utf8-bom";
        case Encoding::utf16le: return "utf16le";
        case Encoding::utf16be: return "utf16be";
    }
    throw std::runtime_error("Unknown fixture encoding");
}
std::string encoded(std::string_view xml, Encoding encoding) {
    if (encoding == Encoding::utf8) return std::string(xml);
    if (encoding == Encoding::utf8_bom) return "\xef\xbb\xbf" + std::string(xml);
    std::string out = encoding == Encoding::utf16le ? "\xff\xfe" : "\xfe\xff";
    for (unsigned char c : xml) {
        if (c >= 128) throw std::runtime_error("UTF-16 fixture must use ASCII and character references");
        if (encoding == Encoding::utf16be) out += '\0';
        out += static_cast<char>(c);
        if (encoding == Encoding::utf16le) out += '\0';
    }
    return out;
}
struct Resource {
    std::string system, identity, base, xml;
    Encoding encoding = Encoding::utf8;
};
struct Fixture {
    std::string name, xml;
    Validation validation = Validation::well_formed;
    bool namespaces = true;
    Encoding encoding = Encoding::utf8;
    std::vector<Resource> resources;
};
struct Source final : ByteSource {
    std::string bytes;
    std::size_t chunk, offset = 0;
    Source(std::string value, std::size_t count) : bytes(std::move(value)), chunk(count) {}
    Result<std::size_t> read(std::span<std::byte> out) override {
        const auto count = std::min({chunk, out.size(), bytes.size() - offset});
        if (count) std::memcpy(out.data(), bytes.data() + offset, count);
        offset += count;
        return count;
    }
};
struct Sink final : ByteSink {
    std::string bytes;
    std::size_t chunk;
    explicit Sink(std::size_t count) : chunk(count) {}
    Result<std::size_t> write(std::span<const std::byte> out) override {
        const auto count = std::min(chunk, out.size());
        bytes.append(reinterpret_cast<const char*>(out.data()), count);
        return count;
    }
};
Options options_for(const Fixture& fixture, std::size_t chunk) {
    Options options(fixture.validation);
    options.namespaces = fixture.namespaces;
    options.source_name = "memory:/roundtrip/document.xml";
    if (!fixture.resources.empty()) options.resolver = [&fixture, chunk](const ResourceRequest& request) -> Result<ResolvedSource> {
        for (const auto& resource : fixture.resources) if (request.system_id == resource.system) {
            if (request.base_uri != resource.base)
                return std::unexpected(Error{ErrorCode::resolver, "Unexpected fixture resource base", {}, {}});
            return ResolvedSource{std::make_unique<Source>(encoded(resource.xml, resource.encoding), chunk), resource.identity};
        }
        return std::unexpected(Error{ErrorCode::resolver, "Unknown fixture resource", {}, {}});
    };
    return options;
}
Document parse(const Fixture& fixture, std::string bytes, Options options, std::size_t chunk) {
    auto result = DomParser(std::move(options)).parse(std::make_unique<Source>(std::move(bytes), chunk));
    if (!result) throw std::runtime_error(fixture.name + ": parse failed: " + result.error().message);
    return std::move(*result);
}
std::string serialize_checked(const Fixture& fixture, const Document& document, SerializeOptions options) {
    auto result = serialize(document, options);
    if (!result) throw std::runtime_error(fixture.name + ": serialization failed: " + result.error().message);
    return std::move(*result);
}
void require(bool condition, const Fixture& fixture, std::string_view phase, unsigned flags, std::size_t chunk, unsigned generation) {
    if (!condition) throw std::runtime_error(fixture.name + ": " + std::string(phase) +
        " (flags=" + std::to_string(flags) + ", chunk=" + std::to_string(chunk) + ", generation=" + std::to_string(generation) + ')');
}
void exercise(const Fixture& fixture) {
    for (auto chunk : {1u, 17u, 8192u}) for (unsigned flags = 0; flags < 4; ++flags) {
        SerializeOptions serialization;
        serialization.xml_declaration = (flags & 1u) != 0;
        serialization.doctype = (flags & 2u) != 0;
        auto options = options_for(fixture, chunk);
        auto current = parse(fixture, encoded(fixture.xml, fixture.encoding), options, chunk);
        const auto expected = artaxerces_tools::dom_signature(current, serialization.doctype);
        if (!serialization.doctype) options.validation = Validation::well_formed;
        std::string previous;
        for (unsigned generation = 0; generation < 3; ++generation) {
            const auto xml = serialize_checked(fixture, current, serialization);
            Sink sink(chunk == 17 ? 7 : chunk);
            auto result = serialize(current, sink, serialization);
            require(result.has_value() && sink.bytes == xml, fixture, "sink/string output mismatch", flags, chunk, generation);
            require(previous.empty() || previous == xml, fixture, "output is not stable after the first round trip", flags, chunk, generation);
            require(artaxerces_tools::dom_signature(current, serialization.doctype) == expected,
                    fixture, "serialization changed the input DOM", flags, chunk, generation);
            current = parse(fixture, xml, options, chunk);
            require(artaxerces_tools::dom_signature(current, serialization.doctype) == expected,
                    fixture, "reparsed DOM differs", flags, chunk, generation);
            previous = xml;
        }
    }
}

std::vector<Fixture> fixtures() {
    std::vector<Fixture> result = {
        {"escaping", "<r a='&quot;&apos;&amp;&lt;&gt;&#9;&#10;&#13;'>]]&gt;&amp;&lt;é漢字😀&#13;\n</r>"},
        {"namespace_scopes", "<r xmlns='urn:r' xmlns:p='urn:p' xmlns:q='urn:p' xml:lang='en'><p:a q:x='v' a='w'><x xmlns='' xmlns:p='urn:other'><p:x/></x></p:a><q:a/></r>"},
        {"namespaces_disabled", "<a:b:c xmlns:p='ordinary' p:x='&amp;'><unbound:y/></a:b:c>", Validation::well_formed, false},
        {"comments_and_pi", "<!--before & literal--><?start?><r>a<!--inside-->b<?worker data & < >?>c<![CDATA[d]]></r><?end done?><!--after-->"},
        {"cdata_and_line_endings", "<r a='line\r\nnext\tend'>a\r\nb\rc<![CDATA[<raw>&]]]]><![CDATA[>end]]><![CDATA[]]></r>"},
        {"dtd_defaults", "<!DOCTYPE r [<!ELEMENT r (a*)><!ELEMENT a (#PCDATA)><!ATTLIST a kind (x|y) 'x' tags NMTOKENS ' one   two ' fixed CDATA #FIXED 'a&amp;b'><!ENTITY word 'hello'>]><r>\n<a>&word;</a><a kind='y'>other</a>\n</r>", Validation::dtd},
        {"defaulted_namespaces", "<!DOCTYPE r [<!ELEMENT r (p:a)><!ELEMENT p:a EMPTY><!ATTLIST r xmlns CDATA 'urn:default' xmlns:p CDATA 'urn:p'><!ATTLIST p:a p:x CDATA 'v'>]><r><p:a/></r>", Validation::dtd},
        {"ids_and_idrefs", "<!DOCTYPE r [<!ELEMENT r (a*)><!ELEMENT a EMPTY><!ATTLIST a id ID #IMPLIED refs IDREFS #IMPLIED>]><r><a refs=' later  earlier '/><a id='later'/><a id='earlier'/></r>", Validation::dtd},
        {"parameter_entities", "<!DOCTYPE r [<!ENTITY % p '<!--a&#13;b--><?inside dtd?><!ELEMENT r (#PCDATA)>'>%p;<!ENTITY e 'a&#13;b'>]><r>&e;</r>", Validation::dtd},
        {"utf8_bom", "<?xml version='1.0' encoding='UTF-8' standalone='yes'?><r>é😀</r>", Validation::well_formed, true, Encoding::utf8_bom},
        {"utf16le", "<?xml version='1.0' encoding='UTF-16'?><r a='&#xD;&#xA;&#x9;'>&#xE9;&#x6F22;&#x1F600;</r>", Validation::well_formed, true, Encoding::utf16le},
        {"utf16be", "<?xml version='1.0' encoding='UTF-16' standalone='no'?><r>&#xE9;&#x6F22;&#x1F600;</r>", Validation::well_formed, true, Encoding::utf16be},
    };
    Fixture external{"external_resources", "<!DOCTYPE r SYSTEM 'root.dtd'><r>&g;</r>", Validation::dtd};
    external.resources = {
        {"root.dtd", "memory:/roundtrip/dtd/root.dtd", "memory:/roundtrip/document.xml",
         "<!--external--><?external dtd?><!ENTITY % attrs SYSTEM 'attrs.dtd'>%attrs;<!ELEMENT r (p:item)><!ELEMENT p:item (#PCDATA)>"},
        {"attrs.dtd", "memory:/roundtrip/dtd/nested/attrs.dtd", "memory:/roundtrip/dtd/root.dtd",
         "<!ATTLIST r xmlns:p CDATA 'urn:p'><!ATTLIST p:item a CDATA 'default'><!ENTITY g SYSTEM 'general.ent'>"},
        {"general.ent", "memory:/roundtrip/dtd/nested/general.ent", "memory:/roundtrip/dtd/nested/attrs.dtd",
         "<?xml encoding='UTF-16'?><p:item>external &#xE9;&#x1F600;&#13;</p:item>", Encoding::utf16be},
    };
    result.push_back(std::move(external));
    return result;
}
void fixed(std::string_view name) {
    for (const auto& fixture : fixtures()) if (fixture.name == name) { exercise(fixture); return; }
    throw std::runtime_error("Unknown round-trip fixture");
}
struct Random {
    std::uint32_t state;
    std::uint32_t next() { state ^= state << 13; state ^= state >> 17; state ^= state << 5; return state; }
};
constexpr std::string_view text_fragments[] = {
    "plain", "&amp;&lt;&gt;&quot;&apos;", "&#13;&#10;&#9;", "é漢字😀é", "x]]&gt;y",
    "<![CDATA[<raw>&]]]]><![CDATA[>end]]>", "line\r\nnext\rend", "<![CDATA[]]>"
};
constexpr std::string_view attribute_fragments[] = {
    "ordinary", "&quot;&amp;&lt;&gt;&#13;&#10;&#9;'", "é漢字😀é", " raw\tline\r\nspace ", "&#32;referenced&#x20;"
};
void element(std::string& xml, Random& random, unsigned depth) {
    constexpr std::string_view names[] = {"n", "p:n", "élem", "p:漢"};
    const std::string name(names[random.next() % 4]);
    const std::string attribute = random.next() % 2 ? "a" : "δέλτα";
    xml += '<' + name + ' ' + attribute + "=\"" + std::string(attribute_fragments[random.next() % 5]) + '"';
    if (random.next() % 3 == 0) xml += " xmlns=\"\"";
    if (random.next() % 3 == 0) xml += " xmlns:p=\"urn:shadow\"";
    if (random.next() % 2) xml += " p:a=\"" + std::string(attribute_fragments[random.next() % 5]) + '"';
    if (random.next() % 2) xml += " b=\"explicit\"";
    if (random.next() % 2) xml += " xml:lang=\"en\"";
    if (random.next() % 4 == 0) { xml += "/>"; return; }
    xml += '>';
    xml += text_fragments[random.next() % 8];
    xml += "<!--generated & literal--><?worker data & < >?>";
    const auto children = depth < 4 ? random.next() % 3 : 0;
    for (unsigned i = 0; i < children; ++i) {
        element(xml, random, depth + 1);
        xml += text_fragments[random.next() % 8];
    }
    xml += "</" + name + '>';
}
Fixture generated(unsigned seed, bool validating) {
    Fixture fixture{"generated-" + std::to_string(seed) + (validating ? "-dtd" : "-wf"), ""};
    fixture.validation = validating ? Validation::dtd : Validation::well_formed;
    Random random{seed + 1701};
    fixture.xml = "<?xml version='1.0'?><!--generated--><?seed " + std::to_string(seed) + "?>";
    if (validating) {
        fixture.xml += "<!DOCTYPE root [<!ELEMENT root ANY><!ATTLIST root xmlns CDATA #IMPLIED xmlns:p CDATA #REQUIRED seed CDATA #REQUIRED>";
        for (auto name : {"n", "p:n", "élem", "p:漢"}) fixture.xml += "<!ELEMENT " + std::string(name) + " ANY><!ATTLIST " + name +
            " a CDATA #IMPLIED δέλτα CDATA #IMPLIED b CDATA 'default &amp; value' tags NMTOKENS ' one   two ' xmlns CDATA #IMPLIED xmlns:p CDATA #IMPLIED p:a CDATA #IMPLIED xml:lang CDATA #IMPLIED>";
        fixture.xml += "]>";
    }
    fixture.xml += "<root xmlns='urn:root' xmlns:p='urn:p' seed='" + std::to_string(seed) + "'>";
    for (unsigned i = 0; i < 3; ++i) element(fixture.xml, random, 0);
    fixture.xml += "</root><!--end-->";
    return fixture;
}
void generated_range(unsigned first, bool validating) {
    for (unsigned seed = first; seed < first + 16; ++seed) exercise(generated(seed, validating));
}

std::string json(std::string_view value) {
    std::string out = "\"";
    constexpr char hex[] = "0123456789abcdef";
    for (unsigned char c : value) {
        if (c == '"' || c == '\\') { out += '\\'; out += static_cast<char>(c); }
        else if (c < 32) { out += "\\u00"; out += hex[c >> 4]; out += hex[c & 15]; }
        else out += static_cast<char>(c);
    }
    return out + '"';
}
void emit_cases() {
    auto cases = fixtures();
    for (unsigned seed = 0; seed < 32; ++seed) for (bool validating : {false, true}) cases.push_back(generated(seed, validating));
    std::cout << "{\"schema\":1,\"cases\":[";
    bool first = true;
    for (const auto& fixture : cases) {
        auto document = parse(fixture, encoded(fixture.xml, fixture.encoding), options_for(fixture, 17), 17);
        for (unsigned flags = 0; flags < 4; ++flags) {
            SerializeOptions options; options.xml_declaration = (flags & 1u) != 0; options.doctype = (flags & 2u) != 0;
            const auto xml = serialize_checked(fixture, document, options);
            if (!first) std::cout << ',';
            first = false;
            std::cout << "{\"name\":" << json(fixture.name + "-flags-" + std::to_string(flags))
                      << ",\"namespaces\":" << (fixture.namespaces ? "true" : "false")
                      << ",\"encoding\":" << json(encoding_name(fixture.encoding))
                      << ",\"input\":" << json(fixture.xml) << ",\"output\":" << json(xml) << ",\"resources\":[";
            bool first_resource = true;
            for (const auto& resource : fixture.resources) {
                if (!first_resource) std::cout << ',';
                first_resource = false;
                std::cout << "{\"system\":" << json(resource.system) << ",\"identity\":" << json(resource.identity)
                          << ",\"base\":" << json(resource.base) << ",\"xml\":" << json(resource.xml)
                          << ",\"encoding\":" << json(encoding_name(resource.encoding)) << '}';
            }
            std::cout << "]}";
        }
    }
    for (const auto& model : mutation_cases::cases()) for (unsigned flags = 0; flags < 4; ++flags) {
        SerializeOptions options; options.xml_declaration = (flags & 1u) != 0; options.doctype = (flags & 2u) != 0;
        const auto xml = mutation_cases::take(serialize(model.document, options));
        if (!first) std::cout << ',';
        first = false;
        std::cout << "{\"name\":" << json("edited-" + model.name + "-flags-" + std::to_string(flags))
                  << ",\"namespaces\":true,\"encoding\":\"utf8\",\"input\":" << json(model.expected)
                  << ",\"output\":" << json(xml) << ",\"resources\":[]}";
    }
    std::cout << "]}\n";
}
} // namespace

TEST_CASE("roundtrip.escaping") { fixed("escaping"); }
TEST_CASE("roundtrip.namespace_scopes") { fixed("namespace_scopes"); }
TEST_CASE("roundtrip.namespaces_disabled") { fixed("namespaces_disabled"); }
TEST_CASE("roundtrip.comments_and_pi") { fixed("comments_and_pi"); }
TEST_CASE("roundtrip.cdata_and_line_endings") { fixed("cdata_and_line_endings"); }
TEST_CASE("roundtrip.dtd_defaults") { fixed("dtd_defaults"); }
TEST_CASE("roundtrip.defaulted_namespaces") { fixed("defaulted_namespaces"); }
TEST_CASE("roundtrip.ids_and_idrefs") { fixed("ids_and_idrefs"); }
TEST_CASE("roundtrip.parameter_entities") { fixed("parameter_entities"); }
TEST_CASE("roundtrip.utf8_bom") { fixed("utf8_bom"); }
TEST_CASE("roundtrip.utf16le") { fixed("utf16le"); }
TEST_CASE("roundtrip.utf16be") { fixed("utf16be"); }
TEST_CASE("roundtrip.external_resources") { fixed("external_resources"); }
TEST_CASE("roundtrip.generated.well_formed_seeds_0_15") { generated_range(0, false); }
TEST_CASE("roundtrip.generated.well_formed_seeds_16_31") { generated_range(16, false); }
TEST_CASE("roundtrip.generated.dtd_seeds_0_15") { generated_range(0, true); }
TEST_CASE("roundtrip.generated.dtd_seeds_16_31") { generated_range(16, true); }

TEST_CASE("roundtrip.edited_documents") {
    for (const auto& model : mutation_cases::cases()) for (unsigned flags = 0; flags < 4; ++flags) {
        SerializeOptions options; options.xml_declaration = (flags & 1u) != 0; options.doctype = (flags & 2u) != 0;
        const auto expected = mutation_cases::parse(model.expected);
        const auto signature = artaxerces_tools::dom_signature(expected, options.doctype, true);
        CHECK(artaxerces_tools::dom_signature(model.document, options.doctype, true) == signature);
        auto xml = mutation_cases::take(serialize(model.document, options));
        for (unsigned generation = 0; generation < 3; ++generation) {
            const auto current = mutation_cases::parse(xml);
            CHECK(artaxerces_tools::dom_signature(current, options.doctype, true) == signature);
            const auto next = mutation_cases::take(serialize(current, options));
            CHECK(next == xml);
            xml = next;
        }
    }
}

TEST_CASE("roundtrip.oracle_negative_controls") {
    const Fixture fixture{"oracle", "<!DOCTYPE r [<!ELEMENT r ANY><!ATTLIST r a CDATA 'default'>]><r><!--comment--><?pi data?>text</r>", Validation::dtd};
    const auto original = parse(fixture, fixture.xml, options_for(fixture, 8192), 8192);
    const auto expected = artaxerces_tools::dom_signature(original);
    for (auto replacement : {"<!--changed--><?pi data?>text", "<!--comment--><?pi changed?>text", "<!--comment--><?pi data?>changed"}) {
        Fixture changed = fixture;
        const auto begin = changed.xml.find("<!--comment-->");
        changed.xml.replace(begin, changed.xml.find("</r>", begin) - begin, replacement);
        const auto document = parse(changed, changed.xml, options_for(changed, 8192), 8192);
        CHECK(artaxerces_tools::dom_signature(document) != expected);
    }
    Fixture explicit_default = fixture;
    explicit_default.xml.replace(explicit_default.xml.find("<r>"), 3, "<r a='default'>");
    const auto explicit_document = parse(explicit_default, explicit_default.xml, options_for(explicit_default, 8192), 8192);
    CHECK(artaxerces_tools::dom_signature(explicit_document) == expected);
}

int main(int argc, char** argv) {
    if (argc == 2 && std::string_view(argv[1]) == "--emit-cases") {
        try { emit_cases(); return 0; }
        catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 1; }
    }
    return test::run(argc, argv);
}
