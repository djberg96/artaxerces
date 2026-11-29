# Correctness, speed, and memory measurements

The checked-in reports capture a local macOS/ARM64 run with Apple Clang 21, C++23, and `-O3 -DNDEBUG`. Competitors are libxml2 2.15.4 and Xerces-C++ 3.3.0. Remote portability CI is configured but has not been executed in this workspace.

## Reproduce

```sh
cmake --preset release
cmake --build --preset release
python3 tools/conformance.py --fetch --binary build-release/artaxerces-check --output build-release/conformance.json
python3 tools/conformance.py --binary build-release/artaxerces-check --pull --chunk 1 --output build-release/conformance-pull.json
python3 tools/differential.py --cases 200 --seed 1701
python3 tools/benchmark.py --sizes 1024,1048576 --repeats 3 --output build-release/baseline.json
python3 tools/memory.py
```

Use `CMAKE_PREFIX_PATH` to select installed competitor versions. `artaxerces-bench --list` reports the compiled adapters and versions. Without optional competitor packages, the harness can measure Artaxerces alone; differential testing requires at least one independent implementation.

The full benchmark command defaults to 1 KiB, 64 KiB, 1 MiB, 16 MiB, and 256 MiB targets with five timed samples. Dense entity expansion can make that full sweep expensive. The initial recorded speed sweep uses 1 KiB and 1 MiB targets, and the separate memory sweep reaches 256 MiB. Actual file sizes, rather than target sizes, determine throughput.

## What the numbers mean

Every timing sample runs in a fresh process. The harness verifies known-invalid DTD cases against every adapter before benchmarking. It then requires matching normalized event digests across engines, input modes, validation modes, warmups, timed samples, and allocation-instrumented runs. Digests include qualified names, namespace URIs, sorted attributes, and character data, with text fragmentation ignored.

Artaxerces uses its push API, Xerces uses SAX2, and libxml2 uses its native validating `xmlTextReader`. These are API-level comparisons with equivalent document content and validation requirements. API choices affect costs: Xerces exposes UTF-16 that the adapter converts to UTF-8, while a reader can buffer a complete text node. The results do not establish the best attainable performance of every API offered by either competitor.

Library-global initialization and resident-input loading occur before timing. Per-document parser construction, parsing, event consumption, and destruction are timed. Streamed input uses bounded reads; resident input is loaded before timing and remains part of process memory. Each case has one warmup, three timed samples, medians and standard deviations, and a separate allocation-instrumented run.

Allocation measurements count requested bytes routed through Artaxerces' PMR resource, Xerces' parser memory manager, or libxml2's allocator hooks. They exclude application callback scratch space and allocator bookkeeping. libxml2's allocator-hook API is deprecated on some platform SDKs; it is used only in the optional measurement worker. Artaxerces' normal resource-budget accounting remains enabled during timing.

RSS is the operating system's whole-process high-water mark, normalized to bytes on each platform. It includes runtime/shared-library state, input storage, allocation overhead, and transient peaks. The report retains the pre-parse RSS as context; subtracting it does not yield an exact parser heap measurement.

The benchmark deliberately raises entity limits for trusted generated corpora, uses libxml2's `XML_PARSE_HUGE` and amplification allowance where supported, and enables no built-in network fetching. These settings are measurement configuration, not recommended application defaults. Corpus hashes, source hashes, compiler flags, versions, raw samples, and allocation samples are preserved in the JSON.

Results are advisory baselines. Correctness and streaming-allocation checks are release gates; throughput thresholds require a controlled runner and more history.

## Recorded results

Recorded 28 November 2026. Full data: [verification](../reports/verification.json), [W3C cases](../reports/conformance.json), [differential cases](../reports/differential.json), [speed samples](../reports/baseline.json), and [memory samples](../reports/memory.json).

Each of the push, single-byte pull, and sanitizer W3C runs passed 3,896 recognition checks with 711 expected-output comparisons and zero unexpected failures. The report lists 17 optional-encoding exclusions, 38 informational cases, and 584 specification-profile exclusions. Focused tests and the installed-package consumer passed.

Differential testing compared 400 case/mode combinations with zero unexplained disagreements; one Xerces disagreement is adjudicated against the specification. The final sanitizer-backed fuzz session completed 289,338 executions in 61 seconds with no reported finding. This was a smoke session, not an extended security assessment.

### Streamed throughput with DTD validation

Median MiB/s for approximately 1 MiB inputs; larger values mean more input bytes processed per second. All three engines produced the same normalized results.

| Workload | Artaxerces | libxml2 reader | Xerces SAX2 |
|---|---:|---:|---:|
| text | 133.68 | 499.55 | 249.00 |
| elements | 35.85 | 48.00 | 53.36 |
| attributes | 40.65 | 55.69 | 52.81 |
| namespaces | 39.61 | 56.31 | 62.66 |
| unicode | 179.69 | 229.34 | 205.45 |
| nesting | 39.28 | 59.29 | 64.88 |
| entities | 28.24 | 68.33 | 0.15 |
| dtd | 37.75 | 60.50 | 70.59 |

Artaxerces trails both competitors on most of these fixtures. Xerces is much slower on the dense repeated-entity fixture. These observations establish initial optimization targets; they do not justify a general speed advantage claim.

### Memory growth

Artaxerces tracked allocation while streaming text:

| Input target | Peak requested parser bytes | Whole-process peak RSS |
|---|---:|---:|
| 1 MiB | 45,344 | 6.11 MiB |
| 16 MiB | 45,344 | 6.11 MiB |
| 256 MiB | 45,344 | 6.11 MiB |

Grammar and identity information grows even when document text can be streamed. Peak tracked allocation for the larger retained-state fixtures:

| Retained information | Artaxerces | libxml2 reader | Xerces SAX2 |
|---|---:|---:|---:|
| 256 MiB text segment | 44.3 KiB | 777.64 MiB | 4.21 MiB |
| 32,768 IDs and IDREFs | 3.79 MiB | 11.49 MiB | 3.48 MiB |
| 4,096 element declarations | 3.92 MiB | 1.20 MiB | 2.94 MiB |

The libxml2 reader retains complete text-node data, which strongly affects the long-text fixture; this does not describe libxml2 SAX memory use. Artaxerces currently spends more memory on the large grammar catalog than either competitor. The JSON retains both allocation and RSS measurements for every case.
