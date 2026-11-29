#include <artaxerces/parser.hpp>
#include "budget.hpp"
#include "xml_chars.hpp"

#include <algorithm>
#include <array>
#include <cassert>
#include <charconv>
#include <cstring>
#include <limits>
#include <optional>
#include <stdexcept>
#include <unordered_map>
#include <unordered_set>
#include <utility>

namespace artaxerces::detail {
using Str = std::pmr::string;
template<class T> using Vec = std::pmr::vector<T>;
using SV = std::string_view;
struct StringHash {
    using is_transparent = void;
    std::size_t operator()(SV s) const noexcept { return std::hash<SV>{}(s); }
};
template<class T> using StringMap = std::pmr::unordered_map<Str, T, StringHash, std::equal_to<>>;
using StringSet = std::pmr::unordered_set<Str, StringHash, std::equal_to<>>;
// Attribute lists are usually short. Keep borrowed keys on the stack for the
// first eight entries, then use hashing to bound work on large/adversarial tags.
// When the final count is known, size the hash table directly for larger lists.
template<class Key, class Hash = std::hash<Key>> class SmallSet {
    std::array<Key, 8> keys_{};
    std::size_t size_ = 0;
    std::optional<std::pmr::unordered_set<Key, Hash>> overflow_;
    std::pmr::memory_resource* resource_;
public:
    explicit SmallSet(std::pmr::memory_resource* r, std::size_t expected = 0) : resource_(r) {
        if (expected > keys_.size()) { overflow_.emplace(resource_); overflow_->reserve(expected); }
    }
    bool contains(const Key& key) const {
        if (overflow_) return overflow_->contains(key);
        return std::find(keys_.begin(), keys_.begin() + size_, key) != keys_.begin() + size_;
    }
    bool insert(const Key& key) {
        if (overflow_) return overflow_->insert(key).second;
        if (contains(key)) return false;
        if (size_ < keys_.size()) { keys_[size_++] = key; return true; }
        overflow_.emplace(resource_);
        overflow_->reserve(size_ + 1);
        overflow_->insert(keys_.begin(), keys_.end());
        return overflow_->insert(key).second;
    }
};
struct ExpandedName {
    SV uri, local;
    bool operator==(const ExpandedName&) const = default;
};
struct ExpandedNameHash {
    std::size_t operator()(const ExpandedName& name) const noexcept {
        auto h = std::hash<SV>{}(name.uri);
        return h ^ (std::hash<SV>{}(name.local) + 0x9e3779b9u + (h << 6) + (h >> 2));
    }
};
constexpr SV xml_uri = "http://www.w3.org/XML/1998/namespace";
constexpr SV xmlns_uri = "http://www.w3.org/2000/xmlns/";
struct Failure { Error error; };
[[noreturn]] static void fail(ErrorCode code, SV message, const Location& loc = {}) {
    throw Failure{Error{code, std::string(message), loc, {}}};
}
static bool space(char32_t c) { return c == 32 || c == 9 || c == 10 || c == 13; }
static void utf8(Str& out, char32_t c) {
    if (c < 0x80) out += static_cast<char>(c);
    else if (c < 0x800) { out += static_cast<char>(0xc0 | (c >> 6)); out += static_cast<char>(0x80 | (c & 63)); }
    else if (c < 0x10000) { out += static_cast<char>(0xe0 | (c >> 12)); out += static_cast<char>(0x80 | ((c >> 6) & 63)); out += static_cast<char>(0x80 | (c & 63)); }
    else { out += static_cast<char>(0xf0 | (c >> 18)); out += static_cast<char>(0x80 | ((c >> 12) & 63)); out += static_cast<char>(0x80 | ((c >> 6) & 63)); out += static_cast<char>(0x80 | (c & 63)); }
}
static char32_t codepoint(SV s, std::size_t& i) {
    unsigned c = static_cast<unsigned char>(s[i++]);
    if (c < 128) return c;
    unsigned n = c < 0xe0 ? 1 : c < 0xf0 ? 2 : 3;
    char32_t result = c & ((1u << (6 - n)) - 1);
    while (n--) { if (i >= s.size()) fail(ErrorCode::syntax, "Incomplete UTF-8"); result = (result << 6) | (static_cast<unsigned char>(s[i++]) & 63); }
    return result;
}
static bool ends(SV s, SV tail) { return s.ends_with(tail); }
static Str collapse(SV s, std::pmr::memory_resource* r) {
    Str out(r); bool pending = false;
    for (char c : s) {
        if (c == ' ') { if (!out.empty()) pending = true; }
        else { if (pending) out += ' '; pending = false; out += c; }
    }
    return out;
}
static char32_t charref(SV ref) {
    if (ref.empty() || ref[0] != '#') fail(ErrorCode::syntax, "Invalid character reference");
    ref.remove_prefix(1); int base = 10;
    if (!ref.empty() && ref[0] == 'x') { base = 16; ref.remove_prefix(1); }
    if (ref.empty()) fail(ErrorCode::syntax, "Empty character reference");
    std::uint32_t n = 0;
    for (char c : ref) {
        int d = c >= '0' && c <= '9' ? c - '0' : base == 16 && c >= 'a' && c <= 'f' ? c - 'a' + 10 : base == 16 && c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
        if (d < 0 || d >= base || n > (0x10ffffu - static_cast<unsigned>(d)) / static_cast<unsigned>(base)) fail(ErrorCode::syntax, "Invalid character reference");
        n = n * static_cast<unsigned>(base) + static_cast<unsigned>(d);
    }
    if (!xmlchar(n)) fail(ErrorCode::syntax, "Character reference is outside XML Char");
    return n;
}
struct Unit { char32_t c; std::uint64_t offset, line, column; };
class Decoder {
public:
    Str raw, identity; std::size_t cursor = 0; bool final = false, internal = false, had_bom = false;
    enum class Encoding { unknown, utf8, le, be } encoding = Encoding::unknown;
    std::uint64_t offset = 0, line = 1, column = 1;
    bool after_cr = false, has_ascii_run = false;
    Decoder(std::pmr::memory_resource* r, SV id) : raw(r), identity(id, r) {}
    Location location() const { return {std::string(identity), offset, line, column}; }
    void append(std::span<const std::byte> data, bool last) {
        if (final) fail(ErrorCode::invalid_state, "Input has already ended", location());
        if (cursor) { raw.erase(0, cursor); cursor = 0; }
        if (!data.empty()) raw.append(reinterpret_cast<const char*>(data.data()), data.size()); final = last;
        // Most tag/entity-heavy buffers have no useful text run. One bounded
        // lookahead avoids attempting the bulk path for every scalar character.
        has_ascii_run = false;
        if (raw.size() >= 64 && encoding != Encoding::le && encoding != Encoding::be) {
            std::size_t run = 0;
            for (char byte : SV(raw).substr(0, 128)) {
                const auto c = static_cast<unsigned char>(byte);
                if (c >= 0x20 && c < 0x80 && c != '<' && c != '&' && c != ']') {
                    if (++run == 32) { has_ascii_run = true; break; }
                } else run = 0;
            }
        }
    }
    std::optional<Unit> next() {
        for (;;) {
            auto available = raw.size() - cursor;
            if (encoding == Encoding::unknown) {
                if (available < 4 && !final) return {};
                auto p = reinterpret_cast<const unsigned char*>(raw.data() + cursor);
                if (available >= 4 && ((p[0] == 0 && p[1] == 0 && (p[2] == 0xfe || p[2] == 0)) || (p[0] == 0xff && p[1] == 0xfe && p[2] == 0 && p[3] == 0))) fail(ErrorCode::unsupported_encoding, "UTF-32 is not supported", location());
                std::size_t bom = 0;
                if (available >= 3 && p[0] == 0xef && p[1] == 0xbb && p[2] == 0xbf) { encoding = Encoding::utf8; bom = 3; }
                else if (available >= 2 && p[0] == 0xff && p[1] == 0xfe) { encoding = Encoding::le; bom = 2; }
                else if (available >= 2 && p[0] == 0xfe && p[1] == 0xff) { encoding = Encoding::be; bom = 2; }
                else if (available >= 4 && p[0] == 0 && p[1] == '<' && p[2] == 0 && p[3] == '?') encoding = Encoding::be;
                else if (available >= 4 && p[0] == '<' && p[1] == 0 && p[2] == '?' && p[3] == 0) encoding = Encoding::le;
                else encoding = Encoding::utf8;
                had_bom = bom != 0; cursor += bom; offset += bom; available -= bom;
            }
            if (!available) return {};
            const auto* p = reinterpret_cast<const unsigned char*>(raw.data() + cursor);
            char32_t c = 0; std::size_t n = 1;
            if (encoding == Encoding::utf8) {
                unsigned b = p[0];
                if (b < 128) c = b;
                else {
                    n = b >= 0xc2 && b <= 0xdf ? 2 : b >= 0xe0 && b <= 0xef ? 3 : b >= 0xf0 && b <= 0xf4 ? 4 : 0;
                    if (!n) fail(ErrorCode::syntax, "Invalid UTF-8 lead byte", location());
                    if (available < n) { if (!final) return {}; fail(ErrorCode::syntax, "Truncated UTF-8", location()); }
                    c = b & ((1u << (7 - n)) - 1);
                    for (std::size_t j = 1; j < n; ++j) { if ((p[j] & 0xc0) != 0x80) fail(ErrorCode::syntax, "Invalid UTF-8 continuation", location()); c = (c << 6) | (p[j] & 63); }
                    if ((n == 2 && c < 0x80) || (n == 3 && c < 0x800) || (n == 4 && c < 0x10000) || (c >= 0xd800 && c <= 0xdfff) || c > 0x10ffff) fail(ErrorCode::syntax, "Non-scalar or overlong UTF-8", location());
                }
            } else {
                n = 2;
                if (available < n) { if (!final) return {}; fail(ErrorCode::syntax, "Truncated UTF-16", location()); }
                auto word = [&](std::size_t j) -> char32_t { return encoding == Encoding::le ? static_cast<char32_t>(p[j] | (p[j + 1] << 8)) : static_cast<char32_t>((p[j] << 8) | p[j + 1]); };
                c = word(0);
                if (c >= 0xd800 && c <= 0xdbff) {
                    n = 4; if (available < n) { if (!final) return {}; fail(ErrorCode::syntax, "Truncated UTF-16 surrogate pair", location()); }
                    auto low = word(2); if (low < 0xdc00 || low > 0xdfff) fail(ErrorCode::syntax, "Invalid UTF-16 surrogate pair", location());
                    c = 0x10000 + ((c - 0xd800) << 10) + low - 0xdc00;
                } else if (c >= 0xdc00 && c <= 0xdfff) fail(ErrorCode::syntax, "Isolated UTF-16 low surrogate", location());
            }
            Unit result{c, offset, line, column}; cursor += n; offset += n;
            if (!xmlchar(c)) fail(ErrorCode::syntax, "Character is outside XML Char", {std::string(identity), result.offset, result.line, result.column});
            if (!internal) {
                if (after_cr && c == '\n') { after_cr = false; continue; }
                after_cr = c == '\r';
                if (c == '\r') c = '\n';
            }
            result.c = c;
            if (c == '\n') { ++line; column = 1; } else ++column;
            return result;
        }
    }
    // Consume only printable ASCII character data. Delimiters, line endings,
    // controls and non-ASCII stay on the scalar path with its full XML checks.
    SV ascii_text(std::size_t limit) {
        const auto start = cursor;
        const auto end = cursor + std::min(limit, raw.size() - cursor);
        while (cursor < end) {
            const auto c = static_cast<unsigned char>(raw[cursor]);
            if (c < 0x20 || c >= 0x80 || c == '<' || c == '&' || c == ']') break;
            ++cursor;
        }
        const auto count = cursor - start;
        offset += count; column += count;
        return SV(raw).substr(start, count);
    }
    bool exhausted() const { return final && cursor == raw.size(); }
};
struct Gap { std::size_t position; std::uint64_t bytes; };
struct Origin {
    std::uint64_t offset = 0, line = 1, column = 1;
    Decoder::Encoding encoding = Decoder::Encoding::utf8;
    Vec<Gap> gaps;
    explicit Origin(std::pmr::memory_resource* r) : gaps(r) {}
};
static std::size_t encoded_width(char32_t c, Decoder::Encoding encoding) {
    if (encoding == Decoder::Encoding::le || encoding == Decoder::Encoding::be) return c >= 0x10000 ? 4 : 2;
    return c < 0x80 ? 1 : c < 0x800 ? 2 : c < 0x10000 ? 3 : 4;
}
static void advance_origin(Origin& origin, SV text, std::size_t count) {
    std::size_t i = 0, gap = 0;
    while (i < count) {
        while (gap < origin.gaps.size() && origin.gaps[gap].position == i) origin.offset += origin.gaps[gap++].bytes;
        auto c = codepoint(text, i); origin.offset += encoded_width(c, origin.encoding);
        if (c == '\n') { ++origin.line; origin.column = 1; } else ++origin.column;
    }
    while (gap < origin.gaps.size() && origin.gaps[gap].position == count) origin.offset += origin.gaps[gap++].bytes;
    origin.gaps.erase(origin.gaps.begin(), origin.gaps.begin() + static_cast<std::ptrdiff_t>(gap));
    for (auto& g : origin.gaps) g.position -= count;
}
class Cursor {
public:
    SV s; std::size_t i = 0;
    explicit Cursor(SV v) : s(v) {}
    bool done() const { return i == s.size(); }
    bool at(SV v) const { return s.substr(i).starts_with(v); }
    bool take(SV v) { if (!at(v)) return false; i += v.size(); return true; }
    void need(SV v) { if (!take(v)) fail(ErrorCode::syntax, "Unexpected XML token"); }
    bool ws() { auto start = i; while (i < s.size() && space(static_cast<unsigned char>(s[i]))) ++i; return i != start; }
    void require_ws() { if (!ws()) fail(ErrorCode::syntax, "Required XML whitespace missing"); }
    SV name(bool token = false) {
        auto start = i; if (done()) fail(ErrorCode::syntax, "Expected XML name");
        auto j = i; auto c = codepoint(s, j);
        if (!(token ? name_char(c) : name_start(c))) fail(ErrorCode::syntax, "Invalid XML name");
        i = j;
        while (i < s.size()) { j = i; c = codepoint(s, j); if (!name_char(c)) break; i = j; }
        return s.substr(start, i - start);
    }
    SV literal() {
        if (done() || (s[i] != '\'' && s[i] != '"')) fail(ErrorCode::syntax, "Expected quoted literal");
        char q = s[i++]; auto start = i; while (i < s.size() && s[i] != q) ++i;
        if (done()) fail(ErrorCode::syntax, "Unterminated literal");
        auto v = s.substr(start, i - start); ++i; return v;
    }
    void finish() { ws(); if (!done()) fail(ErrorCode::syntax, "Trailing content in declaration"); }
};
struct Entity {
    Str name, value, system, public_id, base, notation;
    bool external = false, parameter = false, external_markup = false, has_public = false, has_system = false;
    explicit Entity(std::pmr::memory_resource* r) : name(r), value(r), system(r), public_id(r), base(r), notation(r) {}
};
using Indices = Vec<std::size_t>;
// Move-only grammar objects preserve their PMR resource when vectors grow,
// including standard libraries with potentially throwing unordered-container moves.
struct Model {
    Model(const Model&) = delete;
    Model& operator=(const Model&) = delete;
    Model(Model&&) = default;
    Model& operator=(Model&&) = default;
    enum Kind { any, empty, mixed, children } kind = any;
    Vec<Str> symbols;
    StringSet mixed_names;
    Vec<Indices> follow;
    Indices first;
    std::size_t end = 0;
    explicit Model(std::pmr::memory_resource* r) : symbols(r), mixed_names(r), follow(r), first(r) {}
};
struct AttrDecl {
    AttrDecl(const AttrDecl&) = delete;
    AttrDecl& operator=(const AttrDecl&) = delete;
    AttrDecl(AttrDecl&&) = default;
    AttrDecl& operator=(AttrDecl&&) = default;
    Str name, type, value;
    Vec<Str> enumeration;
    StringSet choices;
    enum Default { implied, required, fixed, normal } mode = implied;
    bool external = false;
    explicit AttrDecl(std::pmr::memory_resource* r) : name(r), type(r), value(r), enumeration(r), choices(r) {}
};
struct ElementDecl {
    ElementDecl(const ElementDecl&) = delete;
    ElementDecl& operator=(const ElementDecl&) = delete;
    ElementDecl(ElementDecl&&) = default;
    ElementDecl& operator=(ElementDecl&&) = default;
    Str name; Model model; Vec<AttrDecl> attrs; StringMap<std::size_t> attr_index; bool declared = false, external = false;
    explicit ElementDecl(std::pmr::memory_resource* r) : name(r), model(r), attrs(r), attr_index(r) {}
};
struct Notation {
    Str name, system, public_id; bool has_public, has_system;
    Notation(SV n, SV s, SV p, bool hp, bool hs, std::pmr::memory_resource* r) : name(n, r), system(s, r), public_id(p, r), has_public(hp), has_system(hs) {}
    bool operator==(SV rhs) const { return name == rhs; }
};
struct DtdMisc {
    EventKind kind; Str name, text;
    DtdMisc(EventKind k, SV n, SV t, std::pmr::memory_resource* r) : kind(k), name(n, r), text(t, r) {}
};
struct OpenElement {
    Str name; const ElementDecl* declaration = nullptr; Indices allowed; std::size_t namespace_start;
    explicit OpenElement(std::pmr::memory_resource* r) : name(r), allowed(r), namespace_start(0) {}
};
struct Binding {
    Str prefix, uri; std::size_t previous = static_cast<std::size_t>(-1);
    Binding(SV p, SV u, std::pmr::memory_resource* r) : prefix(p, r), uri(u, r) {}
};
struct EntityInput {
    Decoder decoder; Str name; std::size_t entry_depth;
    Origin origin; std::size_t gap_cursor = 0; bool external = false;
    EntityInput(std::pmr::memory_resource* r, SV id, SV n, std::size_t depth) : decoder(r, id), name(n, r), entry_depth(depth), origin(r) {}
};
class DtdParser;
class Engine {
public:
    Options options;
    Budget budget;
    std::pmr::memory_resource* r;
    Decoder main;
    Origin external_origin, token_origin;
    std::uint64_t token_previous_end = 0;
    Vec<EntityInput> inputs;
    Vec<Entity> entities;
    // Node ownership avoids spare/overlapping arrays of large records. References
    // remain valid when this table rehashes; all node storage uses the budget.
    StringMap<ElementDecl> declarations;
    Vec<Notation> notations;
    Vec<DtdMisc> dtd_misc;
    Vec<OpenElement> elements;
    Vec<Binding> bindings;
    StringMap<std::size_t> general_index, parameter_index, namespace_index;
    StringSet notation_names, ids, refs;
    Event event;
    Str token, text, reference, root_name, last_external_identity;
    int right_brackets = 0;
    bool dtd_events_pending = false, skipped_pending = false;
    std::size_t dtd_stage = 0, dtd_index = 0, dtd_attr_index = 0;
    StringMap<ElementDecl>::const_iterator dtd_declaration;
    enum class Lex { data, markup, ref } lex = Lex::data;
    Location token_location, text_location;
    std::optional<Error> failure;
    bool started = false, finished = false, root_seen = false, root_closed = false;
    bool doctype_seen = false, standalone = false, declaration_seen = false, prolog_touched = false;
    bool parameter_seen = false, external_subset_seen = false;
    bool empty_close = false;
    char quote = 0; int brackets = 0; bool dtd_comment = false, dtd_pi = false;
    std::size_t entity_bytes = 0, entity_references = 0;
    explicit Engine(Options o) : options(std::move(o)), budget(options.memory, options.limits.live_bytes), r(&budget),
      main(r, options.source_name), external_origin(r), token_origin(r), inputs(r), entities(r), declarations(r), notations(r), dtd_misc(r), elements(r), bindings(r), general_index(r), parameter_index(r), namespace_index(r), notation_names(r), ids(r), refs(r),
      event(r), token(r), text(r), reference(r), root_name(r), last_external_identity(r) {}
    bool validating() const { return options.validation == Validation::dtd; }
    void validity(bool ok, SV message) const { if (!ok && validating()) fail(ErrorCode::validity, message); }
    Decoder& input() { return inputs.empty() ? main : inputs.back().decoder; }
    Location location() const {
        if (inputs.empty()) return main.location();
        const auto& in = inputs.back();
        return in.external ? Location{std::string(in.decoder.identity), in.origin.offset, in.origin.line, in.origin.column} : in.decoder.location();
    }
    void reset_event(EventKind kind, const Location& loc) {
        event.kind = kind; event.name.clear(); event.local_name.clear(); event.namespace_uri.clear(); event.text.clear(); event.attributes.clear();
        event.owner_name.clear(); event.declared_type.clear(); event.public_id.clear(); event.system_id.clear(); event.notation.clear(); event.enumeration.clear();
        event.declaration_kind = DeclarationKind::none; event.attribute_default = AttributeDefault::none; event.parameter = false; event.external = false; event.has_public_id = false; event.has_system_id = false;
        event.ignorable_whitespace = false; event.in_dtd = false; event.source = loc.source; event.byte_offset = loc.byte_offset; event.line = loc.line; event.column = loc.column;
    }
    void charge(std::size_t n) {
        if (++entity_references > options.limits.entity_references || n > options.limits.entity_bytes || entity_bytes > options.limits.entity_bytes - n) fail(ErrorCode::resource_limit, "Entity expansion budget exceeded");
        entity_bytes += n;
    }
    ElementDecl* find_decl(SV name, bool create = false) {
        auto found = declarations.find(name); if (found != declarations.end()) return &found->second;
        if (!create) return nullptr;
        auto [inserted, unused] = declarations.try_emplace(Str(name, r), r);
        inserted->second.name = name; return &inserted->second;
    }
    Entity* find_entity(SV name, bool parameter = false) {
        auto& index = parameter ? parameter_index : general_index;
        auto found = index.find(name); return found == index.end() ? nullptr : &entities[found->second];
    }
    void check_name(SV name, bool qname = true) const {
        if (!options.namespaces) return;
        auto p = name.find(':');
        if (p == SV::npos) return;
        if (!qname || p == 0 || p + 1 == name.size() || name.find(':', p + 1) != SV::npos) fail(ErrorCode::namespace_error, "Invalid namespace-qualified name");
        std::size_t pos = p + 1; if (!name_start(codepoint(name, pos))) fail(ErrorCode::namespace_error, "Invalid local name");
    }
    SV binding(SV prefix) const {
        if (prefix == "xml") return xml_uri;
        auto found = namespace_index.find(prefix); return found == namespace_index.end() ? SV{} : SV(bindings[found->second].uri);
    }
    void expanded(SV name, Str& local, Str& uri, bool attribute = false) const {
        check_name(name); local = name; uri.clear(); if (!options.namespaces) return;
        auto colon = name.find(':');
        if (colon != SV::npos) {
            auto prefix = name.substr(0, colon); if (prefix == "xmlns") fail(ErrorCode::namespace_error, "xmlns cannot qualify an ordinary name");
            auto u = binding(prefix); if (u.empty()) fail(ErrorCode::namespace_error, "Undeclared namespace prefix");
            uri = u; local = name.substr(colon + 1);
        } else if (!attribute) uri = binding("");
    }
    Str external(const Entity& entity);
    Str normalize(SV value, bool attribute, std::size_t depth = 0);
    void validate_attribute(SV value, const AttrDecl& decl, bool instance);
    void declarations_complete();
    void parse_doctype();
    void parse_pi();
    void start_tag();
    void end_tag(SV name);
    bool emit_text();
    void expand_reference();
    bool markup_complete(char32_t c);
    bool process_markup();
    const Event* advance();
    const Event* next_dtd_event();
    Error capture(Error e) const {
        if (e.location.source.empty()) e.location = token_location.source.empty() ? location() : token_location;
        for (const auto& in : inputs) e.entity_context.emplace_back(in.name);
        return e;
    }
    template<class F> auto guarded(F&& f) -> decltype(f()) {
        using T = decltype(f());
        if (failure) return T(std::unexpected(*failure));
        try { return f(); }
        catch (const Failure& e) { failure = capture(e.error); }
        catch (const std::bad_alloc&) { failure = capture(Error{ErrorCode::resource_limit, "Parser allocation budget or upstream allocation exhausted", {}, {}}); }
        return T(std::unexpected(*failure));
    }
};

static Str entity_value(SV value, std::pmr::memory_resource* r) {
    Str out(r);
    for (std::size_t i = 0; i < value.size();) {
        if (value[i] == '&') {
            auto end = value.find(';', i + 1); if (end == SV::npos) fail(ErrorCode::syntax, "Unterminated entity reference in entity value");
            auto ref = value.substr(i + 1, end - i - 1);
            if (ref.starts_with('#')) utf8(out, charref(ref));
            else { Cursor c(ref); c.name(); if (!c.done()) fail(ErrorCode::syntax, "Whitespace in entity reference"); out.append(value.substr(i, end - i + 1)); }
            i = end + 1;
        } else out += value[i++];
    }
    return out;
}
static void encoding_declaration(SV name, Decoder::Encoding encoding, bool had_bom) {
    Str lower(std::pmr::get_default_resource());
    for (char c : name) lower += c >= 'A' && c <= 'Z' ? static_cast<char>(c + 32) : c;
    if (lower != "utf-8" && lower != "utf-16" && lower != "utf-16le" && lower != "utf-16be") fail(ErrorCode::unsupported_encoding, "Only UTF-8 and UTF-16 encodings are supported");
    if (lower == "utf-16" && !had_bom) fail(ErrorCode::syntax, "UTF-16 requires a byte order mark");
    bool valid = encoding == Decoder::Encoding::utf8 ? lower == "utf-8" :
        encoding == Decoder::Encoding::le ? lower == "utf-16" || lower == "utf-16le" : lower == "utf-16" || lower == "utf-16be";
    if (!valid) fail(ErrorCode::syntax, "Encoding declaration contradicts byte encoding");
}
static void xml_declaration(SV body, Decoder::Encoding encoding, bool external, bool& standalone, bool had_bom) {
    Cursor c(body); c.require_ws();
    bool version = false, enc = false, stand = false; int order = 0;
    while (!c.done()) {
        auto key = c.name(); c.ws(); c.need("="); c.ws(); auto value = c.literal();
        if (key == "version" && order == 0) {
            if (!value.starts_with("1.") || value.size() < 3 || !std::all_of(value.begin() + 2, value.end(), [](char ch) { return ch >= '0' && ch <= '9'; }) || value == "1.1") fail(ErrorCode::syntax, "Unsupported XML version");
            version = true; order = 1;
        } else if (key == "encoding" && order < 2) {
            if (!external && !version) fail(ErrorCode::syntax, "version must precede encoding");
            if (value.empty() || !((value[0] >= 'A' && value[0] <= 'Z') || (value[0] >= 'a' && value[0] <= 'z'))) fail(ErrorCode::syntax, "Invalid encoding name");
            for (char ch : value) if (!((ch >= 'A' && ch <= 'Z') || (ch >= 'a' && ch <= 'z') || (ch >= '0' && ch <= '9') || ch == '.' || ch == '_' || ch == '-')) fail(ErrorCode::syntax, "Invalid encoding name");
            encoding_declaration(value, encoding, had_bom); enc = true; order = 2;
        } else if (key == "standalone" && !external && version && order < 3) {
            if (value != "yes" && value != "no") fail(ErrorCode::syntax, "Invalid standalone value");
            standalone = value == "yes"; stand = true; order = 3;
        } else fail(ErrorCode::syntax, "Invalid XML declaration field or order");
        if (!c.done() && !c.ws()) fail(ErrorCode::syntax, "Missing whitespace in XML declaration");
    }
    (void)stand;
    if ((!external && !version) || (external && !enc)) fail(ErrorCode::syntax, "Incomplete XML declaration");
}
Str Engine::external(const Entity& entity) {
    if (!options.resolver) fail(ErrorCode::resolver, "An external resource requires an explicit resolver");
    auto result = options.resolver({entity.public_id, entity.system, entity.base});
    if (!result) throw Failure{result.error()};
    if (!result->source) fail(ErrorCode::resolver, "Resolver returned a null source");
    Decoder decoder(r, result->identity.empty() ? SV(entity.system) : SV(result->identity));
    Str out(r); std::array<std::byte, 8192> buffer;
    external_origin.gaps.clear(); bool first_unit = true; std::uint64_t previous_end = 0;
    for (;;) {
        auto n = result->source->read(buffer); if (!n) throw Failure{n.error()};
        if (*n > buffer.size()) fail(ErrorCode::resolver, "Source returned an invalid byte count");
        decoder.append(std::span(buffer).first(*n), *n == 0);
        while (auto u = decoder.next()) {
            if (first_unit) { external_origin.offset = u->offset; external_origin.line = u->line; external_origin.column = u->column; external_origin.encoding = decoder.encoding; first_unit = false; }
            else if (u->offset > previous_end) external_origin.gaps.push_back({out.size(), u->offset - previous_end});
            previous_end = u->offset + encoded_width(u->c, decoder.encoding); utf8(out, u->c);
        }
        if (!*n) break;
    }
    if (out.starts_with("<?xml") && out.size() > 5 && space(static_cast<unsigned char>(out[5]))) {
        auto end = out.find("?>"); if (end == SV::npos) fail(ErrorCode::syntax, "Unterminated external text declaration", decoder.location());
        bool ignored = false; xml_declaration(SV(out).substr(5, end - 5), decoder.encoding, true, ignored, decoder.had_bom);
        advance_origin(external_origin, out, end + 2); out.erase(0, end + 2);
    }
    if (!first_unit && decoder.offset > previous_end) external_origin.gaps.push_back({out.size(), decoder.offset - previous_end});
    last_external_identity = decoder.identity;
    return out;
}
Str Engine::normalize(SV value, bool attribute, std::size_t depth) {
    if (depth > options.limits.entity_depth) fail(ErrorCode::resource_limit, "Attribute entity nesting limit exceeded");
    Str out(r);
    for (std::size_t i = 0; i < value.size();) {
        char c = value[i++];
        if (c == '&') {
            auto end = value.find(';', i); if (end == SV::npos) fail(ErrorCode::syntax, "Unterminated attribute reference");
            auto ref = value.substr(i, end - i); i = end + 1;
            if (ref.starts_with('#')) { utf8(out, charref(ref)); continue; }
            if (ref == "lt") { out += '<'; continue; } if (ref == "gt") { out += '>'; continue; }
            if (ref == "amp") { out += '&'; continue; } if (ref == "apos") { out += '\''; continue; } if (ref == "quot") { out += '"'; continue; }
            Cursor name(ref); name.name(); if (!name.done()) fail(ErrorCode::syntax, "Whitespace in entity reference"); check_name(ref, false);
            auto* entity = find_entity(ref); if (!entity) fail(ErrorCode::syntax, "Undeclared entity in attribute");
            if (entity->external || !entity->notation.empty()) fail(ErrorCode::syntax, "External or unparsed entity in attribute");
            if (standalone && entity->external_markup) fail(ErrorCode::syntax, "Standalone document uses an externally declared entity");
            charge(entity->value.size());
            // Recursion is bounded even for an entity cycle; detect cycles explicitly
            // so they remain syntax failures rather than merely resource failures.
            // The shared active entity stack also covers nested normalize calls.
            for (auto& in : inputs) if (in.name == ref) fail(ErrorCode::syntax, "Recursive entity");
            if (inputs.size() >= options.limits.entity_depth) fail(ErrorCode::resource_limit, "Entity nesting limit exceeded");
            inputs.emplace_back(r, entity->base, ref, elements.size());
            auto expanded_value = normalize(entity->value, attribute, depth + 1);
            inputs.pop_back(); out += expanded_value;
        } else {
            if (attribute && c == '<') fail(ErrorCode::syntax, "Literal '<' in attribute value");
            out += attribute && (c == '\t' || c == '\n' || c == '\r') ? ' ' : c;
        }
    }
    return out;
}

struct BuildInfo {
    bool nullable = false; Indices first, last;
    explicit BuildInfo(std::pmr::memory_resource* r) : first(r), last(r) {}
};
static void merge(Indices& into, const Indices& from) {
    for (auto p : from) if (std::find(into.begin(), into.end(), p) == into.end()) into.push_back(p);
}
class ModelBuilder {
    Engine& e; Cursor& c; Model& m; std::size_t depth = 0;
    BuildInfo particle() {
        if (++depth > e.options.limits.element_depth) fail(ErrorCode::resource_limit, "DTD content-model nesting limit exceeded");
        BuildInfo b(e.r);
        if (c.take("(")) {
            c.ws(); b = particle(); c.ws();
            char sep = 0;
            while (c.at(",") || c.at("|")) {
                char now = c.s[c.i++]; if (sep && sep != now) fail(ErrorCode::syntax, "Mixed separators in content-model group"); sep = now;
                c.ws(); auto rhs = particle(); c.ws();
                if (sep == ',') {
                    for (auto p : b.last) merge(m.follow[p], rhs.first);
                    if (b.nullable) merge(b.first, rhs.first);
                    if (rhs.nullable) merge(b.last, rhs.last); else b.last = std::move(rhs.last);
                    b.nullable = b.nullable && rhs.nullable;
                } else { merge(b.first, rhs.first); merge(b.last, rhs.last); b.nullable = b.nullable || rhs.nullable; }
            }
            c.need(")");
        } else {
            auto name = c.name(); e.check_name(name);
            if (m.symbols.size() >= e.options.limits.model_positions) fail(ErrorCode::resource_limit, "DTD content-model position limit exceeded");
            auto p = m.symbols.size(); m.symbols.emplace_back(name); m.follow.emplace_back(); b.first.push_back(p); b.last.push_back(p);
        }
        if (c.take("*")) { for (auto p : b.last) merge(m.follow[p], b.first); b.nullable = true; }
        else if (c.take("+")) { for (auto p : b.last) merge(m.follow[p], b.first); }
        else if (c.take("?")) b.nullable = true;
        --depth; return b;
    }
public:
    ModelBuilder(Engine& engine, Cursor& cursor, Model& model) : e(engine), c(cursor), m(model) {}
    void build() {
        if (c.take("EMPTY")) { m.kind = Model::empty; return; }
        if (c.take("ANY")) { m.kind = Model::any; return; }
        auto save = c.i; c.need("("); c.ws();
        if (c.take("#PCDATA")) {
            m.kind = Model::mixed; c.ws();
            while (c.take("|")) {
                c.ws(); auto name = c.name(); e.check_name(name);
                if (m.symbols.size() >= e.options.limits.model_positions) fail(ErrorCode::resource_limit, "DTD mixed-content position limit exceeded");
                e.validity(m.mixed_names.insert(Str(name, e.r)).second, "Duplicate mixed-content element");
                m.symbols.emplace_back(name); c.ws();
            }
            c.need(")"); if (!m.symbols.empty()) c.need("*"); else c.take("*");
            return;
        }
        c.i = save; m.kind = Model::children; auto b = particle();
        m.end = m.symbols.size(); m.symbols.emplace_back(""); m.follow.emplace_back();
        for (auto p : b.last) m.follow[p].push_back(m.end);
        m.first = std::move(b.first); if (b.nullable) m.first.push_back(m.end);
        auto deterministic = [&](const Indices& indices) {
            std::pmr::unordered_set<SV> names(e.r);
            for (auto p : indices) if (!names.insert(m.symbols[p]).second) e.validity(false, "Nondeterministic DTD content model");
        };
        deterministic(m.first); for (const auto& f : m.follow) deterministic(f);
    }
};
class DtdParser {
    struct Frame {
        Str value, identity, name; std::size_t pos = 0, serial = 0;
        bool external = false, parameter = false, declsep = false;
        Origin origin; std::size_t gap_cursor = 0, padding = 0;
        Frame(SV v, SV id, SV n, bool ext, bool pe, std::size_t seq, std::pmr::memory_resource* r)
          : value(v, r), identity(id, r), name(n, r), serial(seq), external(ext), parameter(pe), origin(r) {}
    };
    struct Section { std::size_t serial; bool declsep; };
    Engine& e; Vec<Frame> frames; Vec<Section> conditional_origins; Location last_location; std::size_t serial = 0, conditionals = 0;
    Location current_location() const {
        if (frames.empty()) return last_location;
        const auto& f = frames.back(); return {std::string(f.identity), f.origin.offset, f.origin.line, f.origin.column};
    }
    void set_origin(Frame& f, const Origin& origin) {
        f.origin.offset = origin.offset; f.origin.line = origin.line; f.origin.column = origin.column; f.origin.encoding = origin.encoding; f.origin.gaps = origin.gaps;
    }
    void pop() { while (!frames.empty() && frames.back().pos == frames.back().value.size()) { auto& f = frames.back(); while (f.gap_cursor < f.origin.gaps.size() && f.origin.gaps[f.gap_cursor].position == f.pos) f.origin.offset += f.origin.gaps[f.gap_cursor++].bytes; last_location = current_location(); frames.pop_back(); } }
    char peek() { pop(); return frames.empty() ? '\0' : frames.back().value[frames.back().pos]; }
    char get() {
        char c = peek(); if (!c) return c;
        auto& f = frames.back();
        while (f.gap_cursor < f.origin.gaps.size() && f.origin.gaps[f.gap_cursor].position == f.pos) f.origin.offset += f.origin.gaps[f.gap_cursor++].bytes;
        if (!(f.padding && (f.pos == 0 || f.pos + 1 == f.value.size())) && (static_cast<unsigned char>(c) & 0xc0) != 0x80) {
            auto at = f.pos; auto cp = codepoint(f.value, at); f.origin.offset += encoded_width(cp, f.origin.encoding);
            if (cp == '\n') { ++f.origin.line; f.origin.column = 1; } else ++f.origin.column;
        }
        ++f.pos; return c;
    }
    bool at(SV v) { pop(); return !frames.empty() && SV(frames.back().value).substr(frames.back().pos).starts_with(v); }
    bool take(SV v) { if (!at(v)) return false; for (std::size_t i = 0; i < v.size(); ++i) get(); return true; }
    void need(SV v) { if (!take(v)) fail(ErrorCode::syntax, "Unexpected DTD token"); }
    bool ws() { bool found = false; while (space(static_cast<unsigned char>(peek()))) { get(); found = true; } return found; }
    bool is_ref() { pop(); if (frames.empty()) return false; auto& f = frames.back(); return f.pos + 1 < f.value.size() && f.value[f.pos] == '%' && !space(static_cast<unsigned char>(f.value[f.pos + 1])); }
    void expand(bool padding, bool declsep = false) {
        e.parameter_seen = true;
        auto& f = frames.back(); auto start = f.pos;
        auto end = f.value.find(';', start + 1); if (end == Str::npos) fail(ErrorCode::syntax, "Unterminated parameter entity reference");
        Str name(SV(f.value).substr(start + 1, end - start - 1), e.r);
        Cursor nc(name); nc.name(); if (!nc.done()) fail(ErrorCode::syntax, "Whitespace in parameter entity reference"); e.check_name(name, false);
        auto reference_location = current_location();
        for (std::size_t j = start; j <= end; ++j) get();
        for (const auto& frame : frames) if (frame.parameter && frame.name == name) fail(ErrorCode::syntax, "Recursive parameter entity");
        if (frames.size() > e.options.limits.entity_depth) fail(ErrorCode::resource_limit, "Parameter entity nesting limit exceeded");
        auto* ent = e.find_entity(name, true); if (!ent) fail(ErrorCode::syntax, "Undeclared parameter entity");
        bool external = f.external || ent->external;
        Str id(f.identity, e.r);
        Str value = ent->external ? e.external(*ent) : Str(ent->value, e.r);
        if (ent->external) id = e.last_external_identity;
        e.charge(value.size());
        if (padding) { value.insert(value.begin(), ' '); value += ' '; }
        frames.emplace_back(value, id, name, external, true, ++serial, e.r);
        frames.back().declsep = declsep;
        if (ent->external) set_origin(frames.back(), e.external_origin);
        else { auto& origin = frames.back().origin; origin.offset = reference_location.byte_offset; origin.line = reference_location.line; origin.column = reference_location.column; }
        if (padding) { frames.back().padding = 1; for (auto& g : frames.back().origin.gaps) ++g.position; }
    }
    bool section_open(std::size_t origin) const {
        return std::any_of(frames.begin(), frames.end(), [&](const Frame& frame) { return frame.serial == origin; });
    }
    // A DeclSep parameter entity must expand to complete external-subset markup,
    // so its conditional section cannot survive that frame. A delimiter that
    // itself occupies some other DeclSep entity is the same well-formedness
    // error. Splitting a delimiter through a parameter entity in the section
    // header is only the validity constraint Proper Conditional Section/PE Nesting.
    void conditional_boundary(std::size_t origin, bool origin_declsep) {
        if (frames.empty()) fail(ErrorCode::syntax, "Unterminated conditional section");
        if (frames.back().serial == origin) return;
        if ((origin_declsep && !section_open(origin)) || frames.back().declsep)
            fail(ErrorCode::syntax, "Parameter entity at declaration separator is not balanced");
        e.validity(false, "Conditional section crosses parameter entity boundary");
    }
    void external_id(Cursor& c, Entity& ent, bool notation = false) {
        if (c.take("SYSTEM")) { ent.has_system = true; c.require_ws(); ent.system = c.literal(); }
        else if (c.take("PUBLIC")) {
            ent.has_public = true; c.require_ws(); ent.public_id = c.literal();
            for (char ch : ent.public_id) if (!(ch == 0x20 || ch == 0xd || ch == 0xa || (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') || (ch >= '0' && ch <= '9') || SV("-'()+,./:=?;!*#@$_%").find(static_cast<char>(ch)) != SV::npos)) fail(ErrorCode::syntax, "Invalid PubidChar");
            bool separated = c.ws();
            if (c.at("\"") || c.at("'")) { if (!separated) fail(ErrorCode::syntax, "Missing whitespace before system identifier"); ent.has_system = true; ent.system = c.literal(); }
            else if (!notation) fail(ErrorCode::syntax, "PUBLIC requires a system identifier");
        } else fail(ErrorCode::syntax, "Expected external identifier");
        for (auto& ch : ent.public_id) if (ch == '\n' || ch == '\r') ch = ' ';
        ent.public_id = collapse(ent.public_id, e.r);
        if (ent.system.find('#') != Str::npos) fail(ErrorCode::syntax, "Fragment in system identifier");
    }
    void declaration(SV value, bool external_markup, SV base) {
        Cursor c(value); c.need("<!");
        if (c.take("ELEMENT")) {
            c.require_ws(); auto name = c.name(); e.check_name(name); c.require_ws();
            auto* declaration = e.find_decl(name, true); bool duplicate = declaration->declared;
            ElementDecl parsed(e.r); parsed.name = name; parsed.declared = true; parsed.external = external_markup;
            ModelBuilder builder(e, c, parsed.model); builder.build(); c.ws(); c.need(">"); c.finish();
            e.validity(!duplicate, "Duplicate element declaration");
            if (!duplicate) { parsed.attrs = std::move(declaration->attrs); parsed.attr_index = std::move(declaration->attr_index); *declaration = std::move(parsed); }
        } else if (c.take("ATTLIST")) {
            c.require_ws(); auto element = c.name(); e.check_name(element); auto* declaration = e.find_decl(element, true);
            for (;;) {
                bool separated = c.ws(); if (c.take(">")) break;
                if (!separated) fail(ErrorCode::syntax, "Missing whitespace in ATTLIST");
                AttrDecl d(e.r); d.external = external_markup; d.name = c.name(); e.check_name(d.name); c.require_ws();
                if (c.take("NOTATION")) { d.type = "NOTATION"; c.require_ws(); }
                else if (c.at("(")) d.type = "ENUMERATION";
                else { d.type = c.name(); if (d.type != "CDATA" && d.type != "ID" && d.type != "IDREF" && d.type != "IDREFS" && d.type != "ENTITY" && d.type != "ENTITIES" && d.type != "NMTOKEN" && d.type != "NMTOKENS") fail(ErrorCode::syntax, "Unknown attribute type"); }
                if (d.type == "NOTATION" || d.type == "ENUMERATION") {
                    c.need("("); c.ws();
                    for (;;) {
                        auto n = c.name(d.type == "ENUMERATION");
                        e.validity(d.choices.insert(Str(n, e.r)).second, "Duplicate attribute enumeration token");
                        d.enumeration.emplace_back(n); c.ws(); if (!c.take("|")) break; c.ws();
                    }
                    c.need(")");
                }
                c.require_ws();
                if (c.take("#REQUIRED")) d.mode = AttrDecl::required;
                else if (c.take("#IMPLIED")) d.mode = AttrDecl::implied;
                else {
                    d.mode = AttrDecl::normal;
                    if (c.take("#FIXED")) { d.mode = AttrDecl::fixed; c.require_ws(); }
                    d.value = e.normalize(c.literal(), true);
                    if (d.type != "CDATA") d.value = collapse(d.value, e.r);
                }
                if (d.name == "xml:space") e.validity(d.type == "ENUMERATION" && std::all_of(d.enumeration.begin(), d.enumeration.end(), [](const auto& n) { return n == "default" || n == "preserve"; }), "xml:space must enumerate default and/or preserve");
                e.validity(d.type != "ID" || d.mode == AttrDecl::required || d.mode == AttrDecl::implied, "ID attribute cannot have a default");
                auto& attrs = declaration->attrs;
                auto& index = declaration->attr_index;
                if (!index.contains(d.name)) { index.emplace(Str(d.name, e.r), attrs.size()); attrs.push_back(std::move(d)); }
            }
            c.finish();
        } else if (c.take("ENTITY")) {
            c.require_ws(); Entity entity(e.r); entity.base = base; entity.external_markup = external_markup;
            if (c.take("%")) { entity.parameter = true; c.require_ws(); }
            entity.name = c.name(); e.check_name(entity.name, false); c.require_ws();
            if (c.at("\"") || c.at("'")) entity.value = entity_value(c.literal(), e.r);
            else { entity.external = true; external_id(c, entity); }
            bool separated = c.ws();
            if (!entity.parameter && entity.external && c.take("NDATA")) { if (!separated) fail(ErrorCode::syntax, "Missing whitespace before NDATA"); c.require_ws(); entity.notation = c.name(); e.check_name(entity.notation, false); c.ws(); }
            c.need(">"); c.finish();
            if (!entity.parameter && (entity.name == "lt" || entity.name == "amp" || entity.name == "gt" || entity.name == "apos" || entity.name == "quot")) {
                char32_t expected = entity.name == "lt" ? '<' : entity.name == "amp" ? '&' : entity.name == "gt" ? '>' : entity.name == "apos" ? '\'' : '"';
                bool valid = false;
                if (!entity.external) {
                    if (entity.name != "lt" && entity.name != "amp" && entity.value.size() == 1 && static_cast<unsigned char>(entity.value[0]) == expected) valid = true;
                    else if (entity.value.starts_with("&#") && entity.value.ends_with(';')) valid = charref(SV(entity.value).substr(1, entity.value.size() - 2)) == expected;
                }
                if (!valid) fail(ErrorCode::syntax, "Invalid predefined entity declaration");
            }
            if (!e.find_entity(entity.name, entity.parameter)) {
                auto& index = entity.parameter ? e.parameter_index : e.general_index; index.emplace(Str(entity.name, e.r), e.entities.size()); e.entities.push_back(std::move(entity));
            }
        } else if (c.take("NOTATION")) {
            c.require_ws(); auto name = c.name(); e.check_name(name, false); c.require_ws(); Entity id(e.r); external_id(c, id, true); c.ws(); c.need(">"); c.finish();
            e.validity(e.notation_names.insert(Str(name, e.r)).second, "Duplicate notation declaration"); e.notations.emplace_back(name, id.system, id.public_id, id.has_public, id.has_system, e.r);
        } else fail(ErrorCode::syntax, "Unknown DTD declaration");
    }
public:
    explicit DtdParser(Engine& engine) : e(engine), frames(engine.r), conditional_origins(engine.r) {}
    void parse(SV value, bool external, SV identity, const Origin& source_origin) {
        frames.emplace_back(value, identity, "", external, false, ++serial, e.r); set_origin(frames.back(), source_origin);
        try {
        while (peek()) {
            if (!conditional_origins.empty() && conditional_origins.back().declsep && !section_open(conditional_origins.back().serial))
                fail(ErrorCode::syntax, "Parameter entity at declaration separator is not balanced");
            if (ws()) continue;
            if (peek() == '%') { expand(true, true); continue; }
            if (at("<!--")) {
                auto origin = frames.back().serial; need("<!--");
                Str comment(e.r);
                while (!at("-->")) { char ch = get(); if (!ch) fail(ErrorCode::syntax, "Unterminated DTD comment"); comment += ch; }
                if (frames.back().serial != origin) fail(ErrorCode::syntax, "Comment crosses parameter entity boundary");
                need("-->"); if (comment.find("--") != Str::npos || ends(comment, "-")) fail(ErrorCode::syntax, "Double hyphen in comment");
                e.dtd_misc.emplace_back(EventKind::comment, "", comment, e.r); continue;
            }
            if (at("<?")) {
                auto pi_origin = frames.back().serial; need("<?");
                Str pi(e.r); while (!at("?>")) { char ch = get(); if (!ch) fail(ErrorCode::syntax, "Unterminated DTD processing instruction"); pi += ch; }
                if (frames.back().serial != pi_origin) fail(ErrorCode::syntax, "PI crosses parameter entity boundary");
                need("?>"); Cursor pc(pi); auto target = pc.name(); e.check_name(target, false);
                Str lower(target, e.r); for (auto& ch : lower) if (ch >= 'A' && ch <= 'Z') ch = static_cast<char>(ch + 32);
                if (lower == "xml") fail(ErrorCode::syntax, "Reserved processing-instruction target");
                if (!pc.done() && !pc.ws()) fail(ErrorCode::syntax, "Missing PI whitespace");
                e.dtd_misc.emplace_back(EventKind::processing_instruction, target, pc.s.substr(pc.i), e.r); continue;
            }
            if (at("<![")) {
                const auto conditional_origin = frames.back().serial;
                const bool opener_declsep = frames.back().declsep;
                bool ext = frames.back().external; if (!ext) fail(ErrorCode::syntax, "Conditional section in internal subset");
                need("<!["); ws(); if (peek() == '%') expand(true); ws();
                bool include = take("INCLUDE"); if (!include) need("IGNORE"); ws();
                // Whitespace can exhaust the input stack; require '[' before reading its frame.
                need("["); conditional_boundary(conditional_origin, opener_declsep);
                if (include) {
                    conditional_origins.push_back({conditional_origin, opener_declsep});
                    if (++conditionals > e.options.limits.element_depth) fail(ErrorCode::resource_limit, "Conditional section depth exceeded");
                } else {
                    std::size_t nesting = 1;
                    while (nesting) {
                        pop();
                        conditional_boundary(conditional_origin, opener_declsep);
                        if (take("<![")) ++nesting;
                        else if (take("]]>")) --nesting;
                        else if (!get()) fail(ErrorCode::syntax, "Unterminated ignored conditional section");
                    }
                }
                continue;
            }
            if (at("]]>")) {
                if (!conditionals) fail(ErrorCode::syntax, "Unexpected conditional-section end");
                const auto opener = conditional_origins.back();
                conditional_boundary(opener.serial, opener.declsep);
                conditional_origins.pop_back(); need("]]>"); --conditionals; continue;
            }
            if (!at("<!")) fail(ErrorCode::syntax, "Expected DTD declaration");
            const auto origin = frames.back().serial;
            const bool origin_declsep = frames.back().declsep;
            const bool ext = frames.back().external || frames.back().parameter;
            Str base(frames.back().identity, e.r), decl(e.r); char quote = 0; bool entity_literal = false;
            std::size_t quote_origin = 0; Vec<std::size_t> groups(e.r);
            for (;;) {
                char ch = peek(); if (!ch) fail(ErrorCode::syntax, "Unterminated DTD declaration");
                if (ch == '%' && is_ref() && (!quote || entity_literal)) {
                    if (!frames.back().external) fail(ErrorCode::syntax, "Parameter entity within an internal-subset declaration");
                    expand(!quote); continue;
                }
                auto end_origin = frames.back().serial; ch = get(); decl += ch;
                if (quote) {
                    if (ch == quote && end_origin == quote_origin) quote = 0;
                    else if (ch == quote) { decl.pop_back(); decl += ch == '"' ? "&#34;" : "&#39;"; }
                }
                else if (ch == '\'' || ch == '"') {
                    quote = ch; quote_origin = end_origin; entity_literal = false;
                    if (decl.starts_with("<!ENTITY")) {
                        Cursor prefix(SV(decl).substr(0, decl.size() - 1)); prefix.need("<!ENTITY"); prefix.require_ws(); if (prefix.take("%")) prefix.require_ws(); prefix.name(); prefix.ws(); entity_literal = prefix.done();
                    }
                } else if (ch == '(' && (decl.starts_with("<!ELEMENT") || decl.starts_with("<!ATTLIST"))) groups.push_back(end_origin);
                else if (ch == ')' && !groups.empty()) { e.validity(groups.back() == end_origin, "Content-model group crosses parameter entity boundaries"); groups.pop_back(); }
                else if (ch == '>') { if (origin_declsep && origin != end_origin) fail(ErrorCode::syntax, "Parameter entity at declaration separator is not balanced"); e.validity(origin == end_origin, "Declaration crosses parameter entity boundaries"); break; }
            }
            declaration(decl, ext, base);
        }
        if (conditionals) fail(ErrorCode::syntax, "Unterminated conditional section");
        } catch (Failure& failure) {
            if (failure.error.location.source.empty()) failure.error.location = current_location();
            for (const auto& f : frames) if (f.parameter) failure.error.entity_context.emplace_back(f.name);
            throw;
        }
    }
};

void Engine::validate_attribute(SV value, const AttrDecl& decl, bool instance) {
    if (!validating() || decl.type == "CDATA") return;
    if (decl.type == "ENUMERATION" || decl.type == "NOTATION") {
        validity(decl.choices.contains(value), "Attribute is outside its enumeration");
        if (decl.type == "NOTATION") validity(notation_names.contains(value), "Undeclared notation in attribute");
        return;
    }
    const bool multiple = decl.type == "IDREFS" || decl.type == "ENTITIES" || decl.type == "NMTOKENS";
    const bool token_type = decl.type == "NMTOKEN" || decl.type == "NMTOKENS";
    Cursor c(value); std::size_t count = 0;
    while (!c.done()) {
        auto start = c.i;
        // Invalid lexical forms here are validity failures, not XML syntax failures.
        std::size_t j = c.i; auto cp = codepoint(c.s, j);
        validity(token_type ? name_char(cp) : name_start(cp), "Invalid tokenized attribute value");
        c.i = j;
        while (!c.done() && c.s[c.i] != ' ') { j = c.i; cp = codepoint(c.s, j); validity(name_char(cp), "Invalid tokenized attribute value"); c.i = j; }
        auto item = c.s.substr(start, c.i - start); ++count;
        if (!token_type && options.namespaces) validity(item.find(':') == SV::npos, "Colon in namespace-valid attribute token");
        if (decl.type == "ID" && instance) validity(ids.insert(Str(item, r)).second, "Duplicate ID");
        else if ((decl.type == "IDREF" || decl.type == "IDREFS") && instance) refs.insert(Str(item, r));
        else if (instance && (decl.type == "ENTITY" || decl.type == "ENTITIES")) {
            auto* entity = find_entity(item); validity(entity && !entity->notation.empty(), "ENTITY attribute must name an unparsed entity");
        }
        if (!c.done()) { c.need(" "); validity(!c.done(), "Empty attribute token"); }
    }
    validity(count > 0 && (multiple || count == 1), "Wrong number of attribute tokens");
}
void Engine::declarations_complete() {
    if (!validating()) return;
    for (const auto& ent : entities) if (!ent.notation.empty()) validity(notation_names.contains(ent.notation), "Unparsed entity uses an undeclared notation");
    for (const auto& declaration : declarations) {
        const auto& elem = declaration.second;
        std::size_t id_count = 0, notation_count = 0;
        for (const auto& attr : elem.attrs) {
            id_count += attr.type == "ID"; notation_count += attr.type == "NOTATION";
            if (attr.mode == AttrDecl::normal || attr.mode == AttrDecl::fixed) validate_attribute(attr.value, attr, false);
            if (attr.type == "NOTATION") for (const auto& n : attr.enumeration) validity(notation_names.contains(n), "Undeclared notation in attribute declaration");
        }
        validity(id_count <= 1, "More than one ID attribute on an element type");
        validity(notation_count <= 1, "More than one NOTATION attribute on an element type");
        validity(!notation_count || elem.model.kind != Model::empty, "NOTATION attribute on EMPTY element");
    }
}
void Engine::parse_doctype() {
    if (doctype_seen || root_seen) fail(ErrorCode::syntax, "DOCTYPE must occur once before the root element");
    doctype_seen = true; prolog_touched = true;
    Cursor c(token); c.need("<!DOCTYPE"); c.require_ws(); root_name = c.name(); check_name(root_name);
    bool separated = c.ws(); Entity external_subset(r); external_subset.base = main.identity;
    if (c.take("SYSTEM")) { external_subset.external = true; external_subset.has_system = true; if (!separated) fail(ErrorCode::syntax, "Missing DOCTYPE whitespace"); c.require_ws(); external_subset.system = c.literal(); c.ws(); }
    else if (c.take("PUBLIC")) {
        external_subset.external = true; external_subset.has_public = true; external_subset.has_system = true;
        if (!separated) fail(ErrorCode::syntax, "Missing DOCTYPE whitespace"); c.require_ws(); external_subset.public_id = c.literal(); c.require_ws(); external_subset.system = c.literal(); c.ws();
        for (char ch : external_subset.public_id) if (!(ch == 0x20 || ch == 0xd || ch == 0xa || (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') || (ch >= '0' && ch <= '9') || SV("-'()+,./:=?;!*#@$_%").find(static_cast<char>(ch)) != SV::npos)) fail(ErrorCode::syntax, "Invalid public identifier");
    }
    for (auto& ch : external_subset.public_id) if (ch == '\n' || ch == '\r') ch = ' ';
    external_subset.public_id = collapse(external_subset.public_id, r);
    if (external_subset.system.find('#') != Str::npos) fail(ErrorCode::syntax, "Fragment in system identifier");
    if (c.take("[")) {
        auto end = SV(token).rfind(']'); if (end == SV::npos || end < c.i) fail(ErrorCode::syntax, "Unterminated internal DTD subset");
        Origin origin(r); origin.offset = token_origin.offset; origin.line = token_origin.line; origin.column = token_origin.column; origin.encoding = token_origin.encoding; origin.gaps = token_origin.gaps; advance_origin(origin, token, c.i);
        DtdParser parser(*this); parser.parse(SV(token).substr(c.i, end - c.i), false, main.identity, origin);
        c.i = end + 1; c.ws();
    }
    c.need(">"); c.finish();
    if (external_subset.external) {
        external_subset_seen = true;
        auto subset = external(external_subset); Str identity(last_external_identity, r); DtdParser parser(*this); parser.parse(subset, true, identity, external_origin);
    }
    declarations_complete(); reset_event(EventKind::doctype, token_location); event.name = root_name;
    event.text = token; dtd_events_pending = true;
}
void Engine::parse_pi() {
    Cursor c(SV(token).substr(2, token.size() - 4)); auto target = c.name(); check_name(target, false);
    Str lower(target, r); for (char& ch : lower) if (ch >= 'A' && ch <= 'Z') ch = static_cast<char>(ch + 32);
    if (lower == "xml") {
        if (target != "xml" || !inputs.empty() || declaration_seen || prolog_touched || root_seen) fail(ErrorCode::syntax, "Misplaced XML declaration");
        xml_declaration(c.s.substr(c.i), main.encoding, false, standalone, main.had_bom); declaration_seen = true;
        event.kind = EventKind::declaration; event.declaration_kind = DeclarationKind::xml; event.name = "xml"; event.text = c.s.substr(c.i);
    } else {
        if (!c.done() && !c.ws()) fail(ErrorCode::syntax, "Whitespace required after PI target");
        event.kind = EventKind::processing_instruction; event.name = target; event.text = c.s.substr(c.i); prolog_touched = true;
    }
}
void Engine::start_tag() {
    if (root_closed) fail(ErrorCode::syntax, "Multiple document elements");
    Cursor c(token); c.need("<"); auto name = c.name(); check_name(name);
    reset_event(EventKind::start_element, token_location); event.name = name;
    auto declaration = find_decl(name);
    validity(declaration && declaration->declared, "Element type is undeclared");
    const ElementDecl* decl = declaration;
    bool empty = false;
    SmallSet<SV> provided(r);
    for (;;) {
        bool separated = c.ws(); if (c.take("/>")) { empty = true; break; } if (c.take(">")) break;
        if (!separated) fail(ErrorCode::syntax, "Missing whitespace before attribute");
        auto attr_name = c.name(); check_name(attr_name); c.ws(); c.need("="); c.ws(); auto literal = c.literal();
        if (!provided.insert(attr_name)) fail(ErrorCode::syntax, "Duplicate attribute");
        event.attributes.emplace_back(r); auto& attr = event.attributes.back(); attr.name = attr_name; attr.value = normalize(literal, true); attr.type = "CDATA";
    }
    c.finish();
    if (!root_seen) { validity(doctype_seen, "DTD validation requires a DOCTYPE"); validity(!doctype_seen || root_name == name, "Root element differs from DOCTYPE"); root_seen = true; }
    if (elements.size() >= options.limits.element_depth) fail(ErrorCode::resource_limit, "Element nesting limit exceeded");
    if (validating() && !elements.empty()) {
        auto& parent = elements.back(); const auto& model = parent.declaration->model;
        if (model.kind == Model::empty) validity(false, "Child element in EMPTY content");
        else if (model.kind == Model::mixed) validity(model.mixed_names.contains(name), "Child not allowed in mixed content");
        else if (model.kind == Model::children) {
            auto p = std::find_if(parent.allowed.begin(), parent.allowed.end(), [&](auto pos) { return model.symbols[pos] == name; });
            validity(p != parent.allowed.end(), "Child violates element content model"); parent.allowed = model.follow[*p];
        }
    }
    if (decl) {
        for (auto& attr : event.attributes) {
            auto found = decl->attr_index.find(attr.name);
            validity(found != decl->attr_index.end(), "Attribute is undeclared");
            if (found == decl->attr_index.end()) continue;
            const auto* d = &decl->attrs[found->second];
            attr.type = d->type;
            if (d->type != "CDATA") {
                auto normalized = collapse(attr.value, r);
                validity(!standalone || !d->external || normalized == attr.value, "External declaration changes standalone attribute normalization");
                attr.value = std::move(normalized);
            }
            validity(d->mode != AttrDecl::fixed || attr.value == d->value, "Attribute differs from #FIXED value");
            validate_attribute(attr.value, *d, true);
        }
        for (const auto& d : decl->attrs) {
            if (provided.contains(d.name)) continue;
            validity(d.mode != AttrDecl::required, "Required attribute missing");
            if (d.mode == AttrDecl::normal || d.mode == AttrDecl::fixed) {
                validity(!standalone || !d.external, "External default attribute in standalone document");
                event.attributes.emplace_back(r); auto& attr = event.attributes.back();
                attr.name = d.name; attr.type = d.type; attr.value = d.value; attr.defaulted = true; validate_attribute(attr.value, d, true);
            }
        }
    } else validity(event.attributes.empty(), "Undeclared attributes");
    const auto ns_start = bindings.size();
    if (options.namespaces) {
        for (auto& attr : event.attributes) {
            SV n = attr.name;
            if (n == "xmlns" || n.starts_with("xmlns:")) {
                SV prefix = n == "xmlns" ? SV{} : n.substr(6); SV uri = attr.value;
                if (prefix == "xmlns" || uri == xmlns_uri || (prefix == "xml" && uri != xml_uri) || (prefix != "xml" && uri == xml_uri) || (!prefix.empty() && uri.empty())) fail(ErrorCode::namespace_error, "Illegal namespace binding");
                auto found = namespace_index.find(prefix);
                auto previous = found == namespace_index.end() ? static_cast<std::size_t>(-1) : found->second;
                bindings.emplace_back(prefix, uri, r); bindings.back().previous = previous;
                namespace_index.insert_or_assign(Str(prefix, r), bindings.size() - 1);
            }
        }
    }
    expanded(name, event.local_name, event.namespace_uri);
    SmallSet<ExpandedName, ExpandedNameHash> attr_keys(r, event.attributes.size());
    for (auto& attr : event.attributes) {
        if (options.namespaces && (attr.name == "xmlns" || attr.name.starts_with("xmlns:"))) { attr.namespace_uri = xmlns_uri; attr.local_name = attr.name == "xmlns" ? SV("xmlns") : SV(attr.name).substr(6); }
        else expanded(attr.name, attr.local_name, attr.namespace_uri, true);
        if (!attr_keys.insert({attr.namespace_uri, attr.local_name})) fail(ErrorCode::namespace_error, "Duplicate expanded attribute name");
    }
    elements.emplace_back(r); auto& open = elements.back(); open.name = name; open.declaration = declaration; open.namespace_start = ns_start;
    if (validating() && decl && decl->model.kind == Model::children) open.allowed = decl->model.first;
    empty_close = empty;
}
void Engine::end_tag(SV name) {
    if (elements.empty() || elements.back().name != name) fail(ErrorCode::syntax, "Mismatched end tag");
    if (!inputs.empty() && elements.size() <= inputs.back().entry_depth) fail(ErrorCode::syntax, "Entity closes an element from another entity");
    auto& open = elements.back();
    if (validating()) {
        const auto& model = open.declaration->model;
        if (model.kind == Model::children) validity(std::find(open.allowed.begin(), open.allowed.end(), model.end) != open.allowed.end(), "Incomplete element content");
    }
    // name can refer to open.name; copy it before popping the stack.
    reset_event(EventKind::end_element, token_location); event.name = name; expanded(name, event.local_name, event.namespace_uri);
    while (bindings.size() > open.namespace_start) {
        const auto& b = bindings.back();
        if (b.previous == static_cast<std::size_t>(-1)) namespace_index.erase(b.prefix);
        else namespace_index.find(b.prefix)->second = b.previous;
        bindings.pop_back();
    } elements.pop_back(); if (elements.empty()) root_closed = true;
}
bool Engine::emit_text() {
    try {
    if (text.empty()) return false;
    const bool whitespace = std::all_of(text.begin(), text.end(), [](unsigned char ch) { return space(ch); });
    if (elements.empty()) {
        if (!whitespace) fail(ErrorCode::syntax, "Text outside the document element", text_location);
        prolog_touched = true; text.clear(); return false;
    }
    bool ignorable = false;
    if (validating()) {
        const auto& decl = *elements.back().declaration; const auto& model = decl.model;
        validity(model.kind != Model::empty, "Character data in EMPTY element");
        if (model.kind == Model::children) { validity(whitespace, "Character data in element-only content"); ignorable = whitespace; validity(!standalone || !decl.external || !whitespace, "External element declaration affects standalone whitespace"); }
    }
    reset_event(EventKind::text, text_location); event.text = text; event.ignorable_whitespace = ignorable; text.clear(); return true;
    } catch (Failure& failure) {
        if (failure.error.location.source.empty()) failure.error.location = text_location;
        throw;
    }
}

void Engine::expand_reference() {
    SV ref = reference;
    if (validating() && !elements.empty()) {
        const auto kind = elements.back().declaration->model.kind;
        validity(kind != Model::empty, "Reference in EMPTY content");
        if (ref.starts_with('#')) validity(kind != Model::children, "Character reference in element-only content");
    }
    if (elements.empty()) fail(ErrorCode::syntax, "Reference outside document element");
    if (ref.starts_with('#')) { utf8(text, charref(ref)); return; }
    if (ref == "lt") { text += '<'; return; } if (ref == "gt") { text += '>'; return; } if (ref == "amp") { text += '&'; return; }
    if (ref == "apos") { text += '\''; return; } if (ref == "quot") { text += '"'; return; }
    Cursor c(ref); c.name(); if (!c.done()) fail(ErrorCode::syntax, "Whitespace in entity reference"); check_name(ref, false);
    auto* ent = find_entity(ref); if (!ent) {
        if (!standalone && (external_subset_seen || parameter_seen)) { validity(false, "Undeclared general entity"); skipped_pending = true; return; }
        fail(ErrorCode::syntax, "Undeclared general entity");
    }
    if (!ent->notation.empty()) fail(ErrorCode::syntax, "Unparsed entity referenced as parsed content");
    for (const auto& in : inputs) if (in.name == ref) fail(ErrorCode::syntax, "Recursive general entity");
    if (inputs.size() >= options.limits.entity_depth) fail(ErrorCode::resource_limit, "Entity nesting limit exceeded");
    if (standalone && ent->external_markup) fail(ErrorCode::syntax, "External entity declaration used by standalone document");
    Str replacement = ent->external ? external(*ent) : Str(ent->value, r);
    Str id(ent->external ? SV(last_external_identity) : SV(ent->base), r); charge(replacement.size());
    inputs.emplace_back(r, id, ref, elements.size()); auto& decoder = inputs.back().decoder;
    decoder.encoding = Decoder::Encoding::utf8; decoder.internal = true;
    decoder.raw = std::move(replacement); decoder.final = true;
    if (ent->external) {
        auto& frame = inputs.back(); frame.external = true;
        frame.origin.offset = external_origin.offset; frame.origin.line = external_origin.line;
        frame.origin.column = external_origin.column; frame.origin.encoding = external_origin.encoding; frame.origin.gaps = external_origin.gaps;
    }
}
bool Engine::markup_complete(char32_t ch) {
    SV s = token;
    if (s.starts_with("<!--")) return ends(s, "-->");
    if (s.starts_with("<![CDATA[")) return ends(s, "]]>");
    if (s.starts_with("<?")) return ends(s, "?>");
    if (s.starts_with("<!DOCTYPE")) {
        if (dtd_comment) { if (ends(s, "-->")) dtd_comment = false; return false; }
        if (dtd_pi) { if (ends(s, "?>")) dtd_pi = false; return false; }
        if (quote) { if (ch == static_cast<unsigned char>(quote)) quote = 0; return false; }
        if (ends(s, "<!--")) { dtd_comment = true; return false; }
        if (ends(s, "<?")) { dtd_pi = true; return false; }
        if (ch == '\'' || ch == '"') quote = static_cast<char>(ch);
        else if (ch == '[') ++brackets;
        else if (ch == ']') --brackets;
        return ch == '>' && brackets == 0;
    }
    if (quote) { if (ch == static_cast<unsigned char>(quote)) quote = 0; return false; }
    if (ch == '\'' || ch == '"') quote = static_cast<char>(ch);
    return ch == '>';
}
bool Engine::process_markup() {
    if (token.starts_with("<!--")) {
        if (token.size() < 7) fail(ErrorCode::syntax, "Malformed comment delimiter");
        if (validating() && !elements.empty()) validity(elements.back().declaration->model.kind != Model::empty, "Comment in EMPTY content");
        SV content = SV(token).substr(4, token.size() - 7);
        if (content.find("--") != SV::npos || ends(content, "-")) fail(ErrorCode::syntax, "Double hyphen in XML comment");
        reset_event(EventKind::comment, token_location); event.text = content; prolog_touched = true;
    } else if (token.starts_with("<![CDATA[")) {
        if (elements.empty()) fail(ErrorCode::syntax, "CDATA outside document element");
        if (validating()) { auto kind = elements.back().declaration->model.kind; validity(kind != Model::empty && kind != Model::children, "CDATA in EMPTY or element-only content"); }
        text_location = token_location; text = SV(token).substr(9, token.size() - 12);
        if (text.empty() && validating()) validity(elements.back().declaration->model.kind != Model::empty, "CDATA in EMPTY content");
        return emit_text();
    } else if (token.starts_with("<?")) {
        if (validating() && !elements.empty()) validity(elements.back().declaration->model.kind != Model::empty, "PI in EMPTY content");
        reset_event(EventKind::processing_instruction, token_location);
        parse_pi();
    }
    else if (token.starts_with("<!DOCTYPE")) parse_doctype();
    else if (token.starts_with("</")) {
        Cursor c(SV(token).substr(2)); auto name = c.name(); check_name(name); c.ws(); c.need(">"); c.finish(); end_tag(name);
    } else if (token.starts_with("<!")) fail(ErrorCode::syntax, "Unknown markup declaration");
    else start_tag();
    return true;
}
const Event* Engine::next_dtd_event() {
    reset_event(EventKind::declaration, token_location);
    event.in_dtd = true;
    while (dtd_stage < 5) {
        if (dtd_stage == 0 && dtd_index < dtd_misc.size()) {
            const auto& misc = dtd_misc[dtd_index++]; event.kind = misc.kind; event.name = misc.name; event.text = misc.text; return &event;
        }
        if (dtd_stage == 1 && dtd_declaration != declarations.end()) {
            const auto& d = (dtd_declaration++)->second;
            if (!d.declared) continue;
            event.declaration_kind = DeclarationKind::element; event.name = d.name;
            event.declared_type = d.model.kind == Model::any ? "ANY" : d.model.kind == Model::empty ? "EMPTY" : d.model.kind == Model::mixed ? "mixed" : "children";
            return &event;
        }
        if (dtd_stage == 2 && dtd_declaration != declarations.end()) {
            const auto& d = dtd_declaration->second;
            if (dtd_attr_index == d.attrs.size()) { ++dtd_declaration; dtd_attr_index = 0; continue; }
            const auto& a = d.attrs[dtd_attr_index++];
            event.declaration_kind = DeclarationKind::attribute; event.name = a.name; event.owner_name = d.name;
            event.declared_type = a.type; event.text = a.value; event.enumeration = a.enumeration;
            event.attribute_default = a.mode == AttrDecl::implied ? AttributeDefault::implied : a.mode == AttrDecl::required ? AttributeDefault::required : a.mode == AttrDecl::fixed ? AttributeDefault::fixed : AttributeDefault::value;
            return &event;
        }
        if (dtd_stage == 3 && dtd_index < entities.size()) {
            const auto& ent = entities[dtd_index++]; event.declaration_kind = DeclarationKind::entity;
            event.name = ent.name; event.text = ent.value; event.system_id = ent.system; event.public_id = ent.public_id;
            event.notation = ent.notation; event.parameter = ent.parameter; event.external = ent.external; event.has_public_id = ent.has_public; event.has_system_id = ent.has_system; return &event;
        }
        if (dtd_stage == 4 && dtd_index < notations.size()) {
            const auto& n = notations[dtd_index++]; event.declaration_kind = DeclarationKind::notation;
            event.name = n.name; event.system_id = n.system; event.public_id = n.public_id; event.has_public_id = n.has_public; event.has_system_id = n.has_system; return &event;
        }
        ++dtd_stage; dtd_index = 0;
        if (dtd_stage == 1 || dtd_stage == 2) dtd_declaration = declarations.begin();
    }
    dtd_events_pending = false; return nullptr;
}
const Event* Engine::advance() {
    if (finished) return nullptr;
    if (!started) { started = true; reset_event(EventKind::start_document, main.location()); return &event; }
    if (dtd_events_pending) if (auto* declaration = next_dtd_event()) return declaration;
    if (empty_close) { empty_close = false; end_tag(elements.back().name); return &event; }
    if (!skipped_pending && main.has_ascii_run && lex == Lex::data && inputs.empty() && right_brackets == 0 &&
        main.encoding == Decoder::Encoding::utf8 && !main.after_cr && text.size() < 8192) {
        auto ascii = main.ascii_text(8192 - text.size());
        if (!ascii.empty()) {
            if (text.empty()) text_location = {std::string(main.identity), main.offset - ascii.size(), main.line, main.column - ascii.size()};
            text.append(ascii);
        }
    }
    for (;;) {
        if (skipped_pending) { if (emit_text()) return &event; skipped_pending = false; reset_event(EventKind::skipped_entity, token_location); event.name = reference; return &event; }
        if (lex == Lex::data && text.size() >= 8192 && emit_text()) return &event;
        auto& source = input(); auto u = source.next();
        auto raw_encoding = source.encoding;
        if (!inputs.empty() && inputs.back().external) {
            auto& frame = inputs.back(); auto& origin = frame.origin;
            raw_encoding = origin.encoding;
            const auto normalized_offset = u ? u->offset : source.offset;
            while (frame.gap_cursor < origin.gaps.size() && origin.gaps[frame.gap_cursor].position == normalized_offset) origin.offset += origin.gaps[frame.gap_cursor++].bytes;
            if (u) {
                u->offset = origin.offset; u->line = origin.line; u->column = origin.column;
                origin.offset += encoded_width(u->c, origin.encoding);
                if (u->c == '\n') { ++origin.line; origin.column = 1; } else ++origin.column;
            }
        }
        if (!u) {
            if (!source.exhausted()) { if (lex == Lex::data && emit_text()) return &event; return nullptr; }
            if (!inputs.empty()) {
                if (lex != Lex::data || elements.size() != inputs.back().entry_depth) fail(ErrorCode::syntax, "Entity replacement is not well balanced", location());
                inputs.pop_back(); continue;
            }
            if (lex != Lex::data) fail(ErrorCode::syntax, "Truncated XML token", source.location());
            if (emit_text()) return &event;
            if (!root_seen || !elements.empty()) fail(ErrorCode::syntax, "Missing or unclosed document element", source.location());
            if (validating()) for (const auto& ref : refs) validity(ids.contains(ref), "Unresolved IDREF");
            reset_event(EventKind::end_document, source.location()); finished = true; return &event;
        }
        auto here = [&]() -> Location { return {std::string(source.identity), u->offset, u->line, u->column}; };
        if (lex == Lex::ref) {
            if (u->c == ';') { lex = Lex::data; expand_reference(); }
            else { if (space(u->c) || u->c == '<' || u->c == '&') fail(ErrorCode::syntax, "Malformed entity reference", here()); utf8(reference, u->c); }
            continue;
        }
        if (lex == Lex::markup) {
            if (u->offset > token_previous_end) token_origin.gaps.push_back({token.size(), u->offset - token_previous_end});
            token_previous_end = u->offset + encoded_width(u->c, raw_encoding);
            utf8(token, u->c);
            if (markup_complete(u->c)) { lex = Lex::data; if (process_markup()) return &event; }
            continue;
        }
        if (u->c == '<') {
            lex = Lex::markup; token = "<"; token_location = here();
            token_origin.offset = u->offset; token_origin.line = u->line; token_origin.column = u->column; token_origin.encoding = raw_encoding; token_origin.gaps.clear(); token_previous_end = u->offset + encoded_width(u->c, raw_encoding); quote = 0; brackets = 0; dtd_comment = false; dtd_pi = false; right_brackets = 0;
            if (emit_text()) return &event;
        } else if (u->c == '&') {
            token_location = here();
            if (text.empty()) text_location = here();
            lex = Lex::ref; reference.clear(); right_brackets = 0;
        } else {
            if (u->c == '>' && right_brackets >= 2) fail(ErrorCode::syntax, "Literal ']]>' in character data", here());
            right_brackets = u->c == ']' ? right_brackets + 1 : 0;
            if (right_brackets > 2) right_brackets = 2;
            if (text.empty()) text_location = here();
            utf8(text, u->c);
        }
    }
}
} // namespace artaxerces::detail

namespace artaxerces {
PushParser::PushParser(Options options, EventHandler handler) : engine_(std::make_unique<detail::Engine>(std::move(options))), handler_(std::move(handler)) {}
PushParser::~PushParser() = default;
PushParser::PushParser(PushParser&&) noexcept = default;
PushParser& PushParser::operator=(PushParser&&) noexcept = default;
Result<void> PushParser::feed(std::span<const std::byte> bytes, bool final) {
    return engine_->guarded([&]() -> Result<void> {
        if (engine_->main.final) detail::fail(ErrorCode::invalid_state, "Cannot feed a finalized parser");
        if (!handler_) detail::fail(ErrorCode::invalid_state, "Missing event handler");
        std::size_t offset = 0;
        do {
            auto n = std::min<std::size_t>(8192, bytes.size() - offset);
            engine_->main.append(bytes.subspan(offset, n), final && offset + n == bytes.size()); offset += n;
            while (auto* event = engine_->advance()) if (!handler_(*event)) detail::fail(ErrorCode::cancelled, "Event handler cancelled parsing");
        } while (offset < bytes.size());
        return {};
    });
}
Result<void> PushParser::feed(std::string_view bytes, bool final) { return feed(std::as_bytes(std::span(bytes.data(), bytes.size())), final); }
MemoryStats PushParser::memory_stats() const noexcept { return engine_->budget.stats; }
PullReader::PullReader(Options options, std::unique_ptr<ByteSource> source) : engine_(std::make_unique<detail::Engine>(std::move(options))), source_(std::move(source)) {}
PullReader::~PullReader() = default;
PullReader::PullReader(PullReader&&) noexcept = default;
PullReader& PullReader::operator=(PullReader&&) noexcept = default;
Result<const Event*> PullReader::next() {
    return engine_->guarded([&]() -> Result<const Event*> {
        if (!source_) detail::fail(ErrorCode::invalid_state, "Missing input source");
        for (;;) {
            if (auto* event = engine_->advance()) return event;
            if (engine_->finished) return nullptr;
            std::array<std::byte, 8192> buffer;
            auto count = source_->read(buffer); if (!count) throw detail::Failure{count.error()};
            if (*count > buffer.size()) detail::fail(ErrorCode::io, "Source returned an invalid byte count");
            engine_->main.append(std::span(buffer).first(*count), *count == 0);
        }
    });
}
MemoryStats PullReader::memory_stats() const noexcept { return engine_->budget.stats; }
std::string_view error_code_name(ErrorCode c) noexcept {
    switch (c) {
        case ErrorCode::syntax: return "syntax"; case ErrorCode::namespace_error: return "namespace";
        case ErrorCode::validity: return "validity"; case ErrorCode::unsupported_encoding: return "unsupported_encoding";
        case ErrorCode::resolver: return "resolver"; case ErrorCode::resource_limit: return "resource_limit";
        case ErrorCode::cancelled: return "cancelled"; case ErrorCode::invalid_state: return "invalid_state";
        case ErrorCode::io: return "io";
    }
    return "unknown";
}
} // namespace artaxerces
