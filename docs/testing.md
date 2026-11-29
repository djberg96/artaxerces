# Verification

Run `ctest --test-dir build --output-on-failure` after configuring and building. The focused tests exercise push/pull equivalence across all fixed chunk sizes for representative documents, UTF-16 byte splits, namespaces and scope restoration, defaults and content models, entity recursion/balancing, truncation, source diagnostics, resolver failures, cancellation, resource limits, allocation-failure cleanup, and streaming allocation growth.

Each named `TEST_CASE` is registered individually with CTest and labeled `parser`, `dom`, `serializer`, or `benchmark`. Names are discovered from the test source during CMake configuration; adding or renaming a case triggers configuration on the next build. Input-chunk and allocation-failure sweeps remain loops within the case for the behavior they exercise. Failures identify the case, source file, line, and failed expression.

Focused `parser.pull_reader.*` cases cover lazy reads, source ownership, repeated EOF, sticky source errors, missing input, bounded text fragments/memory, and moves during parsing. `benchmark.allocations.*` checks realloc data preservation, logical allocation peaks, alignment, failure behavior, and zero-size/null requests. These allocation tests run even when benchmark executables are disabled. With benchmarks and a Python interpreter enabled, `benchmark.push_pull_adapters` also verifies the two Artaxerces adapters across every generated workload, both input modes, both validation modes, and native/instrumented samples; the runner performs DTD acceptance/rejection self-tests before comparison.

The serializer cases (`ctest --preset debug -L serializer`) cover escaping and normalized whitespace, namespace scopes/resets, mixed content, comments/PIs, UTF-16 to UTF-8 conversion, declaration/standalone handling, DTD defaults and optional omission, external entities without writer-side resolution, unresolved references, and duplicate DTD miscellaneous markup. Round trips compare node kinds, names, namespace URIs, attribute values, content, and DTD data; they intentionally omit source coordinates, XML declaration spelling, and attribute-default provenance. Sink tests exercise short writes, UTF-8 byte splits, invalid counts, structured errors/cancellation, exceptions, exact output limits, partial output, and document reuse. Large output checks bounded write spans, and a 2,048-level tree exercises iterative traversal.

```sh
ctest --preset debug -N                              # List cases without running them.
ctest --preset debug -L dom                          # Run all DOM cases.
ctest --preset debug -R '^parser\.chunk_boundaries\.' # Run a related set.
ctest --preset debug -R '^dom\.ownership_and_moves$'   # Run one case.
ctest --preset debug --rerun-failed                   # Repeat failed cases.
```

The test executables also accept `--list-tests` or an exact case name, such as `./build/artaxerces-dom-tests dom.ownership_and_moves`. Running an executable without arguments runs all its cases and reports each result. Unknown names fail with exit code 2. The W3C suite and timed fuzz campaigns are separate from these local CTest cases and require the commands below.

The DOM tests exercise document/parser/input lifetimes, stable pointers across moves, parent/child/sibling links, qualified and expanded attribute lookup, namespace declarations, text coalescing, CDATA and entity expansion, DTD metadata and miscellaneous-node ownership, skipped entities, UTF-16 byte splits, external source locations, late IDREF failures, source errors/exceptions, and parser reuse. A failure-injection sweep checks every allocation through successful DOM construction, verifies complete cleanup, and compares document statistics with the upstream resource. Exact-peak and one-byte-less limits check the combined parser/tree budget. Large text with single-byte reads and a 2,048-level tree exercise coalescing and iterative text collection/destruction.

## W3C suite

```sh
python3 tools/conformance.py --fetch
python3 tools/conformance.py --pull --chunk 1 --output build/conformance-pull.json
python3 tools/conformance.py --dom --chunk 1 --output build/conformance-dom.json
python3 tools/conformance.py --roundtrip --chunk 1 --output build/conformance-roundtrip.json
```

The runner downloads the [20130923 W3C XML suite](https://www.w3.org/XML/Test/), verifies SHA-256 `9b61db9f5dbffa545f4b8d78422167083a8568c59bd1129f94138f936cf6fc1f`, checks extraction paths, and retains the upstream archive's notices. Downloading is explicit; normal library builds do not require network access. Python 3.12+ is required for the download/extraction path.

An independent Python Expat parser reads the suite manifest and its entities. Edition/version/namespace metadata determines applicable configurations. XML cases run in both well-formedness and validating modes; namespace-only cases run with namespace checks. Unsupported optional encodings are listed, and tests for XML/Namespaces 1.1 and earlier editions are excluded explicitly. `TYPE=error` cases are informational because the specification does not require their rejection.

The pinned archive contains a stale `xml:base` for the `ht-bh.xml` group: `eduni/namespaces/misc/` instead of `eduni/misc/`. The harness records that exact path correction in its results. It does not skip those tests.

Operational failures, crashes, resource-limit rejections, and resolver failures cannot count as expected syntax/validity rejections. Cases with expected output also compare byte-for-byte historical Second Canonical Form, including normalized text/defaults, PIs, and notation declarations. This test representation is distinct from modern XML C14N.

The runner exits nonzero on any unexpected result. Its JSON includes the full case list, exclusions, output-check results, and parser diagnostics. Example alternate build: `--binary build-release/artaxerces-check --output build-release/conformance.json`.

`--dom` uses `DomParser` and projects the retained document into the canonical-output checker. This exercises tree content, attributes, DTD notation metadata, and processing instructions against the same W3C expected output. `--chunk` controls DOM source reads as well as external resource reads. CI runs single-byte DOM reads alongside the push and pull checks.

`--roundtrip` parses a DOM, serializes it, reparses with the same validation/resolver/base settings, and requires matching historical canonical output before performing the normal W3C expected-output checks. CI runs it with single-byte source/resource reads. Ordinary comments/PIs with CR after entity expansion are an explicit serializer-profile exclusion because XML 1.0 literal output cannot preserve those characters; the focused tests verify rejection before any writes. Parsing acceptance alone is unchanged by that serialization limitation.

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

## Independent implementations

Configure release benchmarks with installed libxml2/Xerces development packages, then run:

```sh
python3 tools/differential.py --cases 200 --seed 1701
```

This creates deterministic valid documents and byte mutations and compares acceptance and normalized event digests. A digest includes qualified names, namespace URIs, sorted non-XMLNS attributes, and all character data; text callback fragmentation is ignored. Failures are retained for inspection. Specifications adjudicate disagreements rather than a majority vote.

One recorded Xerces difference is explicitly adjudicated: it accepts `#IMPLIEDxref` without required whitespace before the next attribute definition in non-validating mode. Artaxerces and libxml2 reject it, consistent with XML production [53]. Other unexplained differences make the runner fail.

The GitHub Actions configuration runs portable builds, focused tests, and W3C push/pull checks on Linux, macOS, and Windows, plus a Linux sanitizer/fuzz job. These jobs are configured; remote CI execution is separate from the local verification reported here.

## External-resource fuzzing and longer campaigns

`artaxerces-fuzz-external` tests fuzz-controlled external DTDs, external parameter entities, and general entities through a deterministic in-memory resolver. Resource reads use randomized boundaries, including UTF-8/UTF-16 splits. Unknown identifiers fail through the resolver; the harness never opens files or the network.

```sh
mkdir -p build-fuzz/external-corpus
printf '<!ELEMENT r ANY><!ENTITY g "text">' > build-fuzz/external-corpus/dtd
printf '<a>external text</a>' > build-fuzz/external-corpus/entity
build-fuzz/artaxerces-fuzz-external -max_total_time=300 -max_len=4096 build-fuzz/external-corpus
```

The manual GitHub Actions workflow accepts `fuzz_seconds` from 60 to 3,600 per target. Ordinary push/PR runs retain 60-second smoke sessions. The Linux sanitizer job uses Clang's default libstdc++ to match the distribution's prebuilt libFuzzer runtime; the separate portable Clang job still tests libc++.

The initial commit's CI run passed Linux/GCC, Linux/Clang/libc++, and macOS. Its Linux fuzz link failed because the prebuilt runtime required libstdc++, and the Windows test process terminated. Inspection found an unhandled constructor-allocation path in its failure-injection test. The failure sweep now handles allocation exceptions during construction, which standard-library container implementations can legitimately perform. An explicit constructor-failure regression covers that contract locally. Updated remote results require running the changed workflow after publication.

The structured-XML optimization adds regression cases around the eight-entry cutoff, including namespace declarations and DTD defaults, and larger lists with 16 and 64 ordinary attributes. Both interfaces and validation modes exercise explicit duplicates, collisions between namespace aliases and DTD defaults, and attribute-vector growth. Allocation failures are swept through both temporary-set fallback paths, and event metadata is checked across declarations, elements, empty CDATA, comments, and processing instructions. [Structured verification](../reports/structured-verification.json) records the corresponding local conformance, differential, sanitizer, and fuzz results.

The grammar-memory regressions build a 4,096-declaration catalog, check that peak allocation stays close to retained allocation, and exercise the exact measured live-byte budget and one byte less. Forward ATTLIST declarations, long names, content models, and declaration-summary fields are checked across name-table growth. An allocation-failure sweep checks cleanup throughout node construction, field assignment, rehashing, and declaration replacement. [Grammar verification](../reports/grammar-verification.json) records the corresponding local checks.

With benchmarks enabled, `artaxerces-memory wf|dtd FILE [CHUNK_BYTES]` records live allocation histograms at DOCTYPE, the first element, and EOF, plus the histogram at peak allocation. The tool requires its counters to agree with `memory_stats()` and checks that parser destruction releases every tracked allocation. Its profiling metadata is outside the parser resource; it measures requested parser allocation, not throughput or process RSS. `tools/grammar_audit.py` pairs these profiles with separate, interleaved timing workers and verifies matching document digests and declaration counts.
