#include <artaxerces/serializer.hpp>

#include <algorithm>
#include <array>
#include <cstring>
#include <new>
#include <utility>

namespace artaxerces {
namespace {
using SV = std::string_view;
struct SerializationFailure { Error error; };
[[noreturn]] void fail(ErrorCode code, SV message, const Node* node) {
    throw SerializationFailure{Error{code, std::string(message), node ? node->location() : Location{}, {}}};
}

// DTD miscellaneous nodes are already represented by the preserved DOCTYPE or
// its external identifiers. Walking them separately would duplicate markup.
const Node* next_node(const Node* node, const Node* root) {
    if (node->kind() != NodeKind::document_type && node->first_child()) return node->first_child();
    while (node != root && !node->next_sibling()) node = node->parent();
    return node == root ? nullptr : node->next_sibling();
}
void preflight(const Document& document, const SerializeOptions& options) {
    const auto* root = document.root();
    if (!root || !document.document_element()) fail(ErrorCode::invalid_state, "Missing document to serialize", root);
    for (const auto* node = root->first_child(); node; node = next_node(node, root)) {
        if (node->kind() == NodeKind::entity_reference && (!options.doctype || !document.doctype()))
            fail(ErrorCode::invalid_state, "Cannot serialize an unresolved entity reference without its DOCTYPE", node);
        if ((node->kind() == NodeKind::comment || node->kind() == NodeKind::processing_instruction) &&
            node->value().find('\r') != SV::npos)
            fail(ErrorCode::invalid_state, "Cannot preserve a carriage return in comment or PI data", node);
    }
}
bool whitespace(char c) { return c == ' ' || c == '\t' || c == '\n' || c == '\r'; }
SV standalone_value(const Event* declaration) {
    if (!declaration) return {};
    // The parser has already validated these pseudo-attributes. Read their
    // values without retaining the original encoding spelling in UTF-8 output.
    SV text = declaration->text;
    std::size_t pos = 0;
    while (pos < text.size()) {
        while (pos < text.size() && whitespace(text[pos])) ++pos;
        const auto start = pos;
        while (pos < text.size() && !whitespace(text[pos]) && text[pos] != '=') ++pos;
        const auto name = text.substr(start, pos - start);
        while (pos < text.size() && whitespace(text[pos])) ++pos;
        if (pos == text.size() || text[pos++] != '=') break;
        while (pos < text.size() && whitespace(text[pos])) ++pos;
        if (pos == text.size()) break;
        const auto quote = text[pos++];
        const auto end = text.find(quote, pos);
        if (end == SV::npos) break;
        if (name == "standalone") return text.substr(pos, end - pos);
        pos = end + 1;
    }
    return {};
}

class Writer {
    ByteSink& sink_;
    SerializeOptions options_;
    std::array<char, 8192> buffer_;
    std::size_t used_ = 0, total_ = 0;
    const Node* current_;

    void flush() {
        auto pending = std::as_bytes(std::span(buffer_.data(), used_));
        while (!pending.empty()) {
            auto count = sink_.write(pending);
            if (!count) throw SerializationFailure{std::move(count.error())};
            if (*count == 0 || *count > pending.size())
                fail(ErrorCode::io, "Sink returned an invalid byte count", current_);
            pending = pending.subspan(*count);
        }
        used_ = 0;
    }
    void put(SV value) {
        if (value.size() > options_.max_output_bytes - total_)
            fail(ErrorCode::resource_limit, "Serialized output byte limit exceeded", current_);
        total_ += value.size();
        while (!value.empty()) {
            const auto count = std::min(value.size(), buffer_.size() - used_);
            std::memcpy(buffer_.data() + used_, value.data(), count);
            used_ += count;
            value.remove_prefix(count);
            if (used_ == buffer_.size()) flush();
        }
    }
    void escaped(SV value, bool attribute = false) {
        std::size_t start = 0;
        for (std::size_t pos = 0; pos < value.size(); ++pos) {
            SV replacement;
            switch (value[pos]) {
                case '&': replacement = "&amp;"; break;
                case '<': replacement = "&lt;"; break;
                case '>': replacement = "&gt;"; break;
                case '"': if (attribute) replacement = "&quot;"; break;
                case '\r': replacement = "&#xD;"; break;
                case '\n': if (attribute) replacement = "&#xA;"; break;
                case '\t': if (attribute) replacement = "&#x9;"; break;
                default: break;
            }
            if (replacement.empty()) continue;
            put(value.substr(start, pos - start));
            put(replacement);
            start = pos + 1;
        }
        put(value.substr(start));
    }
    void enter(const Node& node) {
        current_ = &node;
        switch (node.kind()) {
            case NodeKind::element:
                put("<"); put(node.name());
                for (const auto& attribute : node.attributes()) {
                    put(" "); put(attribute.name); put("=\""); escaped(attribute.value, true); put("\"");
                }
                put(node.first_child() ? ">" : "/>");
                break;
            case NodeKind::text: escaped(node.value()); break;
            case NodeKind::comment: put("<!--"); put(node.value()); put("-->"); break;
            case NodeKind::processing_instruction:
                put("<?"); put(node.name());
                if (!node.value().empty()) { put(" "); put(node.value()); }
                put("?>");
                break;
            case NodeKind::document_type: if (options_.doctype) put(node.value()); break;
            case NodeKind::entity_reference: put("&"); put(node.name()); put(";"); break;
            case NodeKind::document: break;
        }
    }
public:
    Writer(ByteSink& sink, SerializeOptions options, const Node* root) : sink_(sink), options_(options), current_(root) {}
    void write(const Document& document) {
        if (options_.xml_declaration) {
            put("<?xml version=\"1.0\" encoding=\"UTF-8\"");
            if (const auto standalone = standalone_value(document.xml_declaration()); !standalone.empty()) {
                put(" standalone=\""); put(standalone); put("\"");
            }
            put("?>");
        }
        const auto* root = document.root();
        auto* node = root->first_child();
        while (node) {
            enter(*node);
            if (node->kind() == NodeKind::element && node->first_child()) { node = node->first_child(); continue; }
            for (;;) {
                if (node->kind() == NodeKind::element && node->first_child()) {
                    current_ = node;
                    put("</"); put(node->name()); put(">");
                }
                if (node->next_sibling()) { node = node->next_sibling(); break; }
                node = node->parent();
                if (node == root) { node = nullptr; break; }
            }
        }
        flush();
    }
};

class StringSink final : public ByteSink {
public:
    std::string value;
    Result<std::size_t> write(std::span<const std::byte> bytes) override {
        if (bytes.size() > value.max_size() - value.size())
            return std::unexpected(Error{ErrorCode::resource_limit, "Serialized string exceeds maximum size", {}, {}});
        value.append(reinterpret_cast<const char*>(bytes.data()), bytes.size());
        return bytes.size();
    }
};
} // namespace

Result<void> serialize(const Document& document, ByteSink& sink, SerializeOptions options) {
    try {
        preflight(document, options);
        Writer(sink, options, document.root()).write(document);
        return {};
    } catch (SerializationFailure& failure) {
        return std::unexpected(std::move(failure.error));
    } catch (const std::bad_alloc&) {
        return std::unexpected(Error{ErrorCode::resource_limit, "Serialization allocation failed",
                                     document.root() ? document.root()->location() : Location{}, {}});
    }
}
Result<std::string> serialize(const Document& document, SerializeOptions options) {
    StringSink sink;
    auto result = serialize(document, sink, options);
    if (!result) return std::unexpected(std::move(result.error()));
    return std::move(sink.value);
}
} // namespace artaxerces
