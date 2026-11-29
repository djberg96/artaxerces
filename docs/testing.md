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

The fuzzer runs both validation modes, compares push and pull acceptance and normalized event traces for accepted documents, and uses bounded expansion, allocation, depth, and grammar limits. The target instruments the parser itself, not just the driver. Preserve discovered inputs as regression fixtures. Rejected documents can report different first error categories depending on chunk/EOF timing; the fuzzer requires agreement on rejection, rather than on which independent error is encountered first. The retained UTF-16 regression covers this distinction.

## Independent implementations

Configure release benchmarks with installed libxml2/Xerces development packages, then run:

```sh
python3 tools/differential.py --cases 200 --seed 1701
```

This creates deterministic valid documents and byte mutations and compares acceptance and normalized event digests. A digest includes qualified names, namespace URIs, sorted non-XMLNS attributes, and all character data; text callback fragmentation is ignored. Failures are retained for inspection. Specifications adjudicate disagreements rather than a majority vote.

One recorded Xerces difference is explicitly adjudicated: it accepts `#IMPLIEDxref` without required whitespace before the next attribute definition in non-validating mode. Artaxerces and libxml2 reject it, consistent with XML production [53]. Other unexplained differences make the runner fail.

The GitHub Actions configuration runs portable builds, focused tests, and W3C push/pull checks on Linux, macOS, and Windows, plus a Linux sanitizer/fuzz job. These jobs are configured; remote CI execution is separate from the local verification reported here.
