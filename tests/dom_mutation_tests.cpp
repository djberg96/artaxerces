#include "test.hpp"
#include "mutation_cases.hpp"
#include "../tools/dom_signature.hpp"

#include <limits>
using namespace artaxerces;
using mutation_cases::take;
static Document doc(std::string_view xml, Options options = Options{Validation::well_formed}) { return take(DomParser(std::move(options)).parse(xml)); }
static void links(const Node& root) {
    for (const auto* node = &root; node;) {
        const Node* previous = nullptr;
        for (const auto* child : node->children()) {
            CHECK(child->parent() == node && child->previous_sibling() == previous);
            if (previous) CHECK(previous->next_sibling() == child);
            previous = child;
        }
        CHECK(node->last_child() == previous && (!previous || !previous->next_sibling()));
        if (node->first_child()) { node = node->first_child(); continue; }
        while (node != &root && !node->next_sibling()) node = node->parent();
        node = node == &root ? nullptr : node->next_sibling();
    }
}
static void roundtrip(Document& document, bool doctype = true) {
    SerializeOptions options; options.doctype = doctype;
    const auto xml = take(serialize(document, options));
    auto parsed = doc(xml);
    CHECK(artaxerces_tools::dom_signature(document, doctype, true) == artaxerces_tools::dom_signature(parsed, doctype, true));
    links(*document.root());
}

TEST_CASE("mutation.create_document_and_detached_nodes") {
    auto document = take(Document::create(Options{Validation::well_formed}));
    CHECK(document.root() && !document.document_element() && document.namespaces());
    CHECK(!serialize(document));
    const auto* root = take(document.create_element("r"));
    CHECK(!root->parent() && root->location().source == "<generated>");
    take(document.append_child(*document.root(), *root));
    CHECK(document.document_element() == root);
    roundtrip(document);
}

TEST_CASE("mutation.build_edit_serialize_models") {
    for (auto& model : mutation_cases::cases()) {
        auto expected = doc(model.expected);
        CHECK(artaxerces_tools::dom_signature(model.document, true, true) == artaxerces_tools::dom_signature(expected, true, true));
        roundtrip(model.document);
    }
}

TEST_CASE("mutation.insert_reorder_and_detach") {
    auto document = doc("<r><a/><b/><c/></r>");
    const auto* root = document.document_element();
    const auto* a = root->children()[0]; const auto* b = root->children()[1]; const auto* c = root->children()[2];
    take(document.insert_before(*root, *c, a));
    CHECK(root->children()[0] == c && root->children()[1] == a && root->children()[2] == b);
    take(document.insert_before(*root, *a, a));
    take(document.append_child(*root, *c));
    CHECK(root->children()[0] == a && root->children()[1] == b && root->children()[2] == c);
    take(document.remove_child(*root, *b));
    CHECK(!b->parent() && !b->next_sibling() && !b->previous_sibling());
    take(document.insert_before(*root, *b, c));
    links(*root); roundtrip(document);
}

TEST_CASE("mutation.cross_document_and_cycles_rejected") {
    auto document = doc("<r><a><b/></a></r>"); auto other = doc("<other/>");
    const auto* root = document.document_element(); const auto* a = root->first_child(); const auto* b = a->first_child();
    const auto before = artaxerces_tools::dom_signature(document);
    for (auto result : {document.append_child(*b, *a), document.append_child(*root, *root),
                        document.append_child(*root, *other.document_element()), document.set_value(*other.document_element(), "x"),
                        document.insert_before(*root, *b, other.document_element())})
        CHECK(!result && result.error().code == ErrorCode::invalid_state);
    CHECK(artaxerces_tools::dom_signature(document) == before);
}

TEST_CASE("mutation.document_hierarchy_and_root_replacement") {
    auto document = doc("<!DOCTYPE r [<!ELEMENT r EMPTY>]><r/>");
    const auto* root = document.document_element(); const auto* type = document.doctype();
    const auto* replacement = take(document.create_element("replacement"));
    CHECK(!document.append_child(*document.root(), *replacement));
    CHECK(!document.append_child(*document.root(), *take(document.create_text(" "))));
    CHECK(!document.append_child(*root, *type));
    CHECK(!document.append_child(*document.root(), *type)); // Would put DOCTYPE after root.
    take(document.remove_child(*document.root(), *root));
    CHECK(!document.document_element() && !serialize(document));
    take(document.append_child(*document.root(), *replacement));
    take(document.remove_child(*document.root(), *type));
    CHECK(!document.doctype() && document.declarations().empty());
    take(document.insert_before(*document.root(), *type, replacement));
    CHECK(document.doctype() == type && !document.declarations().empty());
    CHECK(!document.erase(*document.root()));
    roundtrip(document);
}

TEST_CASE("mutation.namespace_detachment_and_conflicting_destination") {
    auto document = doc("<r xmlns='urn:r' xmlns:p='urn:old'><a><p:x/><x/></a><target xmlns='urn:new' xmlns:p='urn:new'/></r>");
    const auto* root = document.document_element(); const auto* a = root->first_child(); const auto* target = root->last_child();
    take(document.remove_child(*root, *a));
    CHECK(a->attribute("xmlns")->value == "urn:r" && a->attribute("xmlns:p")->value == "urn:old");
    take(document.append_child(*target, *a));
    CHECK(a->first_child()->namespace_uri() == "urn:old" && a->last_child()->namespace_uri() == "urn:r");
    roundtrip(document);
}

TEST_CASE("mutation.namespace_rebinding_preserves_descendants") {
    auto document = doc("<r xmlns:p='urn:old'><a><p:x/></a><b xmlns:p='urn:b'><p:x/></b></r>");
    const auto* root = document.document_element();
    take(document.set_attribute(*root, "xmlns:p", "urn:new"));
    CHECK(root->first_child()->attribute("xmlns:p")->value == "urn:old");
    CHECK(root->last_child()->attribute("xmlns:p")->value == "urn:b");
    CHECK(take(document.remove_attribute(*root, "xmlns:p")));
    CHECK(!root->attribute("xmlns:p"));
    roundtrip(document);
}

TEST_CASE("mutation.namespace_conflicts_and_reserved_bindings") {
    auto document = doc("<p:r xmlns:p='urn:p' p:a='v'><p:x/></p:r>");
    const auto* root = document.document_element(); const auto before = artaxerces_tools::dom_signature(document);
    for (auto result : {document.set_attribute(*root, "xmlns:p", "urn:other"),
                        document.set_attribute(*root, "xmlns:xml", "urn:wrong"), document.set_attribute(*root, "xmlns:xmlns", "urn:wrong"),
                        document.set_attribute(*root, "xmlns:p", ""), document.set_attribute(*root, "p:b", "x", "urn:other"),
                        document.rename_element(*root, "p:changed", "urn:other")})
        CHECK(!result && result.error().code == ErrorCode::namespace_error);
    const auto removal = document.remove_attribute(*root, "xmlns:p");
    CHECK(!removal && removal.error().code == ErrorCode::namespace_error);
    CHECK(artaxerces_tools::dom_signature(document) == before);
}

TEST_CASE("mutation.attributes_expanded_names_and_removal") {
    auto document = doc("<r xmlns:p='urn:p' p:a='old' a='plain'/>"); const auto* root = document.document_element();
    take(document.set_attribute(*root, "q:a", "new", "urn:p"));
    CHECK(!root->attribute("p:a") && root->attribute("urn:p", "a")->name == "q:a");
    take(document.set_attribute(*root, "a", "<&\t\r\né😀"));
    CHECK(root->attribute("a")->value == "<&\t\r\né😀");
    CHECK(!take(document.remove_attribute(*root, "missing")));
    CHECK(take(document.remove_attribute(*root, "a")));
    CHECK(take(document.remove_attribute(*root, "urn:p", "a")));
    take(document.set_attribute(*root, "xml:lang", "en"));
    CHECK(root->attribute("http://www.w3.org/XML/1998/namespace", "lang"));
    roundtrip(document);
}

TEST_CASE("mutation.invalid_utf8_and_xml_names") {
    auto document = doc("<r/>"); const auto* root = document.document_element();
    for (auto value : {std::string("bad name"), std::string("1name"), std::string("\xc0\xaf", 2), std::string("\xed\xa0\x80", 3), std::string("x\0y", 3)}) {
        CHECK(!document.create_element(value)); CHECK(!document.set_attribute(*root, value, "v"));
    }
    for (auto value : {std::string("\1", 1), std::string("\xf4\x90\x80\x80", 4), std::string("\xe2\x82", 2), std::string("\0", 1)}) {
        CHECK(!document.create_text(value)); CHECK(!document.set_attribute(*root, "a", value)); CHECK(!document.set_text_content(*root, value));
    }
    for (auto value : {":name", "p:", "p:a:b", "p:1bad"}) CHECK(!document.create_element(value, "urn:p"));
    CHECK(!document.create_element("p:name")); CHECK(!document.set_attribute(*root, "a", "v", "urn:p"));
    take(document.append_child(*root, *take(document.create_element("π:漢", "urn:unicode"))));
    roundtrip(document);
}

TEST_CASE("mutation.comment_and_pi_validation") {
    auto document = doc("<r><!--old--><?worker old?></r>"); const auto* root = document.document_element();
    for (auto value : {"--", "ends-", "a--b"}) CHECK(!document.create_comment(value));
    CHECK(!document.create_comment("\r")); CHECK(!document.create_processing_instruction("xml")); CHECK(!document.create_processing_instruction("XmL"));
    CHECK(!document.create_processing_instruction("worker", "?>")); CHECK(!document.create_processing_instruction("p:worker"));
    CHECK(!document.set_value(*root->first_child(), "bad--data")); CHECK(!document.set_value(*root->last_child(), "?>"));
    take(document.set_value(*root->first_child(), "new & literal")); take(document.set_value(*root->last_child(), ""));
    roundtrip(document);
}

TEST_CASE("mutation.text_replacement_keeps_detached_nodes") {
    auto document = doc("<r xmlns='urn:r'><a><x/></a>old</r>"); const auto* root = document.document_element();
    const auto* old = root->first_child(); const auto* old_text = root->last_child();
    take(document.set_text_content(*root, "literal <markup> & text\r"));
    CHECK(!old->parent() && old->attribute("xmlns")->value == "urn:r" && !old_text->parent());
    CHECK(root->children().size() == 1 && root->text_content() == "literal <markup> & text\r");
    take(document.erase(*old)); take(document.erase(*old_text));
    take(document.set_text_content(*root, "")); CHECK(root->children().empty());
    roundtrip(document);
}

TEST_CASE("mutation.adjacent_and_empty_text_roundtrip") {
    auto document = doc("<r/>"); const auto* root = document.document_element();
    for (auto value : {"", "a", "", "b", ""}) take(document.append_child(*root, *take(document.create_text(value))));
    CHECK(root->children().size() == 5 && root->text_content() == "ab");
    roundtrip(document);
}

TEST_CASE("mutation.wide_text_replacement_detaches_every_child") {
    std::string xml = "<r>";
    for (unsigned i = 0; i < 16384; ++i) xml += "<a/>";
    xml += "</r>";
    auto document = doc(xml); const auto* root = document.document_element();
    const std::vector<const Node*> old(root->children().begin(), root->children().end());
    const auto before = document.memory_stats().live_bytes;
    take(document.set_text_content(*root, "replacement"));
    CHECK(root->children().size() == 1 && root->text_content() == "replacement");
    for (const auto* child : old) {
        CHECK(!child->parent() && !child->previous_sibling() && !child->next_sibling());
        take(document.erase(*child));
    }
    CHECK(document.memory_stats().live_bytes + 1000000 < before);
    roundtrip(document);
}

TEST_CASE("mutation.dtd_contents_read_only_and_revalidation_explicit") {
    Options options(Validation::dtd);
    auto document = doc("<!DOCTYPE r [<!--dtd--><!ELEMENT r EMPTY><!ATTLIST r a CDATA 'default'>]><r/>", options);
    const auto* type = document.doctype(); const auto* root = document.document_element();
    CHECK(!document.set_value(*type->first_child(), "changed")); CHECK(!document.erase(*type->first_child()));
    CHECK(!document.append_child(*root, *type->first_child()));
    CHECK(take(document.remove_attribute(*root, "a"))); // No automatic DTD default restoration during editing.
    take(document.append_child(*root, *take(document.create_text("invalid for EMPTY"))));
    const auto invalid = DomParser(options).parse(take(serialize(document)));
    CHECK(!invalid && invalid.error().code == ErrorCode::validity);
    roundtrip(document, false);
    take(document.erase(*type)); CHECK(!document.doctype() && document.declarations().empty());
    roundtrip(document);
}

TEST_CASE("mutation.namespace_processing_disabled") {
    Options options(Validation::well_formed); options.namespaces = false;
    auto document = take(Document::create(options)); const auto* root = take(document.create_element("a:b:c"));
    take(document.append_child(*document.root(), *root)); take(document.set_attribute(*root, "xmlns:p", "ordinary"));
    take(document.set_attribute(*root, "p:a:b", "v"));
    CHECK(root->namespace_uri().empty() && root->attribute("xmlns:p")->namespace_uri.empty());
    CHECK(!document.create_element("p:x", "urn:p"));
    auto parsed = doc(take(serialize(document)), options);
    CHECK(artaxerces_tools::dom_signature(document) == artaxerces_tools::dom_signature(parsed));
}

TEST_CASE("mutation.depth_limit_and_moved_document") {
    Options options(Validation::well_formed); options.limits.element_depth = 2;
    auto document = doc("<r><a/></r>", options);
    const auto* root = document.document_element(); const auto* a = root->first_child(); const auto* b = take(document.create_element("b"));
    const auto result = document.append_child(*a, *b); CHECK(!result && result.error().code == ErrorCode::resource_limit && !b->parent());
    Document moved(std::move(document));
    CHECK(!document.create_text("x")); take(moved.append_child(*root, *b)); CHECK(root->last_child() == b);
    roundtrip(moved);
}

TEST_CASE("mutation.erase_reclaims_subtrees_and_preserves_other_pointers") {
    auto document = doc("<r><a><b>" + std::string(10000, 'x') + "</b></a><keep/></r>");
    const auto* root = document.document_element(); const auto* keep = root->last_child();
    const auto before = document.memory_stats().live_bytes;
    take(document.erase(*root->first_child()));
    CHECK(document.memory_stats().live_bytes + 10000 < before);
    CHECK(root->first_child() == keep && !keep->previous_sibling());
    const auto* detached = take(document.create_element("detached")); take(document.erase(*detached));
    take(document.set_attribute(*keep, "a", "still valid")); roundtrip(document);
}

TEST_CASE("mutation.shared_names_survive_rehash_rename_and_erase") {
    auto document = doc("<r xmlns:p='urn:p'><p:a/><p:a/></r>");
    const auto* root = document.document_element(); const auto* first = root->first_child(); const auto* second = root->last_child();
    const auto original_name = second->name(), original_uri = second->namespace_uri();
    std::vector<const Node*> extra;
    for (unsigned i = 0; i < 1024; ++i) {
        const auto* child = take(document.create_element("q:name" + std::to_string(i), "urn:unique:" + std::to_string(i)));
        take(document.append_child(*root, *child)); extra.push_back(child);
    }
    take(document.rename_element(*first, "p:renamed", "urn:p"));
    CHECK(original_name == "p:a" && original_uri == "urn:p" && second->local_name() == "a");
    take(document.erase(*first));
    for (const auto* child : extra) take(document.erase(*child));
    CHECK(second->name() == "p:a" && second->namespace_uri() == "urn:p");
    CHECK(root->children().size() == 1 && root->first_child() == second);
    roundtrip(document);
}

TEST_CASE("mutation.obsolete_identifiers_release_storage") {
    auto document = doc("<r/>"); const auto* root = document.document_element();
    const auto* survivor = take(document.create_element("survivor"));
    take(document.append_child(*root, *survivor));
    auto edit = [&](unsigned i) {
        const auto suffix = std::to_string(i);
        const auto* child = take(document.create_element("q:" + std::string(100, 'n') + suffix, "urn:" + std::string(100, 'u') + suffix));
        take(document.append_child(*root, *child));
        take(document.rename_element(*survivor, "name" + std::string(100, 'x') + suffix));
        take(document.rename_element(*survivor, "survivor"));
        take(document.erase(*child));
    };
    edit(0); const auto retained = document.memory_stats().live_bytes;
    for (unsigned i = 1; i <= 2048; ++i) edit(i);
    CHECK(document.memory_stats().live_bytes == retained);
    CHECK(root->last_child() == survivor && survivor->name() == "survivor");
    roundtrip(document);
}

TEST_CASE("mutation.short_identifier_history_is_bounded") {
    auto document = doc("<r/>"); const auto* root = document.document_element();
    auto edit = [&](unsigned i) {
        const auto* child = take(document.create_element("n" + std::to_string(i)));
        take(document.append_child(*root, *child)); take(document.erase(*child));
    };
    for (unsigned i = 0; i < 256; ++i) edit(i);
    const auto retained = document.memory_stats().live_bytes;
    for (unsigned i = 256; i < 8192; ++i) edit(i);
    CHECK(document.memory_stats().live_bytes == retained && root->children().empty());
    roundtrip(document);
}

struct FailingMemory final : std::pmr::memory_resource {
    std::size_t remaining = std::numeric_limits<std::size_t>::max(), live = 0;
    void* do_allocate(std::size_t bytes, std::size_t alignment) override {
        if (!remaining) throw std::bad_alloc(); --remaining;
        auto* p = std::pmr::new_delete_resource()->allocate(bytes, alignment); live += bytes; return p;
    }
    void do_deallocate(void* p, std::size_t bytes, std::size_t alignment) override {
        live -= bytes; std::pmr::new_delete_resource()->deallocate(p, bytes, alignment);
    }
    bool do_is_equal(const std::pmr::memory_resource& other) const noexcept override { return this == &other; }
};

TEST_CASE("mutation.allocation_failures_leave_tree_unchanged") {
    for (unsigned operation = 0; operation < 8; ++operation) {
        bool succeeded = false;
        for (std::size_t allowance = 0; allowance < 512 && !succeeded; ++allowance) {
            FailingMemory memory;
            {
                Options options(Validation::well_formed); options.memory = &memory;
                auto document = doc("<r xmlns='urn:root' xmlns:p='urn:old'><a><p:x/></a><b xmlns='urn:new' xmlns:p='urn:new'/></r>", options);
                const auto* root = document.document_element(); const auto* a = root->first_child(); const auto* b = root->last_child();
                const auto before = artaxerces_tools::dom_signature(document);
                memory.remaining = allowance;
                Result<void> result;
                switch (operation) {
                    case 0: result = document.append_child(*b, *a); break;
                    case 1: result = document.set_text_content(*root, std::string(1000, 'x')); break;
                    case 2: result = document.set_attribute(*root, "q:long_attribute_name", std::string(1000, 'x'), "urn:long_namespace_name"); break;
                    case 3: result = document.rename_element(*root, "renamed_long_element_name", "urn:new_root_namespace"); break;
                    case 4: {
                        auto created = document.create_element("q:long_element_name", "urn:long_namespace_name");
                        if (!created) result = std::unexpected(created.error());
                        break;
                    }
                    case 5: result = document.remove_child(*root, *a); break;
                    case 6: result = document.set_attribute(*root, "xmlns:p", "urn:replacement"); break;
                    case 7: {
                        auto removed = document.remove_attribute(*root, "xmlns:p");
                        if (!removed) result = std::unexpected(removed.error());
                        break;
                    }
                }
                succeeded = result.has_value();
                if (!result) {
                    CHECK(result.error().code == ErrorCode::resource_limit);
                    CHECK(artaxerces_tools::dom_signature(document) == before);
                }
                links(*document.root());
                CHECK(document.memory_stats().live_bytes == memory.live);
            }
            CHECK(memory.live == 0);
        }
        CHECK(succeeded);
    }
}

TEST_CASE("mutation.deep_subtree_erase_is_iterative") {
    std::string xml;
    for (unsigned i = 0; i < 2048; ++i) xml += "<r>";
    for (unsigned i = 0; i < 2048; ++i) xml += "</r>";
    Options options(Validation::well_formed); options.limits.element_depth = 2048;
    auto document = doc(xml, options); take(document.erase(*document.document_element()));
    CHECK(!document.document_element() && document.root()->children().empty());
}

int main(int argc, char** argv) { return test::run(argc, argv); }
