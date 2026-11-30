# Artaxerces

Artaxerces is a C++23 XML library written from scratch. It provides XML 1.0 parsing, Namespaces 1.0, DTD validation, push and pull interfaces, an owning DOM, and UTF-8 serialization. The library has no production dependencies beyond the C++ standard library.

The motivation is to explore a modern successor to Apache Xerces: maintainable code, explicit resource ownership, controlled external resource access, and measured correctness, speed, and memory use. The [Xerces project](https://xerces.apache.org/xerces-c/) describes a shortage of active maintainers. Library age alone does not establish performance or security; this project measures its behavior against Xerces and libxml2.

The DOM supports document-owned tree editing and XML serialization. An XML declaration must say exactly `version="1.0"`. XSD and Xerces API compatibility are future work.

Memory efficiency takes priority over marginal throughput gains. Optimizations are assessed against peak allocation, retained storage, and whole-process memory as well as speed. The [grammar-memory investigation](docs/grammar-memory.md) and [DOM storage investigation](docs/dom-memory.md) record these tradeoffs.

## Build and test

A compiler and standard library supporting C++23 `std::expected`, CMake 3.25+, and optionally Ninja are required.

```sh
cmake --preset debug
cmake --build --preset debug
ctest --preset debug
```

CTest reports individual named cases. Use `ctest --preset debug -N` to list them, `ctest --preset debug -L dom` to run the DOM cases, `ctest --preset debug -L mutation` to run editing cases, `ctest --preset debug -L serializer` to run serializer cases, or `ctest --preset debug -R '^dom\.ownership_and_moves$'` to run one case. The W3C conformance suite and fuzz campaigns are separate checks described below.

[GitHub Actions](.github/workflows/ci.yml) runs Debug/Release and static/shared builds on macOS, Linux, and Windows, plus Linux Clang/libc++ and sanitizer/fuzz jobs. It runs on pushes, pull requests, and manual dispatch; failure reports are available as workflow artifacts. See [CI coverage](docs/testing.md#github-actions) for the matrix and verification details.

Use `ctest --preset debug -L roundtrip` for the dedicated parse–serialize–parse suite. It exercises seeded documents, edited trees, serialization-option combinations, chunked input/output, and repeated generations. When Python is available, it also uses Expat to independently compare the original or expected XML with emitted XML, including comments, processing instructions, namespaces, and defaulted attributes.

Without Ninja, use `cmake -S . -B build` and your platform's default generator. For a release build, use the `release` preset. Optional competitor development packages enable the benchmark adapters; they are never linked into the parser library. On Homebrew, pass `-DCMAKE_PREFIX_PATH="/opt/homebrew/opt/libxml2;/opt/homebrew/opt/xerces-c"` when configuring to select those installations.

## Push interface

```cpp
#include <artaxerces/parser.hpp>
#include <iostream>
#include <utility>

int main() {
    using namespace artaxerces;
    Options options{Validation::dtd};
    PushParser parser(std::move(options), [](const Event& event) {
        if (event.kind == EventKind::text) std::cout << event.text;
        return true; // false cancels parsing
    });
    auto result = parser.feed(
        "<!DOCTYPE greeting [<!ELEMENT greeting (#PCDATA)>]>"
        "<greeting>Hello, world!</greeting>", true);
    if (!result) {
        std::cerr << result.error().message << '\n';
        return 1;
    }
}
```

Feed arbitrary byte chunks and mark the last feed `final=true`. UTF-8, UTF-16, references, and markup can span feeds. Select `Validation::well_formed` when DTD validity checking is unnecessary. Namespace processing defaults to enabled.

## Pull interface

`PullReader` accepts an owning, application-defined `ByteSource`. The application controls when to request each event:

```cpp
#include <artaxerces/parser.hpp>
#include <iostream>
#include <utility>

artaxerces::Result<void> print_text(std::unique_ptr<artaxerces::ByteSource> source) {
    using namespace artaxerces;
    PullReader reader(Options{Validation::well_formed}, std::move(source));
    for (;;) {
        auto event = reader.next();
        if (!event) return std::unexpected(std::move(event.error()));
        if (!*event) return {}; // EOF, following one end_document event
        if ((*event)->kind == EventKind::text) std::cout << (*event)->text;
    }
}
```

Events are borrowed until the next `next()` call. Text may arrive in bounded fragments, including within one XML text node. Both interfaces use the same resumable parser core, validation, resolvers, and resource limits. See [the API and implementation notes](docs/design.md).

## DOM interface

```cpp
#include <artaxerces/dom.hpp>
#include <iostream>

int main() {
    using namespace artaxerces;
    DomParser parser(Options{Validation::well_formed});
    auto document = parser.parse("<greeting language='en'>Hello, <name>world</name>!</greeting>");
    if (!document) {
        std::cerr << document.error().message << '\n';
        return 1;
    }
    const Node* greeting = document->document_element();
    std::cout << greeting->attribute("language")->value << ": "
              << greeting->text_content() << '\n';
}
```

`DomParser::parse` accepts a UTF-8/UTF-16 byte string, a byte span, or an owning `ByteSource`, and returns `Result<Document>`. It uses the same core and options as the streaming interfaces, including DTD validation and explicit external-resource resolution. A document is returned only after every check succeeds. A `DomParser` can parse multiple independent documents.

Documents own their nodes, attributes, and declaration metadata. Traverse with `root()` (the document node), `document_element()`, `children()`, `parent()`, and sibling accessors. Look up attributes by qualified name or namespace URI and local name. Parsing coalesces adjacent text, including CDATA and expanded entity text; comments, PIs, and skipped entity references remain distinct nodes. `doctype()` and `declarations()` expose the DTD, and `xml_declaration()` retains the XML declaration when present.

Node pointers remain valid across document moves, edits, and detachment, until their subtree is explicitly erased or the owning document is destroyed or replaced. Successful edits can invalidate affected string views, attribute pointers, and spans; reacquire these after editing. The document can outlive the input and parser; a supplied `Options::memory` resource must outlive the document. The live-byte limit covers parsing, retained tree storage, and mutation scratch space. `Document::memory_stats()` reports retained live bytes and the combined parsing/editing peak.

## DOM mutation

Edit through `Document`, using the node pointers returned by traversal or creation:

```cpp
#include <artaxerces/serializer.hpp>
#include <iostream>

int main() {
    using namespace artaxerces;
    auto document = Document::create(Options{Validation::well_formed});
    if (!document) return 1;
    auto root = document->create_element("catalog");
    auto item = document->create_element("p:item", "urn:items");
    if (!root || !item) return 1;
    if (!document->append_child(*document->root(), **root) ||
        !document->append_child(**root, **item) ||
        !document->set_attribute(**item, "id", "42") ||
        !document->set_text_content(**item, "Tea & coffee")) return 1;
    auto xml = serialize(*document);
    if (!xml) return 1;
    std::cout << *xml;
}
```

Creation returns detached nodes owned by that document. `append_child` and `insert_before` insert or move a node within its document; `insert_before(parent, child, nullptr)` appends. `remove_child` detaches a subtree while keeping its pointers valid, and `erase` destroys an attached or detached subtree and releases its storage. Cross-document insertion, cycles, duplicate document roots, and misplaced DOCTYPEs return errors. A document may temporarily have no root during editing; serialization requires one.

Use `rename_element`, `set_attribute`, either `remove_attribute` overload (qualified name or namespace URI/local name), and `set_value` for text/comment/PI data. Attribute assignment replaces an existing attribute with the same expanded name. `set_text_content` replaces an element's children with literal text, or clears them for an empty value; old children are detached and remain allocated until explicitly erased or the document is destroyed. Save their pointers first if you intend to erase them. Editing permits adjacent and empty text nodes; serialization/reparsing coalesces or drops them.

Names and values are UTF-8 and checked against XML 1.0 syntax. With namespaces enabled, provide the URI for prefixed names (the `xml` prefix is implicit); unprefixed attributes have no namespace. Editing adds namespace declarations as needed and preserves descendant expanded names when nodes move or bindings change. Namespace declarations are attributes, but conflicting or reserved bindings are rejected. Namespace repair can also change descendant attribute views. With namespaces disabled, colons and `xmlns` attributes have ordinary XML-name semantics, and explicit namespace URIs are rejected.

Edits respect the document's live-byte and element-depth limits. They return `Result<T>` errors and leave tree contents and links unchanged on failure; internal vector capacity and peak allocation statistics may still grow. Subtree erasure and document destruction use iterative traversal. Source locations and DTD attribute types describe the original parse; new nodes use `<generated>` as their source. Edited attributes are marked explicit (`defaulted == false`), and new or renamed attributes use `CDATA`.

Mutations do not enforce DTD validity, apply DTD attribute normalization, restore defaults, or resolve resources. Reparse serialized output with `Validation::dtd` and the appropriate resolver to revalidate it. Keeping the DOCTYPE can reintroduce removed default attributes or normalize edited typed attributes during reparsing; use `SerializeOptions::doctype = false` to emit the current expanded tree without its DTD. The decoded DOCTYPE and declaration metadata are read-only; the whole DOCTYPE node can be detached, reattached, or erased. Detaching it hides `declarations()` until reattachment, and erasing it releases that metadata. XML declarations and unresolved entity references cannot be edited or created in this API.

## Serialization

```cpp
#include <artaxerces/serializer.hpp>
#include <iostream>

int main() {
    using namespace artaxerces;
    auto document = DomParser(Options{Validation::well_formed}).parse("<r a='&quot;'>Hello &amp; goodbye</r>");
    if (!document) return 1;
    auto xml = serialize(*document);
    if (!xml) {
        std::cerr << xml.error().message << '\n';
        return 1;
    }
    std::cout << *xml;
}
```

`serialize(document)` returns an owning `Result<std::string>`. `serialize(document, sink)` streams to an application-provided `ByteSink`, whose `write(span<const byte>)` returns the number of bytes accepted or an error. Partial writes are supported; the serializer performs no implicit file or network access and does not flush or close the destination.

Output is compact XML 1.0 UTF-8 with a normalized declaration and no added formatting whitespace. Existing namespace declarations, comments, PIs, and the decoded DOCTYPE are retained. Expanded entity text and normalized attribute values are escaped; DTD defaults become explicit attributes. CDATA boundaries and original quote/empty-tag spelling are not retained. `SerializeOptions` can omit the XML declaration or DOCTYPE and sets `max_output_bytes` (64 MiB by default). External identifiers retain their original spelling and need the same resolver/base context when reparsed.

The sink path uses a fixed 8 KiB buffer and iterative traversal. Sink errors are forwarded unchanged, and failures may leave a prefix in the destination. A moved-from document, an unresolved entity reference with an omitted DOCTYPE, or a carriage return in ordinary comment/PI data returns `invalid_state` before any bytes are written. The last case cannot be preserved literally through XML 1.0 line-ending normalization; text and attribute carriage returns use character references instead.

## Correctness and measurements

```sh
# Download the pinned, checksummed W3C suite and run recognition/output checks.
python3 tools/conformance.py --fetch
python3 tools/conformance.py --pull --chunk 1 --output build/conformance-pull.json
python3 tools/conformance.py --roundtrip --chunk 1 --output build/conformance-roundtrip.json

# AddressSanitizer and UndefinedBehaviorSanitizer.
cmake --preset asan
cmake --build --preset asan
ctest --preset asan

# Release comparisons; Python 3.12+ is used by the suite download tooling.
cmake --preset release
cmake --build --preset release
python3 tools/differential.py
python3 tools/benchmark.py --sizes 1024,1048576 --repeats 3
python3 tools/memory.py

# Owning DOMs, compact UTF-8 output, and a bounded edit batch.
python3 tools/dom_benchmark.py --output build-release/dom-benchmark.json
```

Benchmark adapter `artaxerces` uses the push interface; `artaxerces-pull` uses `PullReader`. For a focused pull comparison, run `python3 tools/benchmark.py --engines artaxerces-pull,libxml2 --sizes 1048576 --modes stream --repeats 3`. Reports label each API explicitly; libxml2's reader returns complete text-node values, while Artaxerces pull events can contain text fragments. The memory runner measures RSS without allocator hooks and retains allocation counters from a separate instrumented process.

`artaxerces-dom-bench` compares owning DOMs for Artaxerces, libxml2, and Xerces when their optional development packages are available. `tools/dom_benchmark.py` reports parse, traversal, serialization, mutation, and destruction separately, with native RSS, separate allocation samples, interleaved timings, and Expat-verified serialized content. If a platform disables libxml2's deprecated allocator hooks, counters are `null` and native measurements still run. The [DOM baseline](docs/measurements.md#dom-and-serialization-baseline) records scope and results; streaming memory figures do not describe DOM retention.

`ctest --preset debug -L package` verifies a separately built consumer of the installed CMake package. The [stabilization report](docs/stabilization.md) distinguishes completed local checks from pending remote portability runs.

The W3C runner checks XML 1.0 Fifth Edition and Namespaces 1.0 Third Edition, distinguishes optional encodings and specification editions, and compares expected historical canonical output. No unexpected failures are permitted. Details and reproducible commands are in [testing](docs/testing.md); recorded results and measurement limits are in [measurements](docs/measurements.md). The [dense-entity investigation](docs/entity-investigation.md) explains the Xerces outlier and provides a standalone reproducer.

External DTDs and entities require an explicit application resolver. The library performs no implicit file or network access. Configurable nesting, entity-expansion, content-model, and allocation limits produce structured errors. These checks and the test results are evidence about this implementation; a new parser still needs continued review and fuzzing before being trusted with hostile production input.

## Install

```sh
cmake --install build-release --prefix /your/install/prefix
```

Consumers use `find_package(artaxerces CONFIG REQUIRED)` and link `artaxerces::artaxerces`. Public declarations are in [parser.hpp](include/artaxerces/parser.hpp), [dom.hpp](include/artaxerces/dom.hpp), and [serializer.hpp](include/artaxerces/serializer.hpp).

MSVC consumers must use `_ITERATOR_DEBUG_LEVEL=0` to match the library's public container ABI. The CMake target propagates this automatically. This setting allows allocation failures from bounded PMR resources to be handled safely; see [Windows build details](docs/testing.md#github-actions).

Normative references: [XML 1.0 Fifth Edition](https://www.w3.org/TR/xml/) and [Namespaces in XML 1.0 Third Edition](https://www.w3.org/TR/xml-names/).
