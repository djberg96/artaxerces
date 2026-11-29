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

The benchmark exposes separate `artaxerces` (push events) and `artaxerces-pull` (`PullReader` events) adapters. Xerces uses SAX2, and libxml2 uses its native validating `xmlTextReader`. Each sample and throughput row includes an `api` field: `push_events`, `pull_events`, `sax2`, or `pull_nodes`. These are API-level comparisons with equivalent document content and validation requirements. API choices affect costs: Xerces exposes UTF-16 that the adapter converts to UTF-8; libxml2's reader returns complete text-node values, while Artaxerces pull events can fragment a single text node. Selecting a pull interface does not imply equal buffering requirements. The results do not establish the best attainable performance of every API offered by either competitor. The historical reports below measure Artaxerces push parsing.

To select adapters explicitly:

```sh
python3 tools/benchmark.py --engines artaxerces,artaxerces-pull,libxml2 --sizes 1048576,16777216 --modes stream --validation dtd --repeats 5 --output build-release/pull-comparison.json
python3 tools/memory.py --engines artaxerces,artaxerces-pull,libxml2 --output build-release/pull-memory.json
```

The pull adapter consumes the existing `PullReader` directly through a bounded-read `ByteSource`; it builds no event queue or document tree. Both file-stream and resident-input modes run the same normalized event consumer as the push adapter. DTD adapter self-tests and output digests are checked independently for both Artaxerces adapters.

Library-global initialization and resident-input loading occur before timing. Per-document parser construction, parsing, event consumption, and destruction are timed. Streamed input uses bounded reads; resident input is loaded before timing and remains part of process memory. Each case has one warmup, three timed samples, medians and standard deviations, and a separate allocation-instrumented run.

Allocation measurements count requested bytes routed through Artaxerces' PMR resource, Xerces' parser memory manager, or libxml2's allocator hooks. They exclude application callback scratch space and allocator bookkeeping. libxml2's allocator-hook API is deprecated on some platform SDKs; it is used only in the optional measurement worker. Artaxerces' normal resource-budget accounting remains enabled during timing. The libxml2 realloc hook uses native `realloc`, counting the replacement's logical requested size; allocator-internal relocation is outside these counters.

RSS is the operating system's whole-process high-water mark, normalized to bytes on each platform. It includes runtime/shared-library state, input storage, allocation overhead, and transient peaks. The report retains the pre-parse RSS as context; subtracting it does not yield an exact parser heap measurement. The memory runner now takes RSS and elapsed time from a fresh process without allocator hooks, and allocation counters from a separate instrumented process. `allocation_sample` preserves the instrumented process's full output, including its distinct RSS. Both processes must produce matching digests and element/text counts. `streaming_plateaus` checks allocation growth independently for each selected Artaxerces adapter.

**Historical memory caveat:** the saved reports below used an allocate-copy-free replacement for `realloc`, which artificially forced overlapping old/new allocations and increased RSS. Their libxml2 allocation peaks and hooked RSS describe that instrumented configuration. In a later check of the same 256 MiB single-text-node fixture, native libxml2 reader RSS was about 350 MiB versus about 1,122 MiB with those old hooks. The reported 777.64 MiB allocation peak is not a general libxml2 SAX or native-RSS result. New reports use the corrected hook and separate native RSS; keep these measurement methods distinct when comparing historical results.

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

## Follow-up investigation

The initial report above is preserved as the baseline from the initial commit (`0d68574`). The [dense-entity investigation](entity-investigation.md) identifies Xerces' macOS exception-unwinding cost with native profiles, callback controls, and independent input-size/reference-count sweeps. Its standalone reproducer links only Xerces.

The [core optimization comparison](../reports/core-optimization.json) measures the later printable-ASCII path against a frozen pre-change executable, with five interleaved samples per version and matching event digests. The before/after data separates this change from the original cross-library baseline. Follow-up validation and memory results are recorded separately.

### Follow-up results

The final change passed the same 3,896 conformance checks and 711 output checks in release push, single-byte pull, and sanitizer runs. Differential checks retain zero unexplained disagreements. Both APIs also validate the W3C suite manifest itself with its external DTD and entity resources. [Follow-up verification](../reports/followup-verification.json) records source hashes and campaign details.

Five interleaved before/after samples on approximately 16 MiB inputs with DTD validation:

| Workload | Before MiB/s | After MiB/s | Speed ratio |
|---|---:|---:|---:|
| text | 136.64 | 619.43 | 4.533× |
| elements | 35.17 | 35.37 | 1.006× |
| attributes | 40.12 | 40.37 | 1.006× |
| namespaces | 38.63 | 39.11 | 1.012× |
| unicode | 175.44 | 178.30 | 1.016× |
| nesting | 39.74 | 39.57 | 0.996× |
| entities | 28.19 | 28.18 | 1.000× |
| dtd | 41.37 | 41.75 | 1.009× |

The large-text case improves about 4.5×. Other cases in this controlled comparison remain close to the baseline; raw samples and variability are retained. The implementation uses a bounded prefix hint and attempts bulk consumption at event boundaries, leaving the scalar character loop intact.

A fresh [cross-library text comparison](../reports/text-after.json), using the existing adapter settings and three timed samples, measured the following at approximately 16 MiB with DTD validation:

| Engine | MiB/s |
|---|---:|
| artaxerces | 584.15 |
| libxml2 | 541.23 |
| xerces | 270.42 |

These are text-workload results, not a claim about all XML workloads. Tracked streaming allocation is now **49,296 bytes (48.1 KiB)** at all three input targets (1, 16, and 256 MiB). This is about 3.9 KiB above the original snapshot because buffer growth changed; it remains independent of document length. Grammar and identity-table measurements remain in the [updated memory report](../reports/memory-after.json).

## Structured XML optimization

The next optimization compares the parser at `d6c2787` with the changed source, using frozen before/after executables. Native one-second samples on approximately 128 MiB element, attribute, and namespace fixtures identified character-by-character markup processing, event-field copying/resetting, and temporary attribute-set allocations. The [before](../reports/profiles/structured-attributes-before.txt) and [after](../reports/profiles/structured-attributes-after.txt) attribute profiles retain the call stacks; profiling runs are separate from the timings below.

The change removes a redundant event reset and keeps up to eight temporary duplicate-detection keys on the stack. Larger lists use PMR hash sets. When the complete attribute count is known, the set reserves its table directly; this avoids an expensive transition just above the cutoff. Expanded-name keys borrow the URI and local name instead of allocating and concatenating a string. The public API is unchanged.

The [standard workload comparison](../reports/structured-optimization.json) uses one warmup per version and five interleaved samples in randomized order. It covers all eight workloads at approximately 1 and 16 MiB in both validation modes, and checks matching event digests. DTD-validating results at approximately 16 MiB:

| Workload | Before MiB/s | After MiB/s | Speed ratio |
|---|---:|---:|---:|
| text | 619.95 | 617.03 | 0.995× |
| elements | 35.70 | 37.69 | 1.056× |
| attributes | 40.50 | 50.16 | 1.239× |
| namespaces | 38.29 | 49.94 | 1.304× |
| unicode | 178.74 | 180.78 | 1.011× |
| nesting | 41.35 | 43.86 | 1.061× |
| entities | 28.87 | 28.86 | 1.000× |
| dtd | 39.67 | 48.84 | 1.231× |

The [wide-attribute comparison](../reports/structured-wide-attributes.json) separately tests approximately 4 MiB documents containing repeated tags with equal-length attribute names. Five interleaved samples are retained per version and validation mode. DTD-validating speed ratios:

| Attributes per tag | Speed ratio |
|---|---:|
| 8 | 1.137× |
| 9 | 1.037× |
| 16 | 1.034× |
| 32 | 1.013× |
| 64 | 1.041× |
| 256 | 1.048× |

A [nine-sample Unicode check](../reports/structured-unicode-check.json) investigates variation in the standard run; its DTD-validating ratio is 1.003×. Small timing differences should be assessed with the retained samples and standard deviations.

The [fresh library comparison](../reports/structured-libraries.json) uses the same adapters, digest work, streaming mode, 16 MiB inputs, DTD validation, one warmup and five timed samples. These are complete parse-and-consume measurements on this macOS machine:

| Workload | Artaxerces MiB/s | libxml2 reader MiB/s | Xerces SAX2 MiB/s | Artaxerces / Xerces |
|---|---:|---:|---:|---:|
| elements | 37.53 | 49.68 | 54.47 | 0.689× |
| attributes | 51.39 | 55.46 | 52.57 | 0.978× |
| namespaces | 47.80 | 56.71 | 63.10 | 0.757× |
| nesting | 41.21 | 59.22 | 66.70 | 0.618× |
| dtd | 51.48 | 63.07 | 70.34 | 0.732× |

The attribute fixture's tracked allocation count falls from 3,813,006 to 41; this removes allocation churn rather than trading a large retained buffer for speed. The [new memory sweep](../reports/structured-memory.json) again measures **49,296 requested parser bytes (48.1 KiB)** for streaming text at 1, 16, and 256 MiB. Peak requested bytes decrease slightly on the attribute-bearing structured fixtures and wide-attribute cases. These heap counters exclude stack storage, including the bounded inline key arrays. Grammar and identity tables still grow with retained information.

All 3,896 conformance cases and 711 output comparisons pass in release push, single-byte pull, and sanitizer runs. Differential checks have zero unexplained disagreements; new allocation-failure, duplicate/default/namespace, and event-metadata regressions pass. [Structured verification](../reports/structured-verification.json) records source hashes and the final fuzz campaigns. No remote CI result is implied.

Character-by-character markup decoding remains prominent in the after profile. It is the next measured target; a faster ASCII markup path would need to preserve token boundaries, Unicode validation, newline handling, and source coordinates.

Reproduce the before/after measurements after preserving a release binary and `parser.cpp` from the baseline commit:

```sh
python3 tools/core_compare.py --before .cache/structured-before/artaxerces-bench --before-commit d6c2787 --output reports/structured-optimization.json
python3 tools/core_compare.py --before .cache/structured-before/artaxerces-bench --before-commit d6c2787 --workloads '' --attribute-counts 8,9,16,32,64,256 --sizes 4194304 --output reports/structured-wide-attributes.json
python3 tools/benchmark.py --sizes 16777216 --workloads elements,attributes,namespaces,nesting,dtd --modes stream --validation dtd --repeats 5 --output reports/structured-libraries.json
python3 tools/memory.py --output reports/structured-memory.json
```

## Pull-reader comparison and corrected memory measurements

The library already provided `PullReader`; the benchmark now measures it independently of the push adapter. The [pull comparison](../reports/pull-libraries.json) uses approximately 16 MiB streamed inputs, DTD validation, one warmup and five timed samples. All adapters pass DTD acceptance/rejection self-tests and produce matching normalized digests.

| Workload | Artaxerces push MiB/s | Artaxerces pull MiB/s | libxml2 reader MiB/s |
|---|---:|---:|---:|
| text | 540.40 | 559.42 | 477.02 |
| elements | 33.49 | 32.88 | 45.57 |
| attributes | 44.99 | 44.37 | 47.80 |
| namespaces | 43.74 | 42.31 | 50.16 |
| unicode | 158.94 | 159.28 | 201.00 |
| nesting | 38.90 | 37.84 | 53.69 |
| dtd | 45.96 | 44.57 | 57.03 |

The two Artaxerces interfaces are within about 4% on these fixtures. Use the same-run comparisons and retained raw samples when assessing differences; the historical runs above used different sessions.

The [corrected memory sweep](../reports/pull-memory.json) checks push and pull allocation plateaus independently. Both use **49,288 peak requested parser bytes (48.1 KiB)** on 1, 16, and 256 MiB text inputs. For the 256 MiB continuous-text fixture:

| Adapter | Peak requested parser allocation | Native whole-process peak RSS |
|---|---:|---:|
| Artaxerces push | 48.1 KiB | 6.14 MiB |
| Artaxerces pull | 48.1 KiB | 6.14 MiB |
| libxml2 reader | 603.76 MiB | 350.48 MiB |
| Xerces SAX2 | 4.21 MiB | 21.44 MiB |

Requested allocation includes block capacity and can exceed resident physical memory. The libxml2 instrumented sample now has about 350.50 MiB peak RSS, close to the native sample, rather than the approximately 1,122 MiB observed with the old allocate-copy-free hook. The API distinction still matters: Artaxerces pull returns fragments within a text node, while libxml2's reader returns the entire value. This fixture demonstrates that buffering difference; a SAX comparison for libxml2 and DOM comparisons remain separate measurement work.
