#include <artaxerces/serializer.hpp>

int main() {
    using namespace artaxerces;
    auto document = Document::create(Options{Validation::well_formed});
    if (!document) return 1;
    auto root = document->create_element("p:r", "urn:installed");
    if (!root || !document->append_child(*document->root(), **root) ||
        !document->set_attribute(**root, "a", "<&") ||
        !document->set_text_content(**root, "package consumer")) return 2;
    auto xml = serialize(*document);
    if (!xml) return 3;
    auto parsed = DomParser(Options{Validation::well_formed}).parse(*xml);
    if (!parsed || parsed->document_element()->namespace_uri() != "urn:installed" ||
        parsed->document_element()->text_content() != "package consumer" ||
        parsed->document_element()->attribute("a")->value != "<&") return 4;
}
