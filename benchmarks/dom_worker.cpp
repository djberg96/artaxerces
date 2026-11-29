#include <artaxerces/serializer.hpp>
#include "benchmark_support.hpp"
#include <chrono>
#include <iostream>
#include <optional>
#include <type_traits>
#ifdef HAVE_LIBXML2
#include <libxml/parser.h>
#include <libxml/tree.h>
#include <libxml/xmlsave.h>
#include <libxml/xmlversion.h>
#endif
#ifdef HAVE_XERCES
#include <xercesc/dom/DOM.hpp>
#include <xercesc/framework/XMLFormatter.hpp>
#include <xercesc/parsers/XercesDOMParser.hpp>
#include <xercesc/sax2/DefaultHandler.hpp>
#include <xercesc/util/XMLUni.hpp>
#include <xercesc/util/XercesVersion.hpp>
#endif

namespace {
using Clock = std::chrono::steady_clock;
double seconds(Clock::time_point start) { return std::chrono::duration<double>(Clock::now() - start).count(); }
template<class T> T checked(Result<T> result) {
    if (!result) throw std::runtime_error(result.error().message);
    if constexpr (!std::is_void_v<T>) return std::move(*result);
}
struct Output final : ByteSink {
    std::ofstream file;
    bool capture;
    std::uint64_t bytes = 0;
    explicit Output(const std::string& path) : capture(!path.empty()) {
        if (capture) { file.open(path, std::ios::binary); if (!file) throw std::runtime_error("Cannot open output"); }
    }
    void put(const char* data, std::size_t size) {
        bytes += size;
        if (capture) { file.write(data, static_cast<std::streamsize>(size)); if (!file) throw std::runtime_error("Output write failed"); }
    }
    Result<std::size_t> write(std::span<const std::byte> value) override {
        put(reinterpret_cast<const char*>(value.data()), value.size()); return value.size();
    }
};
struct ArtaxTree {
    std::optional<Document> document;
    void parse(Input& input, bool validate, bool) {
        Options options(validate ? Validation::dtd : Validation::well_formed);
        // Trusted benchmark inputs: permit tree retention beyond default limits.
        options.limits.live_bytes = 512ull * 1024 * 1024;
        options.limits.entity_references = 1000000000;
        options.limits.entity_bytes = 1024ull * 1024 * 1024;
        document.emplace(checked(DomParser(std::move(options)).parse(std::make_unique<ArtaxSource>(input))));
    }
    void visit(Digest& digest) const {
        const auto* root = document->document_element();
        for (const auto* node = root; node;) {
            if (node->kind() == NodeKind::element) {
                std::vector<Attr> attrs;
                for (const auto& a : node->attributes()) if (a.namespace_uri != "http://www.w3.org/2000/xmlns/")
                    attrs.push_back({std::string(a.name), std::string(a.namespace_uri), std::string(a.value)});
                digest.start(node->name(), node->namespace_uri(), std::move(attrs));
            } else if (node->kind() == NodeKind::text) digest.text(node->value());
            if (node->kind() == NodeKind::element && node->first_child()) { node = node->first_child(); continue; }
            for (;;) {
                if (node->kind() == NodeKind::element) digest.end(node->name(), node->namespace_uri());
                if (node == root) return;
                if (node->next_sibling()) { node = node->next_sibling(); break; }
                node = node->parent();
            }
        }
    }
    void write(Output& output) const {
        SerializeOptions options; options.max_output_bytes = 512ull * 1024 * 1024;
        checked(serialize(*document, output, options));
    }
    void mutate(unsigned count) {
        const auto* root = document->document_element();
        for (unsigned i = 0; i < count; ++i) {
            const auto* child = checked(document->create_element("m:item", "urn:edit"));
            checked(document->set_attribute(*child, "id", "42"));
            checked(document->set_text_content(*child, "literal <& text"));
            checked(document->append_child(*root, *child));
            checked(document->rename_element(*child, "m:updated", "urn:edit"));
            checked(document->set_attribute(*child, "id", "43"));
            checked(document->remove_child(*root, *child));
            checked(document->append_child(*root, *child));
            checked(document->erase(*child));
        }
    }
    MemoryStats stats() const { return document->memory_stats(); }
    void clear() { document.reset(); }
};
#ifdef HAVE_LIBXML2
AllocationTracker xml_allocations;
void* xml_malloc(std::size_t n) { try { return xml_allocations.allocate(n); } catch (...) { return nullptr; } }
void xml_free(void* p) { xml_allocations.release(p); }
void* xml_realloc(void* p, std::size_t n) { try { return xml_allocations.reallocate(p, n); } catch (...) { return nullptr; } }
char* xml_strdup(const char* s) { auto n = std::strlen(s) + 1; auto* p = static_cast<char*>(xml_malloc(n)); if (p) std::memcpy(p, s, n); return p; }
SV view(const xmlChar* s) { return s ? SV(reinterpret_cast<const char*>(s)) : SV{}; }
int xml_read(void* context, char* buffer, int length) {
    try { return static_cast<int>(static_cast<Input*>(context)->read(std::span(buffer, static_cast<std::size_t>(length)))); }
    catch (...) { return -1; }
}
int xml_close(void*) { return 0; }
int xml_write(void* context, const char* value, int size) {
    try { static_cast<Output*>(context)->put(value, static_cast<std::size_t>(size)); return size; }
    catch (...) { return -1; }
}
struct XmlTree {
    xmlDoc* document = nullptr;
    ~XmlTree() { clear(); }
    void parse(Input& input, bool validate, bool) {
        auto* context = xmlNewParserCtxt();
        if (!context) throw std::bad_alloc();
        document = xmlCtxtReadIO(context, xml_read, xml_close, &input, nullptr, nullptr,
            XML_PARSE_NONET | XML_PARSE_NOENT | XML_PARSE_DTDATTR | XML_PARSE_HUGE | XML_PARSE_NOERROR | XML_PARSE_NOWARNING |
            (validate ? XML_PARSE_DTDVALID : 0));
        const bool okay = document && (!validate || context->valid);
        xmlFreeParserCtxt(context);
        if (!okay) throw std::runtime_error("libxml2 rejected input");
    }
    void visit(Digest& digest) const {
        const auto* root = xmlDocGetRootElement(document);
        for (const auto* node = root; node;) {
            auto qualified = [](const xmlNode* n) { return n->ns && n->ns->prefix ? std::string(view(n->ns->prefix)) + ':' + std::string(view(n->name)) : std::string(view(n->name)); };
            if (node->type == XML_ELEMENT_NODE) {
                std::vector<Attr> attrs;
                for (const auto* a = node->properties; a; a = a->next) {
                    auto* value = xmlNodeListGetString(document, a->children, 1);
                    std::string name = a->ns && a->ns->prefix ? std::string(view(a->ns->prefix)) + ':' + std::string(view(a->name)) : std::string(view(a->name));
                    attrs.push_back({std::move(name), std::string(a->ns ? view(a->ns->href) : SV{}), std::string(view(value))});
                    xmlFree(value);
                }
                digest.start(qualified(node), node->ns ? view(node->ns->href) : SV{}, std::move(attrs));
            } else if (node->type == XML_TEXT_NODE || node->type == XML_CDATA_SECTION_NODE) digest.text(view(node->content));
            if (node->type == XML_ELEMENT_NODE && node->children) { node = node->children; continue; }
            for (;;) {
                if (node->type == XML_ELEMENT_NODE) digest.end(qualified(node), node->ns ? view(node->ns->href) : SV{});
                if (node == root) return;
                if (node->next) { node = node->next; break; }
                node = node->parent;
            }
        }
    }
    void write(Output& output) const {
        auto* context = xmlSaveToIO(xml_write, xml_close, &output, "UTF-8", 0);
        if (!context) throw std::bad_alloc();
        const auto saved = xmlSaveDoc(context, document);
        const auto closed = xmlSaveClose(context);
        if (saved < 0 || closed < 0) throw std::runtime_error("libxml2 serialization failed");
    }
    void mutate(unsigned count) {
        auto* root = xmlDocGetRootElement(document);
        for (unsigned i = 0; i < count; ++i) {
            auto* child = xmlNewNode(nullptr, BAD_CAST "item");
            if (!child) throw std::bad_alloc();
            xmlSetNs(child, xmlNewNs(child, BAD_CAST "urn:edit", BAD_CAST "m"));
            xmlSetProp(child, BAD_CAST "id", BAD_CAST "42");
            xmlAddChild(child, xmlNewText(BAD_CAST "literal <& text"));
            xmlAddChild(root, child);
            xmlNodeSetName(child, BAD_CAST "updated");
            xmlSetProp(child, BAD_CAST "id", BAD_CAST "43");
            xmlUnlinkNode(child); xmlAddChild(root, child);
            xmlUnlinkNode(child); xmlFreeNode(child);
        }
    }
    MemoryStats stats() const { return xml_allocations.stats; }
    void clear() { if (document) xmlFreeDoc(document); document = nullptr; }
};
#endif
#ifdef HAVE_XERCES
class XercesErrors final : public xc::DefaultHandler {
public:
    bool okay = true;
    void error(const xc::SAXParseException&) override { okay = false; }
    void fatalError(const xc::SAXParseException&) override { okay = false; }
};
class XercesOutput final : public xc::XMLFormatTarget {
    Output& output_;
public:
    explicit XercesOutput(Output& output) : output_(output) {}
    void writeChars(const XMLByte* const data, const XMLSize_t size, xc::XMLFormatter* const) override { output_.put(reinterpret_cast<const char*>(data), size); }
};
struct XercesTree {
    XercesMemory memory;
    XercesErrors errors;
    std::unique_ptr<xc::XercesDOMParser> parser;
    bool allocations = false;
    void parse(Input& input, bool validate, bool instrumented) {
        allocations = instrumented;
        parser = std::make_unique<xc::XercesDOMParser>(nullptr, instrumented ? &memory : xc::XMLPlatformUtils::fgMemoryManager);
        parser->setErrorHandler(&errors);
        parser->setDoNamespaces(true); parser->setDoSchema(false); parser->setLoadExternalDTD(false);
        parser->setCreateEntityReferenceNodes(false); parser->setIncludeIgnorableWhitespace(true);
        parser->setValidationScheme(validate ? xc::XercesDOMParser::Val_Always : xc::XercesDOMParser::Val_Never);
        XercesInput source(input); parser->parse(source);
        if (!errors.okay || !parser->getDocument()) throw std::runtime_error("Xerces rejected input");
    }
    void visit(Digest& digest) const {
        const auto* root = parser->getDocument()->getDocumentElement();
        for (const auto* node = static_cast<const xc::DOMNode*>(root); node;) {
            if (node->getNodeType() == xc::DOMNode::ELEMENT_NODE) {
                std::vector<Attr> attrs;
                auto* values = node->getAttributes();
                for (XMLSize_t i = 0; i < values->getLength(); ++i) {
                    auto* a = values->item(i); auto uri = utf8(a->getNamespaceURI());
                    if (uri != "http://www.w3.org/2000/xmlns/") attrs.push_back({utf8(a->getNodeName()), std::move(uri), utf8(a->getNodeValue())});
                }
                digest.start(utf8(node->getNodeName()), utf8(node->getNamespaceURI()), std::move(attrs));
            } else if (node->getNodeType() == xc::DOMNode::TEXT_NODE || node->getNodeType() == xc::DOMNode::CDATA_SECTION_NODE) digest.text(utf8(node->getNodeValue()));
            if (node->getNodeType() == xc::DOMNode::ELEMENT_NODE && node->getFirstChild()) { node = node->getFirstChild(); continue; }
            for (;;) {
                if (node->getNodeType() == xc::DOMNode::ELEMENT_NODE) digest.end(utf8(node->getNodeName()), utf8(node->getNamespaceURI()));
                if (node == root) return;
                if (node->getNextSibling()) { node = node->getNextSibling(); break; }
                node = node->getParentNode();
            }
        }
    }
    void write(Output& output) const {
        auto* implementation = dynamic_cast<xc::DOMImplementationLS*>(parser->getDocument()->getImplementation());
        if (!implementation) throw std::runtime_error("Xerces DOM LS unavailable");
        auto* manager = allocations ? const_cast<XercesMemory*>(&memory) : xc::XMLPlatformUtils::fgMemoryManager;
        const auto release = [](auto* p) { p->release(); };
        std::unique_ptr<xc::DOMLSSerializer, decltype(release)> writer(implementation->createLSSerializer(manager), release);
        std::unique_ptr<xc::DOMLSOutput, decltype(release)> destination(implementation->createLSOutput(manager), release);
        writer->getDomConfig()->setParameter(xc::XMLUni::fgDOMWRTFormatPrettyPrint, false);
        writer->getDomConfig()->setParameter(xc::XMLUni::fgDOMWRTDiscardDefaultContent, false);
        const XMLCh encoding[] = {'U','T','F','-','8',0}; destination->setEncoding(encoding);
        XercesOutput target(output); destination->setByteStream(&target);
        if (!writer->write(parser->getDocument(), destination.get())) throw std::runtime_error("Xerces serialization failed");
    }
    void mutate(unsigned count) {
        const XMLCh uri[] = {'u','r','n',':','e','d','i','t',0}, name[] = {'m',':','i','t','e','m',0};
        const XMLCh renamed[] = {'m',':','u','p','d','a','t','e','d',0}, id[] = {'i','d',0};
        const XMLCh before[] = {'4','2',0}, after[] = {'4','3',0}, text[] = {'l','i','t','e','r','a','l',' ','<','&',' ','t','e','x','t',0};
        const XMLCh xmlns_uri[] = {'h','t','t','p',':','/','/','w','w','w','.','w','3','.','o','r','g','/','2','0','0','0','/','x','m','l','n','s','/',0};
        const XMLCh xmlns_name[] = {'x','m','l','n','s',':','m',0};
        auto* doc = parser->getDocument(); auto* root = doc->getDocumentElement();
        for (unsigned i = 0; i < count; ++i) {
            auto* child = doc->createElementNS(uri, name);
            child->setAttributeNS(xmlns_uri, xmlns_name, uri);
            child->setAttribute(id, before); child->appendChild(doc->createTextNode(text)); root->appendChild(child);
            child = static_cast<xc::DOMElement*>(doc->renameNode(child, uri, renamed));
            child->setAttribute(id, after); root->removeChild(child); root->appendChild(child); root->removeChild(child); child->release();
        }
    }
    MemoryStats stats() const { return memory.tracker.stats; }
    void clear() { parser.reset(); }
};
#endif

template<class Tree> void run(Input& input, bool validate, bool allocations, unsigned edits, const std::string& output_path, bool counted) {
    Tree tree;
    const auto before = rss(); auto start = Clock::now();
    tree.parse(input, validate, allocations);
    const auto parsing = seconds(start); const auto parse_stats = tree.stats(); const auto parse_rss = rss();
    Digest digest; start = Clock::now(); tree.visit(digest); const auto traversal = seconds(start);
    Output output(output_path); start = Clock::now(); tree.write(output); const auto writing = seconds(start);
    const auto serialize_stats = tree.stats();
    start = Clock::now(); tree.mutate(edits); const auto mutation = seconds(start); const auto final_stats = tree.stats();
    // Verify that the edit batch leaves the original content intact. This
    // second traversal is excluded from every reported phase timing.
    if (edits) { Digest after; tree.visit(after); if (after.hash != digest.hash) throw std::runtime_error("Mutation changed the retained tree"); }
    start = Clock::now(); tree.clear(); const auto destruction = seconds(start);
    const auto peak = rss();
    std::cout.precision(10);
    std::cout << "{\"api\":\"dom\",\"parse_seconds\":" << parsing << ",\"traverse_seconds\":" << traversal
              << ",\"serialize_seconds\":" << writing << ",\"mutation_seconds\":" << mutation << ",\"destroy_seconds\":" << destruction
              << ",\"mutation_batches\":" << edits << ",\"output_bytes\":" << output.bytes
              << ",\"digest\":" << digest.hash << ",\"elements\":" << digest.elements << ",\"text_bytes\":" << digest.text_bytes
              << ",\"rss_before_parse_bytes\":" << before << ",\"rss_after_parse_bytes\":" << parse_rss << ",\"peak_rss_bytes\":" << peak;
    auto metric = [&](SV name, std::size_t value) { std::cout << ",\"" << name << "\":"; if (counted) std::cout << value; else std::cout << "null"; };
    metric("live_after_parse_bytes", parse_stats.live_bytes); metric("peak_parse_allocated_bytes", parse_stats.peak_bytes);
    metric("peak_serialize_allocated_bytes", serialize_stats.peak_bytes); metric("live_after_mutation_bytes", final_stats.live_bytes);
    metric("peak_allocated_bytes", final_stats.peak_bytes); metric("allocations", final_stats.allocations);
    std::cout << ",\"allocation_instrumented\":" << (counted ? "true" : "false") << "}\n";
}
} // namespace

int main(int argc, char** argv) {
    if (argc == 2 && SV(argv[1]) == "--list") {
        std::cout << "{\"artaxerces\":\"0.1.0\"";
#ifdef HAVE_LIBXML2
        std::cout << ",\"libxml2\":\"" << LIBXML_DOTTED_VERSION << '"';
#endif
#ifdef HAVE_XERCES
        std::cout << ",\"xerces\":\"" << XERCES_FULLVERSIONDOT << '"';
#endif
        std::cout << "}\n"; return 0;
    }
    if (argc < 5) { std::cerr << "Usage: artaxerces-dom-bench ENGINE stream|resident wf|dtd FILE [--allocations] [--mutations=N] [--output=FILE]\n"; return 2; }
    try {
        const SV engine = argv[1], mode = argv[2], validation = argv[3];
        if ((mode != "stream" && mode != "resident") || (validation != "wf" && validation != "dtd")) throw std::runtime_error("Invalid benchmark mode");
        bool allocations = false; unsigned edits = 0; std::string output;
        for (int i = 5; i < argc; ++i) {
            SV arg = argv[i];
            if (arg == "--allocations") allocations = true;
            else if (arg.starts_with("--mutations=")) { const auto n = std::stoul(std::string(arg.substr(12))); if (n > 1000000) throw std::runtime_error("Too many mutations"); edits = static_cast<unsigned>(n); }
            else if (arg.starts_with("--output=")) output = arg.substr(9);
            else throw std::runtime_error("Unknown benchmark option");
        }
        Input input(argv[4], mode == "resident");
        if (engine == "artaxerces") run<ArtaxTree>(input, validation == "dtd", allocations, edits, output, true);
#ifdef HAVE_LIBXML2
        else if (engine == "libxml2") {
            if (allocations) allocations = setup_xml_allocations(xml_free, xml_malloc, xml_realloc, xml_strdup);
            xmlInitParser(); run<XmlTree>(input, validation == "dtd", allocations, edits, output, allocations); xmlCleanupParser();
        }
#endif
#ifdef HAVE_XERCES
        else if (engine == "xerces") {
            xc::XMLPlatformUtils::Initialize(); run<XercesTree>(input, validation == "dtd", allocations, edits, output, allocations); xc::XMLPlatformUtils::Terminate();
        }
#endif
        else throw std::runtime_error("Unknown or unavailable engine");
        return 0;
    } catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 1; }
#ifdef HAVE_XERCES
    catch (const xc::XMLException& error) { std::cerr << utf8(error.getMessage()) << '\n'; return 1; }
    catch (const xc::SAXException& error) { std::cerr << utf8(error.getMessage()) << '\n'; return 1; }
    catch (const xc::DOMException& error) { std::cerr << utf8(error.msg) << '\n'; return 1; }
#endif
}
