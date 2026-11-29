// Standalone reproduction: links only Xerces and the C++ runtime.
#include <xercesc/util/PlatformUtils.hpp>
#include <xercesc/util/XMLUni.hpp>
#include <xercesc/sax2/XMLReaderFactory.hpp>
#include <xercesc/sax2/SAX2XMLReader.hpp>
#include <xercesc/sax2/DefaultHandler.hpp>
#include <xercesc/framework/MemBufInputSource.hpp>
#include <chrono>
#include <iostream>
#include <memory>
#include <string>

namespace xc = xercesc;
class Counter final : public xc::DefaultHandler {
public:
    bool failed = false;
    std::size_t calls = 0, units = 0;
    void characters(const XMLCh* const, XMLSize_t n) override { ++calls; units += n; }
    void error(const xc::SAXParseException&) override { failed = true; }
    void fatalError(const xc::SAXParseException&) override { failed = true; }
};
int main(int argc, char** argv) {
    if (argc != 4) {
        std::cerr << "Usage: xerces-entity-repro REFERENCES REPLACEMENT_BYTES none|count\n";
        return 2;
    }
    try {
        const auto references = std::stoull(argv[1]), width = std::stoull(argv[2]);
        const std::string work = argv[3];
        if (work != "none" && work != "count") return 2;
        std::string xml = "<!DOCTYPE r [<!ELEMENT r (#PCDATA)><!ENTITY v '";
        xml.append(width,'x'); xml += "'>]><r>";
        for (std::size_t i=0;i<references;++i) xml += "&v;";
        xml += "</r>";
        xc::XMLPlatformUtils::Initialize();
        Counter counter;
        const auto begin = std::chrono::steady_clock::now();
        {
            std::unique_ptr<xc::SAX2XMLReader> parser(xc::XMLReaderFactory::createXMLReader());
            parser->setFeature(xc::XMLUni::fgSAX2CoreNameSpaces,true);
            parser->setFeature(xc::XMLUni::fgSAX2CoreValidation,true);
            parser->setFeature(xc::XMLUni::fgXercesSchema,false);
            parser->setFeature(xc::XMLUni::fgXercesLoadExternalDTD,false);
            parser->setErrorHandler(&counter);
            if (work == "count") parser->setContentHandler(&counter);
            xc::MemBufInputSource source(reinterpret_cast<const XMLByte*>(xml.data()),xml.size(),"entity-repro",false);
            parser->parse(source);
        }
        const auto seconds = std::chrono::duration<double>(std::chrono::steady_clock::now()-begin).count();
        xc::XMLPlatformUtils::Terminate();
        if (counter.failed || (work == "count" && counter.units != references*width)) return 1;
        std::cout << "{\"seconds\":" << seconds << ",\"references\":" << references
                  << ",\"replacement_bytes\":" << width << ",\"callbacks\":\"" << work
                  << "\",\"text_callbacks\":" << counter.calls << ",\"text_units\":" << counter.units << "}\n";
        return 0;
    } catch (...) {
        std::cerr << "Reproduction failed\n";
        return 1;
    }
}
