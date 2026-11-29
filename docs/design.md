# API and implementation

The public API lives in `include/artaxerces/parser.hpp`. `Options` requires a `Validation` choice. Namespace processing is enabled by default; disable it for applications processing XML names without namespace interpretation. Inputs and callback/event strings use UTF-8, with input bytes also supporting UTF-16 and explicit UTF-16LE/BE declarations. XML 1.1 and other character encodings are rejected. XML 1.0's rules allow future `1.x` declarations to be processed as 1.0; explicit `1.1` is outside this release.

## Reading events

`PushParser::feed(span<const byte>, final)` processes caller-owned bytes synchronously and invokes an `EventHandler`. The string-view overload also accepts embedded NULs, which the decoder rejects as XML characters. The last call must set `final=true`; a subsequent feed returns `invalid_state`. Returning false from a callback produces `cancelled` and stops parsing permanently.

`PullReader` owns its supplied `ByteSource`. Each `next()` returns `Result<const Event*>`: a non-null pointer identifies an event; a null pointer means EOF. A successful `end_document` event precedes EOF. A successful zero-byte source read means EOF, so a source must not use zero to signal temporary unavailability. A read must never report more bytes than the supplied span can hold.

Event data is borrowed: valid for the callback duration or until the next pull operation. Copy fields to retain them. Text can be split at arbitrary character boundaries. CDATA content is delivered as text. Empty elements generate both start and end events. Comments and processing instructions are reported; whitespace outside the root is not character data.

Element events expose original qualified names, local names, and namespace URIs. Attributes include their normalized values, declared types, and whether the DTD supplied a default. Namespace declarations are included as attributes in the XMLNS namespace. DTD validation uses qualified spellings, as required by the XML specification, rather than expanded names.

After `doctype`, declaration summary events report effective element, attribute, entity, and notation declarations. `declaration_kind` selects the relevant fields. Attribute summaries include `owner_name`, `declared_type`, `enumeration`, `attribute_default`, and default text; entity summaries include replacement text and external identifiers. `has_public_id` and `has_system_id` distinguish missing identifiers from empty literals. DTD comments/PIs are delivered before these summaries. Summary event locations identify the document's DOCTYPE. The original declaration order is not an API guarantee.

In well-formedness mode, an undeclared content entity can be a validity issue when external declarations or parameter entities are involved. Such a bypass is reported as `skipped_entity`. DTD mode rejects it.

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
