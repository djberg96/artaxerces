# Grammar storage investigation

The original large-catalog fixture retained element declarations in a growing vector of large records, alongside a name index. Vector growth temporarily overlapped the old and new arrays; capacity left spare declaration records in the retained array. The element-name table now owns declaration records directly in its PMR nodes. Rehashing reallocates bucket storage without moving the records, and open-element frames refer directly to them.

These are historical local macOS/ARM64 measurements against frozen executables from `c78556d`, before the DOM and serializer additions. The reports retain source hashes, allocation histograms, raw timing samples, and matching event digests; they are not new measurements of the stabilization revision.

For a validating catalog containing 4,096 declared `n` elements plus the root:

| Requested allocation | Before | After |
|---|---:|---:|
| Peak bytes | 4,113,720 | 1,656,464 |
| Retained bytes at EOF | 2,901,256 | 1,656,360 |

The resulting peak is about 60% lower and close to retained storage. The [allocation investigation](../reports/grammar-allocation.json) includes catalog sizes from 64 to 8,192 and both validation modes. The [capacity-boundary checks](../reports/grammar-capacity-check.json) inspect counts around the former vector-growth boundaries. The [standard-workload throughput comparison](../reports/grammar-throughput.json) records five interleaved samples per version, workload, size, and validation mode so the memory change can be assessed alongside speed.

The [historical cross-library memory sweep](../reports/grammar-memory.json) recorded 1,656,464 requested bytes for Artaxerces, 1,260,483 for libxml2's reader, and 3,084,934 for Xerces SAX2 on that catalog. Its older libxml2 allocator-hook methodology has the [measurement caveats](measurements.md#what-the-numbers-mean) described for historical reports; those counts are not native RSS or DOM measurements.

The regression suite checks a 4,096-declaration catalog, exact and insufficient live-byte budgets, forward ATTLISTs, long names, content models, summary metadata, and allocation-failure cleanup. `artaxerces-memory` and `tools/grammar_audit.py` retain the allocation-profile tooling. The current [design notes](design.md#allocation-and-limits) describe the ownership model.
