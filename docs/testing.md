# Verification

Run `ctest --test-dir build --output-on-failure` after configuring and building. The focused tests exercise push/pull equivalence across all fixed chunk sizes for representative documents, UTF-16 byte splits, namespaces and scope restoration, defaults and content models, entity recursion/balancing, truncation, source diagnostics, resolver failures, cancellation, resource limits, allocation-failure cleanup, and streaming allocation growth.

## W3C suite

```sh
python3 tools/conformance.py --fetch
python3 tools/conformance.py --pull --chunk 1 --output build/conformance-pull.json
```

The runner downloads the [20130923 W3C XML suite](https://www.w3.org/XML/Test/), verifies SHA-256 `9b61db9f5dbffa545f4b8d78422167083a8568c59bd1129f94138f936cf6fc1f`, checks extraction paths, and retains the upstream archive's notices. Downloading is explicit; normal library builds do not require network access. Python 3.12+ is required for the download/extraction path.

An independent Python Expat parser reads the suite manifest and its entities. Edition/version/namespace metadata determines applicable configurations. XML cases run in both well-formedness and validating modes; namespace-only cases run with namespace checks. Unsupported optional encodings are listed, and tests for XML/Namespaces 1.1 and earlier editions are excluded explicitly. `TYPE=error` cases are informational because the specification does not require their rejection.

The pinned archive contains a stale `xml:base` for the `ht-bh.xml` group: `eduni/namespaces/misc/` instead of `eduni/misc/`. The harness records that exact path correction in its results. It does not skip those tests.

Operational failures, crashes, resource-limit rejections, and resolver failures cannot count as expected syntax/validity rejections. Cases with expected output also compare byte-for-byte historical Second Canonical Form, including normalized text/defaults, PIs, and notation declarations. This test representation is distinct from modern XML C14N.

The runner exits nonzero on any unexpected result. Its JSON includes the full case list, exclusions, output-check results, and parser diagnostics. Example alternate build: `--binary build-release/artaxerces-check --output build-release/conformance.json`.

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
