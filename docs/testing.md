# Verification

Run `ctest --test-dir build --output-on-failure` after configuring and building. The focused tests exercise push/pull equivalence across all fixed chunk sizes for representative documents, UTF-16 byte splits, namespaces and scope restoration, defaults and content models, entity recursion/balancing, truncation, source diagnostics, resolver failures, cancellation, resource limits, allocation-failure cleanup, and streaming allocation growth.

Each named `TEST_CASE` is registered individually with CTest and labeled `parser`, `dom`, `mutation`, `serializer`, `roundtrip`, or `benchmark`. An additional `package` case checks the installed CMake package. Names are discovered from the test source during CMake configuration; adding or renaming a case triggers configuration on the next build. Input-chunk and allocation-failure sweeps remain loops within the case for the behavior they exercise. Failures identify the case, source file, line, and failed expression.

Focused `parser.pull_reader.*` cases cover lazy reads, source ownership, repeated EOF, sticky source errors, missing input, bounded text fragments/memory, and moves during parsing. `benchmark.allocations.*` checks realloc data preservation, logical allocation peaks, alignment, failure behavior, and zero-size/null requests. These allocation tests run even when benchmark executables are disabled. With benchmarks and a Python interpreter enabled, `benchmark.push_pull_adapters` also verifies the two Artaxerces adapters across every generated workload, both input modes, both validation modes, and native/instrumented samples; the runner performs DTD acceptance/rejection self-tests before comparison.

The serializer cases (`ctest --preset debug -L serializer`) cover escaping and normalized whitespace, namespace scopes/resets, mixed content, comments/PIs, UTF-16 to UTF-8 conversion, declaration/standalone handling, DTD defaults and optional omission, external entities without writer-side resolution, unresolved references, and duplicate DTD miscellaneous markup. Round trips compare node kinds, names, namespace URIs, attribute values, content, and DTD data; they intentionally omit source coordinates, XML declaration spelling, and attribute-default provenance. Sink tests exercise short writes, UTF-8 byte splits, invalid counts, structured errors/cancellation, exceptions, exact output limits, partial output, and document reuse. Large output checks bounded write spans, and a 2,048-level tree exercises iterative traversal.

## Dedicated round-trip suite

```sh
ctest --preset debug -L roundtrip
ctest --preset asan -L roundtrip
```

`artaxerces-roundtrip-tests` combines 13 fixed fixtures and 64 seeded documents. Every document runs all four combinations of XML-declaration/DOCTYPE output, three input chunk sizes (1, 17, and 8,192 bytes), corresponding partial sink writes, and three consecutive serialize/reparse generations: 2,772 round trips. Sink output must match convenience-string output, serialization must not alter the source DOM, document meaning must survive reparsing, and output must stabilize after the first serialization. When the DOCTYPE is intentionally omitted, reparsing uses well-formedness mode and excludes DTD metadata from comparison. Failure diagnostics identify the fixture/seed, option flags, chunk size, and generation.

Fixed fixtures cover escaping, namespace shadowing/resets and disabled processing, comments/PIs, adjacent CDATA and physical/reference line endings, DTD default/fixed/tokenized attributes, defaulted namespace declarations, forward IDREFs, parameter entities, a UTF-8 BOM, UTF-16LE/BE input, and external subsets/parameter/general entities. External fixtures use a catalog resolver which verifies the declaration's base URI, including declarations inside a nested external parameter entity. Generated documents combine text, Unicode names/values, comments/PIs, namespace scopes, empty elements, and DTD defaults in both parsing modes; seeds 0–31 are deterministic.

Seven additional edited-tree models have independently written expected XML. They cover document construction, attributes and escaped values, moves between namespace scopes, namespace rebinding, renaming, attribute-prefix changes, and text/comment/PI editing. They run all four serialization options over three generations (84 additional reparse cycles). The mutation comparison coalesces adjacent text and ignores empty text nodes, matching XML's serialization semantics.

The shared private `tools/dom_signature.hpp` comparator includes ordered node structure, qualified/local/namespace names, sorted attributes and values, comments/PIs, retained DOCTYPE markup, and effective DTD declarations/types. It ignores attribute order, source locations, XML declaration spelling, and defaulted provenance. DTD omission additionally ignores attribute types. Negative controls prove that comment, PI, and text changes are detected while an explicit attribute matching a DTD default remains equivalent. The serializer tests, W3C round-trip tool, and fuzz harness use this fuller comparator; the W3C historical canonical format remains the separate expected-output representation.

When Python is available, CTest also runs `roundtrip.expat_reference`. The C++ suite exports 336 comparisons: 308 original/serialized pairs (77 documents × four option combinations), plus 28 edited-model/expected-XML pairs. `tests/roundtrip_expat.py` parses both sides with Python's independent Expat implementation and compares expanded/prefixed names, namespace declarations, normalized/defaulted attributes, coalesced text, comments, PIs, and child order. DTD miscellaneous events and declaration spelling are excluded from this independent content comparison, allowing deliberate DOCTYPE omission. The Expat check performs no DTD validity checking; the validating C++ cases provide that check whenever the DOCTYPE is retained. Resources are resolved only from the fixture catalog, with base-URI checks and no external file/network access. Failure reports retain the fixture and first differing event.

```sh
python3 tests/roundtrip_expat.py --binary build/artaxerces-roundtrip-tests --output build/roundtrip-expat.json
```

```sh
ctest --preset debug -N                              # List cases without running them.
ctest --preset debug -L dom                          # Run all DOM cases.
ctest --preset debug -R '^parser\.chunk_boundaries\.' # Run a related set.
ctest --preset debug -R '^dom\.ownership_and_moves$'   # Run one case.
ctest --preset debug --rerun-failed                   # Repeat failed cases.
```

The test executables also accept `--list-tests` or an exact case name, such as `./build/artaxerces-dom-tests dom.ownership_and_moves`. Running an executable without arguments runs all its cases and reports each result. Unknown names fail with exit code 2. The W3C suite and timed fuzz campaigns are separate from these local CTest cases and require the commands below.

The DOM tests exercise document/parser/input lifetimes, stable pointers across moves, parent/child/sibling links, qualified and expanded attribute lookup, namespace declarations, text coalescing, CDATA and entity expansion, DTD metadata and miscellaneous-node ownership, skipped entities, UTF-16 byte splits, external source locations, late IDREF failures, source errors/exceptions, and parser reuse. A failure-injection sweep checks every allocation through successful DOM construction, verifies complete cleanup, and compares document statistics with the upstream resource. Exact-peak and one-byte-less limits check the combined parser/tree budget. Large text with single-byte reads and a 2,048-level tree exercise coalescing and iterative text collection/destruction.

The 23 mutation cases (`ctest --preset debug -L mutation`) cover creation, insertion/reordering, detachment/erasure, stable pointers, invalid hierarchy/cross-document/cyclic operations, namespace preservation/rebinding/conflicts, expanded attribute replacement, invalid UTF-8/names/comments/PIs, empty/adjacent text, explicit DTD revalidation, disabled namespaces, moved documents, depth limits, memory reclamation, iterative erasure of a 2,048-level tree, and text replacement/detachment of 16,384 siblings. Shared identifiers are tested across hash-table growth, renaming, and erasure. Repeated long-identifier edits must release obsolete storage; thousands of distinct short identifiers must retain bounded storage. Eight allocation-failure sweeps exercise moves, replacement text, attributes, renaming, creation, detachment, namespace rebinding, and declaration removal, checking rollback and complete cleanup.

`dom.wide_tree_under_two_mebibyte_budget` checks that a tree of 8,192 empty children parses under a 2 MiB combined live-byte limit and that destruction releases every upstream allocation. The budget expresses usable storage rather than asserting a platform-specific `sizeof(Node)`.

`package.installed_consumer` installs into the build directory, then configures a separate project using only `find_package(artaxerces CONFIG REQUIRED)` and the exported target. Its executable creates and edits a namespaced tree, serializes it, reparses it, and checks content. It runs with static/shared libraries and sanitizer builds; compiler flags are forwarded to preserve standard-library selection. Windows shared consumers copy the installed DLL beside the test executable.

With benchmarks enabled, `benchmark.dom_adapters` exercises every available owning-DOM adapter across seven small corpora, streamed/resident input, both validation modes, native and requested allocation samples, and edit batches. Known-valid/invalid DTD cases check validation in both allocation modes; abnormal termination cannot count as successful rejection. Expat checks each serializer's complete output in separate correctness processes, including comments/PIs, namespaces, Unicode, CDATA, defaults, and normalized attribute whitespace. Seven oracle controls check that meaningful differences are detected and text fragmentation remains equivalent. Platforms which reject libxml2 allocator hooks report `allocation_instrumented=false` and `null` counters; the test still requires matching native content. The [measurement notes](measurements.md#dom-and-serialization-baseline) describe the timing boundaries and limits.

## W3C suite

```sh
python3 tools/conformance.py --fetch
python3 tools/conformance.py --pull --chunk 1 --output build/conformance-pull.json
python3 tools/conformance.py --dom --chunk 1 --output build/conformance-dom.json
python3 tools/conformance.py --roundtrip --chunk 1 --output build/conformance-roundtrip.json
```

The runner downloads the [20130923 W3C XML suite](https://www.w3.org/XML/Test/), verifies SHA-256 `9b61db9f5dbffa545f4b8d78422167083a8568c59bd1129f94138f936cf6fc1f`, checks extraction paths, and retains the upstream archive's notices. Downloading is explicit; normal library builds do not require network access. Python 3.12+ is required for the download/extraction path.

An independent Python Expat parser reads the suite manifest and its entities. Edition/version/namespace metadata determines applicable configurations. XML cases run in both well-formedness and validating modes; namespace-only cases run with namespace checks. Unsupported optional encodings are listed, and tests for XML/Namespaces 1.1 and earlier editions are excluded explicitly. The Fifth Edition case `x-rmt-008b` still runs: its document is `<?xml version="1.7"?>`, which the suite marks valid, and this processor must reject it. `TYPE=error` cases are informational because the specification does not require their rejection.

The pinned archive contains a stale `xml:base` for the `ht-bh.xml` group: `eduni/namespaces/misc/` instead of `eduni/misc/`. The harness records that exact path correction in its results. It does not skip those tests.

The runner reads checker JSON as bytes, preserving UTF-8 canonical output and diagnostics regardless of the host's default text encoding. Manifest correction checks use URI-style separators on Windows and Unix. `ctest --preset debug -L conformance` runs four runner regressions covering UTF-8 output under a simulated Windows code page, rejection diagnostics, malformed checker output, and Windows/POSIX manifest paths.

Operational failures, crashes, resource-limit rejections, and resolver failures cannot count as expected syntax/validity rejections. Cases with expected output also compare byte-for-byte historical Second Canonical Form, including normalized text/defaults, PIs, and notation declarations. This test representation is distinct from modern XML C14N.

The runner exits nonzero on any unexpected result. Its JSON includes the full case list, exclusions, output-check results, and parser diagnostics. Example alternate build: `--binary build-release/artaxerces-check --output build-release/conformance.json`.

`--dom` uses `DomParser` and projects the retained document into the canonical-output checker. This exercises tree content, attributes, DTD notation metadata, and processing instructions against the same W3C expected output. `--chunk` controls DOM source reads as well as external resource reads. CI runs single-byte DOM reads alongside the push and pull checks.

`--roundtrip` parses a DOM, serializes it, reparses with the same validation/resolver/base settings, and requires matching full DOM signatures before performing the normal W3C historical canonical expected-output checks. This catches changes to comments, namespace declarations, and DTD metadata which the historical canonical representation omits. CI runs it with single-byte source/resource reads. Ordinary comments/PIs with CR after entity expansion are an explicit serializer-profile exclusion because XML 1.0 literal output cannot preserve those characters; the focused tests verify rejection before any writes. Parsing acceptance alone is unchanged by that serialization limitation.

## Sanitizers and fuzzing

```sh
cmake --preset asan
cmake --build --preset asan
ctest --preset asan

# Use a Clang installation with libFuzzer (Homebrew LLVM on macOS).
cmake -S . -B build-fuzz -G Ninja \
  -DCMAKE_BUILD_TYPE=RelWithDebInfo \
  -DCMAKE_CXX_COMPILER=clang++ \
  -DARTAXERCES_FUZZ=ON -DARTAXERCES_BENCHMARKS=OFF
cmake --build build-fuzz
mkdir -p build-fuzz/corpus
printf '<r a="v">text</r>' > build-fuzz/corpus/seed
build-fuzz/artaxerces-fuzz -runs=1 tests/regressions/utf16-error-order.xml
build-fuzz/artaxerces-fuzz -max_total_time=60 -max_len=4096 build-fuzz/corpus
```

The fuzzer runs both validation modes, compares push and pull acceptance and normalized event traces for accepted documents, and uses bounded expansion, allocation, depth, and grammar limits. Whole-input push, randomized push feeds, and randomized pull reads must agree on acceptance and complete successful event traces, including namespace URIs and DTD/attribute metadata. Allocation-limit outcomes are operational failures and are excluded from the XML-equivalence assertion because buffer capacity can depend on chunking. The target instruments the parser itself, not just the driver. Preserve discovered inputs as regression fixtures. Rejected documents can report different first error categories depending on chunk/EOF timing; the fuzzer requires agreement on rejection, rather than on which independent error is encountered first. The retained UTF-16 regression covers this distinction.

Both fuzz targets also compare DOM acceptance against streaming acceptance and whole-input DOM trees against trees built from randomized source reads. They check tree links, adjacent-text coalescing, declaration metadata, and the combined peak-allocation limit. DOM allocation-limit outcomes are excluded from acceptance equivalence because retaining a document costs more memory than streaming it.

Accepted DOMs also undergo serialize/reparse checks in both fuzz targets, including fuzz-controlled external resources. These compare semantic trees while excluding source locations, XML declaration spelling, and defaulted-attribute provenance. Serializer output is limited to 1 MiB per fuzz case; operational allocation/output-limit outcomes and the documented unrepresentable CR comment/PI case are excluded from that round-trip assertion.

Accepted trees additionally run a bounded edit sequence: create, set attribute/text, move an original subtree, detach/reinsert, rename, append empty/nonempty text, serialize/reparse without the DTD, and erase. The edited comparison normalizes adjacent/empty text and excludes DTD types. Allocation/output limits and unresolved entities without a DOCTYPE are explicit operational exclusions. The document's retained DTD need not validate after editing.

## Independent implementations

Configure release benchmarks with installed libxml2/Xerces development packages, then run:

```sh
python3 tools/differential.py --cases 200 --seed 1701
```

This creates deterministic valid documents and byte mutations and compares acceptance and normalized event digests. A digest includes qualified names, namespace URIs, sorted non-XMLNS attributes, and all character data; text callback fragmentation is ignored. Failures are retained for inspection. Specifications adjudicate disagreements rather than a majority vote.

One recorded Xerces difference is explicitly adjudicated: it accepts `#IMPLIEDxref` without required whitespace before the next attribute definition in non-validating mode. Artaxerces and libxml2 reject it, consistent with XML production [53]. Other unexplained differences make the runner fail.

## GitHub Actions

The [GitHub Actions workflow](../.github/workflows/ci.yml) runs on pushes, pull requests, and manual dispatch. The portable matrix runs Debug and Release with static and shared libraries on each platform:

| Runner | Compiler | Configurations |
|---|---|---:|
| `ubuntu-24.04` | GCC 14 / libstdc++ | 4 |
| `macos-15` | Apple Clang / libc++ | 4 |
| `windows-2022` | Visual Studio 2022 / MSVC | 4 |
| `ubuntu-24.04` | Clang 20 / libc++ 20 | 1 (Release/static) |

OS-version labels and Linux compiler versions are explicit to avoid silent toolchain migrations; GitHub documents the supported [runner labels and images](https://github.com/actions/runner-images#available-images). Each of the 13 portable configurations builds all targets, runs the named CTest cases (including Expat, benchmark adapters, and the separately installed consumer), and checks W3C push/pull/DOM/round-trip behavior. Windows uses the selected Visual Studio configuration when locating executables. Python 3.12 is configured explicitly for the conformance download/extraction tooling.

Jobs continue independently when another matrix entry fails, and newer runs cancel stale work for the same branch or PR. Each job retains uniquely named JUnit XML, CTest/installed-consumer logs, conformance JSON, Expat results, benchmark-adapter reports, and configure diagnostics for 14 days, including on failure. The separate Linux sanitizer job runs ASan/UBSan tests and both fuzz targets, preserving their logs and crash artifacts. These jobs are configured; remote CI execution is separate from the local verification reported here.

## External-resource fuzzing and longer campaigns

`artaxerces-fuzz-external` tests fuzz-controlled external DTDs, external parameter entities, and general entities through a deterministic in-memory resolver. Resource reads use randomized boundaries, including UTF-8/UTF-16 splits. Unknown identifiers fail through the resolver; the harness never opens files or the network.

```sh
mkdir -p build-fuzz/external-corpus
printf '<!ELEMENT r ANY><!ENTITY g "text">' > build-fuzz/external-corpus/dtd
printf '<a>external text</a>' > build-fuzz/external-corpus/entity
build-fuzz/artaxerces-fuzz-external -max_total_time=300 -max_len=4096 build-fuzz/external-corpus
```

The manual GitHub Actions workflow accepts `fuzz_seconds` from 60 to 3,600 per target and defaults to 300 seconds. Ordinary push/PR runs use 60-second smoke sessions. The Linux sanitizer job uses Clang 20 with libstdc++ and its matching libFuzzer runtime; the separate portable Clang job tests libc++ 20. Clang 19+ exposes the concepts feature macro needed for libstdc++'s `std::expected`, as documented in the [LLVM release notes](https://releases.llvm.org/19.1.0/tools/clang/docs/ReleaseNotes.html). The two fuzz targets run as separate steps so a failure in one does not skip the other. The sanitizer job's timeout allows the maximum manual duration for both targets.

MSVC builds use `_ITERATOR_DEBUG_LEVEL=0`. Its checked iterators allocate container proxies through the supplied allocator, even in `noexcept` empty constructors and moves. Exhausting a bounded PMR resource there terminates the process instead of reporting an allocation failure. The definition is public and exported with the CMake target because public PMR containers require a matching ABI in consumers. Debug builds retain debug symbols, the debug CRT, and ordinary assertions. The existing constructor-failure and allocation sweeps exercise exhaustion and cleanup; the installed-consumer case checks the exported build settings. Portable CI gives each CTest case a 180-second timeout so a stalled process cannot consume the entire job.

The structured-XML optimization adds regression cases around the eight-entry cutoff, including namespace declarations and DTD defaults, and larger lists with 16 and 64 ordinary attributes. Both interfaces and validation modes exercise explicit duplicates, collisions between namespace aliases and DTD defaults, and attribute-vector growth. Allocation failures are swept through both temporary-set fallback paths, and event metadata is checked across declarations, elements, empty CDATA, comments, and processing instructions. [Structured verification](../reports/structured-verification.json) records the corresponding local conformance, differential, sanitizer, and fuzz results.

The grammar-memory regressions build a 4,096-declaration catalog, check that peak allocation stays close to retained allocation, and exercise the exact measured live-byte budget and one byte less. Forward ATTLIST declarations, long names, content models, and declaration-summary fields are checked across name-table growth. An allocation-failure sweep checks cleanup throughout node construction, field assignment, rehashing, and declaration replacement. The [grammar-memory investigation](grammar-memory.md) links the retained allocation and timing reports.

With benchmarks enabled, `artaxerces-memory wf|dtd FILE [CHUNK_BYTES]` records live allocation histograms at DOCTYPE, the first element, and EOF, plus the histogram at peak allocation. The tool requires its counters to agree with `memory_stats()` and checks that parser destruction releases every tracked allocation. Its profiling metadata is outside the parser resource; it measures requested parser allocation, not throughput or process RSS. `tools/grammar_audit.py` pairs these profiles with separate, interleaved timing workers and verifies matching document digests and declaration counts.

`artaxerces-memory --dom wf|dtd FILE [CHUNK_BYTES]` profiles a retained DOM under a raised 512 MiB budget for trusted benchmark inputs. It reports node/attribute counts, object sizes for the current compiler/library, retained and peak allocation histograms, and complete cleanup. `tools/dom_compare.py` pairs separately compiled before/after DOM profilers with interleaved native phase timings; standard fixtures run both validation modes, while unique-name/URI stress fixtures run in well-formedness mode. [DOM investigation](dom-memory.md) documents the reproducible commands and measurement boundaries.
