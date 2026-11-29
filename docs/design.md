# API and implementation

The public API lives in `include/artaxerces/parser.hpp`. `Options` requires a `Validation` choice. Namespace processing is enabled by default; disable it for applications processing XML names without namespace interpretation. Inputs and callback/event strings use UTF-8, with input bytes also supporting UTF-16 and explicit UTF-16LE/BE declarations. XML 1.1 and other character encodings are rejected. XML 1.0's rules allow future `1.x` declarations to be processed as 1.0; explicit `1.1` is outside this release.

## Reading events

`PushParser::feed(span<const byte>, final)` processes caller-owned bytes synchronously and invokes an `EventHandler`. The string-view overload also accepts embedded NULs, which the decoder rejects as XML characters. The last call must set `final=true`; a subsequent feed returns `invalid_state`. Returning false from a callback produces `cancelled` and stops parsing permanently.

`PullReader` owns its supplied `ByteSource`. Each `next()` returns `Result<const Event*>`: a non-null pointer identifies an event; a null pointer means EOF. A successful `end_document` event precedes EOF. A successful zero-byte source read means EOF, so a source must not use zero to signal temporary unavailability. A read must never report more bytes than the supplied span can hold.

Event data is borrowed: valid for the callback duration or until the next pull operation. Copy fields to retain them. Text can be split at arbitrary character boundaries. CDATA content is delivered as text. Empty elements generate both start and end events. Comments and processing instructions are reported; whitespace outside the root is not character data.

Element events expose original qualified names, local names, and namespace URIs. Attributes include their normalized values, declared types, and whether the DTD supplied a default. Namespace declarations are included as attributes in the XMLNS namespace. DTD validation uses qualified spellings, as required by the XML specification, rather than expanded names.

After `doctype`, declaration summary events report effective element, attribute, entity, and notation declarations. `declaration_kind` selects the relevant fields. Attribute summaries include `owner_name`, `declared_type`, `enumeration`, `attribute_default`, and default text; entity summaries include replacement text and external identifiers. `has_public_id` and `has_system_id` distinguish missing identifiers from empty literals. DTD comments/PIs are delivered before these summaries. `in_dtd` identifies these comments/PIs and declaration summaries; it is false on the XML declaration and ordinary document events. DTD miscellaneous and summary event locations identify the document's DOCTYPE. The original declaration order is not an API guarantee.

In well-formedness mode, an undeclared content entity can be a validity issue when external declarations or parameter entities are involved. Such a bypass is reported as `skipped_entity`. DTD mode rejects it.

## DOM

`include/artaxerces/dom.hpp` provides `DomParser`, `Document`, and `Node`. `DomParser` retains reusable `Options`; each `parse(string_view)`, `parse(span<const byte>)`, or `parse(unique_ptr<ByteSource>)` creates a new tree by consuming `PullReader` events. String/span input is borrowed only during the call. Source ownership transfers to the parser for the duration of the call. All input is treated as bytes, with the same encoding detection as streaming input. No partial document is returned on failure, including completion-time IDREF errors. Source/resolver exceptions propagate except allocation failures, which produce `resource_limit`; constructing the parser can still throw.

A move-only `Document` owns stable, read-only nodes. `root()` identifies the document node, `document_element()` its single root element, and `doctype()` the optional document-type node. Children preserve document order; attributes preserve the parser's order, with normalized values, declared types, defaults, and namespace declarations. Attribute lookup accepts either a qualified name or an expanded name. Missing attributes return nullptr, distinguishing absence from an empty value. Nodes expose their start locations; a coalesced text node retains the location of its first event. DTD comments/PIs are children of the document-type node, with the core's DOCTYPE locations.

Adjacent text events are coalesced across input chunks, CDATA sections, and expanded entities. CDATA boundaries and expanded entity boundaries are not retained. Empty CDATA creates no node. A text node is marked ignorable whitespace only if every contributing event has that flag. Skipped entities become `entity_reference` nodes with a name and empty value. They separate adjacent text nodes and do not contribute to `text_content()`. Comments and processing instructions retain their own values but do not contribute to an element's or document's text content. Document-type text content is empty, while its `value()` retains the core's decoded DOCTYPE token. `xml_declaration()` returns an optional retained declaration event; `declarations()` exposes effective DTD declaration events in core iteration order. These are document-owned rather than borrowed from a live parser.

Tree storage uses the supplied upstream resource through a document-owned allocation budget. The streaming core allocates through that same budget during construction, enforcing `limits.live_bytes` across both the parser and the growing tree. On completion, the parser's allocations are released; document statistics retain the combined peak and allocation count. Node objects, pointer tables, strings, attributes, and retained declaration events are counted. Fixed control objects, caller-owned input, sources/resolvers, diagnostics, and returned `text_content()`/`location()` copies are outside these counters. The upstream resource must outlive all returned documents. Construction failures and parse errors release the partial tree. Node destruction and text collection are iterative, including with explicitly raised depth limits.

Node pointers, attribute pointers, and views remain valid across document moves, until the owning document is destroyed or overwritten. Moved-from documents expose null roots/metadata, empty declarations, and zero statistics. This API implements a read-only XML tree; mutation, XPath, and W3C DOM API compatibility are outside its current scope.

## Serialization

`include/artaxerces/serializer.hpp` provides `ByteSink`, `SerializeOptions`, and two `serialize` overloads. `serialize(const Document&, ByteSink&, SerializeOptions)` borrows the document and sink synchronously and returns `Result<void>`. `serialize(const Document&, SerializeOptions)` returns a caller-owned `Result<string>`. The serializer never opens resources, calls a resolver, or flushes/closes a sink. A sink accepts a nonempty borrowed byte span and returns a count in `1..span.size()` or an error. Short writes are retried with the remaining bytes. Zero progress or an oversized count produces `io`; sink errors, including cancellation, are forwarded unchanged. Other sink exceptions propagate except `bad_alloc`, which produces `resource_limit`. On failure, the sink may already contain a prefix; applications control rollback or atomic replacement.

Output is XML 1.0 UTF-8 without a BOM or formatting whitespace. The default declaration is `<?xml version="1.0" encoding="UTF-8"?>`, retaining an original explicit standalone value when present. Input UTF-16/encoding declarations are therefore converted consistently. `xml_declaration=false` suppresses that declaration. Elements retain their qualified names and namespace-declaration attributes, including inherited scopes and namespace resets. Empty elements use `/>`. All attributes, including normalized DTD defaults, are written explicitly using double quotes; defaulted provenance is not preserved. CDATA and expanded entities become ordinary escaped text. The current read-only DOM guarantees that names and strings came from a successful parser; this is a document serializer, not an arbitrary string-to-markup builder.

Text escapes ampersands, less-than, greater-than, and carriage returns. Escaping greater-than prevents a literal `]]>` even after text coalescing. Attribute values additionally escape double quotes and use character references for tabs and newlines. Those references preserve values across XML 1.0 [line-ending handling](https://www.w3.org/TR/xml/#sec-line-ends) and [attribute normalization](https://www.w3.org/TR/xml/#AVNormalize). Comments and PI data are emitted literally, with no spurious PI separator when data is empty. An ordinary comment or PI containing a carriage return after entity expansion cannot retain that character through literal XML serialization; it is rejected with `invalid_state` rather than silently changed. This preflight check runs before any sink write.

By default, the decoded DOCTYPE token is emitted verbatim. Its DOM children represent DTD comments/PIs already covered by the token or external identifiers; they are not emitted a second time. Effective declaration summaries are not synthesized into a replacement DTD. External identifiers remain dependent on the original resolver/base context when reparsed. `doctype=false` omits the DOCTYPE and its miscellaneous children; expanded entity content and explicit default attributes remain available without it. Skipped/unresolved entities retain `&name;` references when the DOCTYPE is included. Omitting that DOCTYPE would lose their declaration context, so that combination is rejected during preflight. A missing/moved-from document also produces `invalid_state` before output.

`max_output_bytes` bounds total generated bytes, including declaration/DOCTYPE and escaping, and defaults to 64 MiB. Checked subtraction prevents counter overflow. The sink path uses one fixed 8 KiB buffer, traverses parent/sibling links iteratively, and allocates no output-sized working storage or depth stack. It does not change the document's PMR statistics. The convenience string's storage belongs to the caller, outside the document budget, and is bounded by the same output limit. Sink-side buffering and diagnostic allocations are outside the serializer's working buffer. Output chunks may split UTF-8 encodings; their concatenation is valid UTF-8.

## External resources and errors

The parser never opens a file or initiates network access. An external subset or referenced external entity requires `Options::resolver`, including in well-formedness mode. This deliberately uses the policy of reading all supplied external declarations rather than a non-validating processor's permitted skipping behavior.

A resolver receives the public identifier, system identifier, and declaration's base URI. It returns an owning `ByteSource` and the actual resolved resource identity. Relative system identifiers are resolved by the application. The actual identity becomes the base of declarations in that external resource. Internal parameter entities inherit the external resource in which they are expanded, which matters for relative identifiers.

Errors distinguish syntax, namespaces, validity, encodings, resource policy, I/O, cancellation, and invalid API state. Parsing stops on the first failure and later operations return that failure. If a document has multiple errors, chunk/EOF timing can affect which one is reported first. Events emitted before failure do not establish that the whole document is valid. In particular, IDREF checks occur at completion.

Locations use one-based lines and Unicode-character columns, and zero-based original byte offsets for external sources, including UTF-16 and CRLF input. Declaration errors can identify the end of the declaration being processed. Internal entities have synthetic replacement-text offsets and an entity-context chain. Application callback/source/resolver exceptions propagate, except `std::bad_alloc`, which is reported as resource exhaustion during parsing. Construction can throw allocation exceptions.

Separate instances share no parser state and can run concurrently. An individual instance requires external synchronization and must not be called recursively from its handlers or resolver. The upstream memory resource must outlive the parser and must be non-null.

## Core and validation

A decoder normalizes external line endings while preserving original source coordinates. The lexer retains active markup and reference tokens and emits text in bounded pieces. At event boundaries, main-document UTF-8 character data can use a bulk printable-ASCII path. A bounded prefix hint avoids adding checks to the scalar character loop; delimiters, closing-bracket checks, controls, Unicode, and newline normalization retain the scalar checks. UTF-16 and entity replacement input use the scalar decoder. Push and pull adapters drive the same lexer/validator; they do not maintain an event queue or retain a document tree.

DTDs are parsed from bounded, decoded subsets. Parameter-entity frames preserve expansion contexts, nesting rules, and relative-URI bases. Entity replacement text and active external entities are buffered under the allocation and expansion budgets; large external resources may therefore hit a resource limit even when document text can be streamed indefinitely.

Children content models compile to position automata with first/follow sets and an accepting sentinel. Duplicate symbols in a transition set expose nondeterministic models. Each open element retains its current transition set. Mixed-content, attribute choices, grammar names, entities, and namespace bindings use indexed lookups. Attribute defaults and normalization are applied before namespace expansion.

DTD validity includes declarations, content models, attribute types/defaults/fixed values, IDs and IDREFs, notations and unparsed entities, standalone constraints, and parameter-entity nesting. The implementation checks `xml:space` declaration types as well.

## Allocation and limits

The element-name table owns declaration records directly in its PMR nodes. Rehashing preserves record addresses and reallocates bucket storage, avoiding spare records and overlapping arrays of large objects. Open elements refer directly to their declarations. Element and attribute summary events use table iteration order, consistent with the API's lack of a source-order guarantee. Other grammar objects remain move-only so vector growth preserves their allocator even on standard libraries whose unordered-container moves can throw.

Variable parser buffers, grammar tables, identity tables, and event storage use a parser-owned counting `std::pmr::memory_resource`. Callers can supply an upstream resource for allocation control and failure injection. `memory_stats()` reports live/peak requested bytes and allocation count. These counters exclude the fixed engine object, allocator bookkeeping and rounding, standard-library overhead in handlers/resolvers, and owning diagnostic/source-identity strings. Process RSS measurements complement the counters.

Defaults:

| Limit | Default |
|---|---:|
| Open element depth | 256 |
| Entity depth | 32 |
| Live counted allocation | 64 MiB |
| Cumulative entity replacement bytes | 16 MiB |
| Entity references | 100,000 |
| Content-model positions | 4,096 |

DTD content-model and included conditional-section nesting also uses the depth limit. Set explicit larger limits for trusted workloads; the library reports a resource failure when a configured limit prevents processing rather than classifying the document as invalid XML.

For fixed grammar, fixed depth, and bounded tokens, document text length does not determine retained parser allocation. DTD declarations, active token/entity size, and IDs/IDREFs do determine memory requirements. No claim of constant space is made for those cases.
