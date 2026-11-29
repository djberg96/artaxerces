#include <artaxerces/parser.hpp>
#include "allocation_tracker.hpp"
#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iostream>
#include <iterator>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <vector>
#ifdef _WIN32
#include <windows.h>
#include <psapi.h>
#else
#include <sys/resource.h>
#endif
#ifdef HAVE_LIBXML2
#include <libxml/parser.h>
#include <libxml/SAX2.h>
#include <libxml/xmlreader.h>
#include <libxml/xmlversion.h>
#endif
#ifdef HAVE_XERCES
#include <xercesc/util/PlatformUtils.hpp>
#include <xercesc/util/XMLUni.hpp>
#include <xercesc/util/BinInputStream.hpp>
#include <xercesc/util/XercesVersion.hpp>
#include <xercesc/sax2/XMLReaderFactory.hpp>
#include <xercesc/sax2/SAX2XMLReader.hpp>
#include <xercesc/sax2/DefaultHandler.hpp>
#include <xercesc/sax2/Attributes.hpp>
#include <xercesc/framework/MemBufInputSource.hpp>
#include <xercesc/framework/LocalFileInputSource.hpp>
#include <xercesc/framework/MemoryManager.hpp>
#endif
using namespace artaxerces;
using SV = std::string_view;
struct Attr { std::string name, uri, value; };
struct Digest {
    std::uint64_t hash = 14695981039346656037ull, elements = 0, text_bytes = 0;
    std::uint64_t text_callbacks = 0, text_units = 0, transcode_sentinel = 0;
    bool in_text = false;
    void bytes(SV s) { for (unsigned char c : s) { hash ^= c; hash *= 1099511628211ull; } }
    void field(SV s) { bytes(s); bytes(SV("\0", 1)); }
    void start(SV name, SV uri, std::vector<Attr> attrs) {
        in_text = false; ++elements; bytes("<"); field(name); field(uri);
        std::sort(attrs.begin(), attrs.end(), [](const auto& a, const auto& b) { return a.name < b.name; });
        for (const auto& a : attrs) { field(a.name); field(a.uri); field(a.value); } bytes(">");
    }
    void end(SV name, SV uri) { in_text = false; bytes("</"); field(name); field(uri); bytes(">"); }
    void text(SV value) { ++text_callbacks; if (value.empty()) return; if (!in_text) bytes("#"); in_text = true; bytes(value); text_bytes += value.size(); }
};
static std::uint64_t rss() {
#ifdef _WIN32
    PROCESS_MEMORY_COUNTERS counters{}; GetProcessMemoryInfo(GetCurrentProcess(), &counters, sizeof(counters)); return counters.PeakWorkingSetSize;
#else
    rusage usage{}; getrusage(RUSAGE_SELF, &usage);
#ifdef __APPLE__
    return static_cast<std::uint64_t>(usage.ru_maxrss);
#else
    return static_cast<std::uint64_t>(usage.ru_maxrss) * 1024;
#endif
#endif
}
struct Input {
    std::ifstream file; std::string memory; std::size_t offset = 0; bool resident;
    Input(const std::string& path, bool mem) : file(path, std::ios::binary), resident(mem) {
        if (!file) throw std::runtime_error("Cannot open input");
        if (resident) memory.assign(std::istreambuf_iterator<char>(file), {});
    }
    std::size_t read(std::span<char> into) {
        if (resident) { auto n = std::min(into.size(), memory.size() - offset); if (n) std::memcpy(into.data(), memory.data() + offset, n); offset += n; return n; }
        file.read(into.data(), static_cast<std::streamsize>(into.size())); if (file.bad()) throw std::runtime_error("Input read failed"); return static_cast<std::size_t>(file.gcount());
    }
};
class ArtaxSource final : public ByteSource {
    Input& input_;
public:
    explicit ArtaxSource(Input& input) : input_(input) {}
    Result<std::size_t> read(std::span<std::byte> destination) override {
        return input_.read(std::span(reinterpret_cast<char*>(destination.data()), destination.size()));
    }
};
static SV api_name(SV engine) {
    if (engine == "artaxerces") return "push_events";
    if (engine == "artaxerces-pull") return "pull_events";
    if (engine == "libxml2") return "pull_nodes";
    if (engine == "xerces") return "sax2";
    return "unknown";
}
static void artax_event(Digest& digest, const Event& event) {
    if (event.kind == EventKind::start_element) {
        std::vector<Attr> attrs;
        for (const auto& a : event.attributes) if (a.namespace_uri != "http://www.w3.org/2000/xmlns/") attrs.push_back({std::string(a.name), std::string(a.namespace_uri), std::string(a.value)});
        digest.start(event.name, event.namespace_uri, std::move(attrs));
    } else if (event.kind == EventKind::end_element) digest.end(event.name, event.namespace_uri);
    else if (event.kind == EventKind::text) digest.text(event.text);
}
#ifdef HAVE_LIBXML2
static AllocationTracker xml_allocations;
static void* xml_malloc(std::size_t n) { try { return xml_allocations.allocate(n); } catch (...) { return nullptr; } }
static void xml_free(void* p) { xml_allocations.release(p); }
static void* xml_realloc(void* p, std::size_t n) {
    try { return xml_allocations.reallocate(p, n); } catch (...) { return nullptr; }
}
static char* xml_strdup(const char* s) { auto n = std::strlen(s) + 1; auto* p = static_cast<char*>(xml_malloc(n)); if (p) std::memcpy(p, s, n); return p; }
static SV view(const xmlChar* value) { return value ? SV(reinterpret_cast<const char*>(value)) : SV{}; }
static int xml_read(void* context, char* buffer, int length) {
    try { return static_cast<int>(static_cast<Input*>(context)->read(std::span(buffer, static_cast<std::size_t>(length)))); }
    catch (...) { return -1; }
}
static int xml_close(void*) { return 0; }
static void xml_quiet(void*, const char*, xmlParserSeverities, xmlTextReaderLocatorPtr) {}
static MemoryStats libxml(Input& input, bool validate, bool allocations, Digest& digest, unsigned amplification) {
    (void)allocations;
    auto* reader = xmlReaderForIO(xml_read, xml_close, &input, nullptr, nullptr,
        XML_PARSE_NONET | XML_PARSE_NOENT | XML_PARSE_DTDATTR | XML_PARSE_HUGE | (validate ? XML_PARSE_DTDVALID : 0));
    if (!reader) throw std::runtime_error("Cannot create libxml2 reader");
    xmlTextReaderSetErrorHandler(reader, xml_quiet, nullptr);
    #if LIBXML_VERSION >= 21400
    xmlTextReaderSetMaxAmplification(reader, amplification);
    #endif
    int rc = 0;
    while ((rc = xmlTextReaderRead(reader)) == 1) {
        auto type = xmlTextReaderNodeType(reader);
        if (type == XML_READER_TYPE_ELEMENT) {
            std::string name(view(xmlTextReaderConstName(reader))), uri(view(xmlTextReaderConstNamespaceUri(reader)));
            const bool empty = xmlTextReaderIsEmptyElement(reader) == 1;
            std::vector<Attr> attrs;
            if (xmlTextReaderMoveToFirstAttribute(reader) == 1) {
                do {
                    auto attr_uri = view(xmlTextReaderConstNamespaceUri(reader));
                    if (attr_uri == "http://www.w3.org/2000/xmlns/") continue;
                    attrs.push_back({std::string(view(xmlTextReaderConstName(reader))), std::string(attr_uri), std::string(view(xmlTextReaderConstValue(reader)))});
                } while (xmlTextReaderMoveToNextAttribute(reader) == 1);
                xmlTextReaderMoveToElement(reader);
            }
            digest.start(name, uri, std::move(attrs)); if (empty) digest.end(name, uri);
        } else if (type == XML_READER_TYPE_END_ELEMENT) digest.end(view(xmlTextReaderConstName(reader)), view(xmlTextReaderConstNamespaceUri(reader)));
        else if (type == XML_READER_TYPE_TEXT || type == XML_READER_TYPE_CDATA || type == XML_READER_TYPE_WHITESPACE || type == XML_READER_TYPE_SIGNIFICANT_WHITESPACE) digest.text(view(xmlTextReaderConstValue(reader)));
    }
    bool okay = rc == 0 && (!validate || xmlTextReaderIsValid(reader) == 1);
    xmlFreeTextReader(reader); auto stats = xml_allocations.stats;
    if (!okay) throw std::runtime_error("libxml2 rejected input"); return stats;
}
#endif
#ifdef HAVE_XERCES
namespace xc = xercesc;
static std::string utf8(const XMLCh* s, std::size_t length = static_cast<std::size_t>(-1)) {
    std::string out;
    if (!s) return out;
    for (std::size_t i = 0; i < length && s[i]; ++i) {
        std::uint32_t c = s[i];
        if (c >= 0xd800 && c <= 0xdbff && i + 1 < length && s[i + 1]) { c = 0x10000 + ((c - 0xd800) << 10) + s[++i] - 0xdc00; }
        if (c < 0x80) out += static_cast<char>(c);
        else if (c < 0x800) { out += static_cast<char>(0xc0 | (c >> 6)); out += static_cast<char>(0x80 | (c & 63)); }
        else if (c < 0x10000) { out += static_cast<char>(0xe0 | (c >> 12)); out += static_cast<char>(0x80 | ((c >> 6) & 63)); out += static_cast<char>(0x80 | (c & 63)); }
        else { out += static_cast<char>(0xf0 | (c >> 18)); out += static_cast<char>(0x80 | ((c >> 12) & 63)); out += static_cast<char>(0x80 | ((c >> 6) & 63)); out += static_cast<char>(0x80 | (c & 63)); }
    }
    return out;
}
enum class CallbackWork { digest, transcode, count, none };
class XercesHandler final : public xc::DefaultHandler {
    Digest& digest_;
    CallbackWork work_;
public:
    bool okay = true;
    explicit XercesHandler(Digest& d, CallbackWork work) : digest_(d), work_(work) {}
    void startElement(const XMLCh* const uri, const XMLCh* const, const XMLCh* const name, const xc::Attributes& attrs) override {
        if (work_ != CallbackWork::digest) { ++digest_.elements; return; }
        std::vector<Attr> values;
        for (XMLSize_t i = 0; i < attrs.getLength(); ++i) {
            auto u = utf8(attrs.getURI(i)); if (u == "http://www.w3.org/2000/xmlns/") continue;
            values.push_back({utf8(attrs.getQName(i)), std::move(u), utf8(attrs.getValue(i))});
        }
        digest_.start(utf8(name), utf8(uri), std::move(values));
    }
    void endElement(const XMLCh* const uri, const XMLCh* const, const XMLCh* const name) override { if (work_ == CallbackWork::digest) digest_.end(utf8(name), utf8(uri)); }
    void characters(const XMLCh* const data, const XMLSize_t n) override {
        digest_.text_units += n;
        if (work_ == CallbackWork::digest) digest_.text(utf8(data, n));
        else {
            ++digest_.text_callbacks;
            if (work_ == CallbackWork::transcode) {
                auto value = utf8(data, n); digest_.text_bytes += value.size();
                if (!value.empty()) digest_.transcode_sentinel += static_cast<unsigned char>(value.front()) + static_cast<unsigned char>(value.back());
            }
        }
    }
    void ignorableWhitespace(const XMLCh* const data, const XMLSize_t n) override { characters(data, n); }
    void error(const xc::SAXParseException&) override { okay = false; }
    void fatalError(const xc::SAXParseException&) override { okay = false; }
};
class XercesMemory final : public xc::MemoryManager {
public:
    AllocationTracker tracker;
    xc::MemoryManager* getExceptionMemoryManager() override { return xc::XMLPlatformUtils::fgMemoryManager; }
    void* allocate(XMLSize_t n) override { return tracker.allocate(n); }
    void deallocate(void* p) override { tracker.release(p); }
};
class XercesStream final : public xc::BinInputStream {
    Input& input_; XMLFilePos pos_ = 0;
public:
    explicit XercesStream(Input& i) : input_(i) {}
    XMLFilePos curPos() const override { return pos_; }
    XMLSize_t readBytes(XMLByte* const out, const XMLSize_t n) override { auto count = input_.read(std::span(reinterpret_cast<char*>(out), std::min<std::size_t>(n, 8192))); pos_ += count; return count; }
    const XMLCh* getContentType() const override { return nullptr; }
};
class XercesInput final : public xc::InputSource {
    Input& input_;
public:
    explicit XercesInput(Input& i) : input_(i) {}
    xc::BinInputStream* makeStream() const override { return new XercesStream(input_); }
};
static MemoryStats xerces(Input& input, bool validate, bool allocations, Digest& digest, CallbackWork work) {
    XercesMemory memory;
    {
        auto parser = std::unique_ptr<xc::SAX2XMLReader>(xc::XMLReaderFactory::createXMLReader(allocations ? &memory : xc::XMLPlatformUtils::fgMemoryManager));
        XercesHandler handler(digest, work); if (work != CallbackWork::none) parser->setContentHandler(&handler); parser->setErrorHandler(&handler);
        parser->setFeature(xc::XMLUni::fgSAX2CoreNameSpaces, true); parser->setFeature(xc::XMLUni::fgSAX2CoreValidation, validate);
        parser->setFeature(xc::XMLUni::fgXercesSchema, false); parser->setFeature(xc::XMLUni::fgXercesLoadExternalDTD, false);
        XercesInput source(input); parser->parse(source); if (!handler.okay) throw std::runtime_error("Xerces rejected input");
    }
    return memory.tracker.stats;
}
#endif
int main(int argc, char** argv) {
    if (argc == 2 && SV(argv[1]) == "--list") {
        std::cout << "{\"artaxerces\":\"0.1.0\",\"artaxerces-pull\":\"0.1.0\"";
#ifdef HAVE_LIBXML2
        std::cout << ",\"libxml2\":\"" << LIBXML_DOTTED_VERSION << '"';
#endif
#ifdef HAVE_XERCES
        std::cout << ",\"xerces\":\"" << XERCES_FULLVERSIONDOT << '"';
#endif
        std::cout << "}\n"; return 0;
    }
    if (argc < 5) { std::cerr << "Usage: artaxerces-bench ENGINE stream|resident wf|dtd FILE [--allocations] [--callbacks=digest|transcode|count|none]\n"; return 2; }
    try {
        std::string engine = argv[1]; bool resident = SV(argv[2]) == "resident", validate = SV(argv[3]) == "dtd", allocations = false;
        SV callbacks = "digest";
        unsigned amplification = 100;
        for (int i = 5; i < argc; ++i) {
            SV arg = argv[i];
            if (arg == "--allocations") allocations = true;
            else if (arg.starts_with("--max-amplification=")) amplification = static_cast<unsigned>(std::stoul(std::string(arg.substr(20))));
            else if (arg.starts_with("--callbacks=")) callbacks = arg.substr(12);
            else throw std::runtime_error("Unknown benchmark option");
        }
        if (callbacks != "digest" && callbacks != "transcode" && callbacks != "count" && callbacks != "none") throw std::runtime_error("Invalid callback workload");
        if (callbacks != "digest" && engine != "xerces") throw std::runtime_error("Callback diagnostics are available for Xerces only");
        Input input(argv[4], resident); Digest digest; MemoryStats stats;
#ifdef HAVE_XERCES
        if (engine == "xerces") xc::XMLPlatformUtils::Initialize();
#endif
#ifdef HAVE_LIBXML2
        if (engine == "libxml2") {
            if (allocations && xmlMemSetup(xml_free, xml_malloc, xml_realloc, xml_strdup)) throw std::runtime_error("xmlMemSetup failed");
            xmlInitParser();
        }
#endif
        auto before_rss = rss(); auto begin = std::chrono::steady_clock::now();
        const bool artaxerces_engine = engine == "artaxerces" || engine == "artaxerces-pull";
        if (artaxerces_engine) {
            Options options(validate ? Validation::dtd : Validation::well_formed); options.limits.entity_references = 1000000000; options.limits.entity_bytes = 1024ull * 1024 * 1024;
            if (engine == "artaxerces-pull") {
                PullReader reader(std::move(options), std::make_unique<ArtaxSource>(input));
                for (;;) {
                    auto event = reader.next();
                    if (!event) throw std::runtime_error(event.error().message);
                    if (!*event) break;
                    artax_event(digest, **event);
                }
                stats = reader.memory_stats();
            } else {
                PushParser parser(std::move(options), [&](const Event& event) { artax_event(digest, event); return true; }); std::array<char, 8192> buffer;
                for (;;) { auto n = input.read(buffer); auto result = parser.feed(SV(buffer.data(), n), n == 0); if (!result) throw std::runtime_error(result.error().message); if (!n) break; }
                stats = parser.memory_stats();
            }
        }
#ifdef HAVE_LIBXML2
        else if (engine == "libxml2") stats = libxml(input, validate, allocations, digest, amplification);
#endif
#ifdef HAVE_XERCES
        else if (engine == "xerces") stats = xerces(input, validate, allocations, digest, callbacks == "digest" ? CallbackWork::digest : callbacks == "transcode" ? CallbackWork::transcode : callbacks == "count" ? CallbackWork::count : CallbackWork::none);
#endif
        else throw std::runtime_error("Unknown or unavailable engine");
        auto seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - begin).count();
        auto peak_rss = rss();
#ifdef HAVE_XERCES
        if (engine == "xerces") xc::XMLPlatformUtils::Terminate();
#endif
#ifdef HAVE_LIBXML2
        if (engine == "libxml2") xmlCleanupParser();
#endif
        std::cout << "{\"api\":\"" << api_name(engine) << "\",\"seconds\":" << seconds << ",\"max_amplification\":" << amplification << ",\"callback_work\":\"" << callbacks << "\",\"digest\":";
        if (callbacks == "digest") std::cout << digest.hash; else std::cout << "null";
        std::cout << ",\"elements\":" << digest.elements << ",\"text_bytes\":" << digest.text_bytes << ",\"text_callbacks\":" << digest.text_callbacks << ",\"text_units\":" << digest.text_units << ",\"transcode_sentinel\":" << digest.transcode_sentinel << ",\"peak_rss_bytes\":" << peak_rss << ",\"rss_before_parse_bytes\":" << before_rss << ",\"peak_allocated_bytes\":";
        if (artaxerces_engine || allocations) std::cout << stats.peak_bytes; else std::cout << "null";
        std::cout << ",\"allocations\":"; if (artaxerces_engine || allocations) std::cout << stats.allocations; else std::cout << "null";
        std::cout << "}\n"; return 0;
    } catch (const std::exception& e) { std::cerr << e.what() << '\n'; return 1; }
#ifdef HAVE_XERCES
    catch (const xc::XMLException& e) { std::cerr << utf8(e.getMessage()) << '\n'; return 1; }
    catch (const xc::SAXException& e) { std::cerr << utf8(e.getMessage()) << '\n'; return 1; }
#endif
}
