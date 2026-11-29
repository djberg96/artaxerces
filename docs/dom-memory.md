# DOM storage investigation

The stabilization baseline identified owning-DOM storage as a larger memory target than the streaming core. On its approximately 1 MiB empty-element fixture, Artaxerces retained 83,880,696 requested bytes, versus about 30 MiB for libxml2's DOM. Streaming allocation plateaus describe different APIs and do not predict DOM retention.

## Allocation evidence

`artaxerces-memory --dom dtd FILE` routes all variable DOM/parser storage through the existing allocation profiler. It checks its counts against `Document::memory_stats()`, walks the retained tree, records requested-block histograms, and verifies zero retained bytes after document destruction. The observer's metadata uses the ordinary allocator; its process RSS and elapsed time are not performance measurements.

The element fixture contains 262,123 nodes, including the document and DOCTYPE. Before this change, `sizeof(Node)` is 304 bytes on the measured Apple Clang/libc++ configuration. Those node allocations account for 79,685,392 bytes, approximately 95% of retained requested allocation. The ownership and root-child pointer vectors account for another 4,194,304 bytes. This directs the first change toward node representation.

## Representation and ownership

The private node representation uses a union selected by `NodeKind`. Elements carry name/URI handles and child/attribute vectors; document/DOCTYPE nodes carry container data; leaves carry content data. Empty elements no longer pay for owning local-name, source, and value strings. Local names are derived from qualified names under the document's namespace policy. The node object is now 160 bytes on this configuration; sizes can differ across standard libraries and debug modes.

Qualified names, namespace URIs, and source identifiers share immutable entries in a document-owned PMR hash set. Rehashing preserves their addresses. Acquired entries are reference-counted, and rename operations hold temporary references until the existing staged commit succeeds. Erasure releases obsolete identifiers; a cache retains at most eight unused identifiers of at most 16 bytes to reduce repeated-edit allocation churn. Longer unused identifiers are released immediately. Hash-table/vector capacities may remain allocated for reuse. Text and attribute values remain owning strings.

Nodes remain individually allocated and stable across edits, detachment, and document moves. Explicit subtree erasure releases nodes and their identifier references. Bulk document destruction destroys node payloads iteratively and then destroys the identifier pool once. All pool entries, buckets, and variable string buffers remain inside the live-byte budget. There is no document-wide arena retaining erased node objects.

Public source APIs and their ownership rules remain the same. `Node`'s private binary layout changes, so existing consumers must rebuild against the matching headers and library.

## Controlled comparison

The [before/after report](../reports/dom-compaction.json) compares a frozen `c0e1347` executable with the changed build on the same macOS/ARM64 host. Both use Apple Clang and release flags. Each standard workload runs approximately 1 KiB and 1 MiB inputs in both validation modes, one warmup, and five randomized/interleaved native samples per version. Two additional fixtures have 16,384 distinct names or namespace URIs and run in well-formedness mode. This produces 30 comparison rows. Separate before/after profilers use the same profiling source compiled against each node representation.

Every native sample must have the same normalized digest, element/text counts, and serialized byte count. Allocation profiles must traverse the same node/attribute/child counts and release every counted allocation. Raw phase samples, deviations, sample order, corpus hashes, binary hashes, source hashes, and compiler-cache flags are retained. A ratio above 1 in the report's `before_over_after` phase fields means the changed version is faster. Profile-observer overhead is excluded from native timings. Cross-library comparisons and independent Expat verification are recorded separately.

The following requested-byte figures use approximately 1 MiB inputs with DTD validation. They describe retained allocation, not native RSS.

| Workload | Before MiB | After MiB | Reduction | Parse speed ratio | Serialize speed ratio |
|---|---:|---:|---:|---:|---:|
| text | 1.99 | 1.99 | 0.0% | 0.970× | 0.921× |
| elements | 79.99 | 44.00 | 45.0% | 0.987× | 9.831× |
| attributes | 30.09 | 23.54 | 21.8% | 0.982× | 1.543× |
| namespaces | 27.22 | 19.22 | 29.4% | 0.964× | 2.227× |
| unicode | 0.83 | 0.83 | 0.1% | 0.993× | 0.968× |
| nesting | 47.18 | 26.34 | 44.2% | 0.980× | 5.330× |
| dtd | 45.52 | 28.24 | 38.0% | 0.999× | 3.370× |

The change trades some hash/reference-management work for a smaller tree. Standard parse times increase about 0–4% in this run. The unique-name and unique-URI stress cases retain about 23% and 14% less memory, while parse elapsed time increases about 21% and 9%, respectively. The repeated edit batch takes roughly 6–17% longer on the standard 1 MiB fixtures despite the bounded short-identifier cache. These costs matter for workloads dominated by creation/renaming or entirely unique metadata.

Serialization improves substantially on the structured fixtures, with the largest measured gain on empty elements. Text/unicode serialization is slightly slower in this run. The writer algorithm itself is unchanged; this comparison measures the combined storage/accessor changes, including their effects on generated code and locality. It does not isolate a single cause for each speed difference, and these fixtures do not establish a general performance advantage.

## Reproduce

Preserve the before build, then build the changed tree with the same compiler, flags, and optional dependency selection. The new profiler's DOM mode can be compiled against the unchanged public API at the base commit:

```sh
git worktree add --detach .cache/dom-before-src c0e1347
cp benchmarks/memory_profile.cpp .cache/dom-before-src/benchmarks/memory_profile.cpp
cmake -S .cache/dom-before-src -B .cache/dom-before-build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build .cache/dom-before-build
cmake --preset release
cmake --build --preset release
python3 tools/dom_compare.py --before .cache/dom-before-build/artaxerces-dom-bench --before-profiler .cache/dom-before-build/artaxerces-memory --before-commit c0e1347 --output reports/dom-compaction.json
python3 tools/dom_benchmark.py --sizes 1048576 --repeats 5 --output reports/dom-compaction-libraries.json
```

The [verification record](../reports/dom-compaction-verification.json) records the final unit, sanitizer, conformance, independent-parser, packaging, and fuzz checks. Regressions cover shared identifiers across rehash/rename/erase, bounded storage for long and short identifier histories, allocation-failure rollback, and parsing 8,192 empty children under a 2 MiB combined budget. The budget test checks usable behavior rather than a platform-specific object size.

## Remaining costs

The element-heavy tree remains larger than libxml2's DOM. Parent/sibling links, source coordinates, ownership bookkeeping, and child-pointer storage are still retained per node or container. Attribute objects remain 168 bytes on this configuration because the public `Attribute` type owns five strings; attribute-bearing documents now spend a larger share of their budget there. Large text nodes also retain string growth capacity. Further compaction needs measured tradeoffs against traversal, mutation, diagnostics, and public API compatibility.

This work does not resolve Linux/Windows portability results; the configured CI jobs still need execution for this revision.

## Fresh library comparison

The [fresh cross-library run](../reports/dom-compaction-libraries.json) uses approximately 1 MiB streamed inputs, DTD validation, one warmup, and five randomized/interleaved samples per adapter. All 42 rows across both validation modes pass independent Expat output comparisons. Native RSS and timing samples are separate from requested-allocation samples.

| Workload | Artaxerces retained MiB | libxml2 DOM retained MiB | Xerces DOM retained MiB |
|---|---:|---:|---:|
| text | 1.99 | 1.96 | 4.07 |
| elements | 44.00 | 30.00 | 62.77 |
| attributes | 23.54 | 26.91 | 74.92 |
| namespaces | 19.22 | 19.44 | 32.52 |
| unicode | 0.83 | 0.85 | 0.83 |
| nesting | 26.34 | 17.37 | 35.10 |
| dtd | 28.24 | 23.60 | 63.78 |

On the element fixture, median native after-parse RSS high-water marks are 53.27 MiB, 38.50 MiB, 76.17 MiB, respectively. These include process/runtime state and are distinct from retained requested bytes. Artaxerces remains larger than libxml2 on element and nesting fixtures, while its requested storage is lower on the attribute and namespace fixtures. Throughput remains workload-dependent; the full report retains each phase and its variability.
