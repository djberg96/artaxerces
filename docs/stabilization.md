# Stabilization pass

This pass covers the implemented XML 1.0 parse–edit–write API. It preserves the existing public API and records remaining release checks separately from completed local work. Versions other than 1.0, XSD, XPath, cross-document cloning/import, and Xerces/W3C DOM API compatibility remain outside this scope.

## Changes

The design/testing documentation now describes document-owned mutation, pointer/view lifetimes, namespace repair, allocation-failure rollback, DTD limitations, edited-tree round trips, and mutation fuzzing. The missing grammar-memory document has been restored from the retained historical reports, and its unavailable verification-report link has been removed.

A DOM benchmark compares owning trees for Artaxerces, libxml2, and Xerces, separating parsing, traversal, UTF-8 serialization, an edit batch, and destruction. Independent Expat checks validate emitted content. Native RSS/timings and requested-allocation samples run in separate processes, with raw samples, source/binary hashes, compiler details, and randomized adapter order retained. [Measurement methods and results](measurements.md#dom-and-serialization-baseline) explain the API differences and limits.

The edit baseline exposed repeated sibling-vector searches when detaching the last child. The common tail-removal path is now constant-time; text replacement detaches old children from the back and avoids those repeated searches. A 16,384-sibling regression verifies detached-node links, retained handles, storage reclamation, and round-trip content. Middle-child edits still require vector updates, and namespace repair has additional staging costs.

The optional measurement workers now handle SDKs which reject libxml2 allocator-hook setup. They retain native measurements and report unavailable counters as `null`, with `allocation_instrumented=false`. The deprecated hook call is isolated so it does not repeatedly warn in ordinary builds; production library code does not depend on it. Windows benchmark support defines `NOMINMAX` before including Windows headers.

`package.installed_consumer` installs the library and builds/runs a separate consumer using only the exported CMake package. It covers DOM creation/editing, namespaces, serialization, and reparsing. CI runs this alongside the regular suites, adds Linux and Windows shared-library jobs, and retains CTest, conformance, Expat, and benchmark-adapter artifacts. Fuzzer crash artifacts are retained by the sanitizer job.

## Local verification

The [verification record](../reports/stabilization-verification.json) retains source hashes, commands, counts, and artifact hashes. These checks run on macOS/ARM64:

| Configuration | Result |
|---|---|
| Apple Clang 21, Debug/static | 166 CTest cases passed |
| Apple Clang 21, Release/static | 166 CTest cases passed |
| Apple Clang 21, ASan/UBSan/static, benchmarks disabled | 164 CTest cases passed |
| Upstream LLVM Clang 23, Release/shared | 166 CTest cases passed |
| Apple Clang, Ninja Multi-Config, Release/shared | Installed-package consumer passed |
| ASan/UBSan DOM benchmark adapters with both competitors | All 42 small-corpus comparison rows passed |

The release push, single-byte pull, DOM, and DOM round-trip profiles each passed 3,896 applicable W3C configurations and 711 expected-output checks, with zero unexpected failures. The LLVM shared build also passed the single-byte round-trip profile. Unsupported encodings, specification profiles, and informational cases retain their documented classifications.

The focused round-trip suite passed 336 independent Expat comparisons and eight oracle controls. Differential testing passed 200 seeded cases/400 comparisons with zero unexplained disagreements; its one known mismatch retains the XML-production adjudication. Both fuzz targets ran five-minute sanitizer campaigns over the retained parser and external-resource corpora, including DOM edits and serialization. The verification record retains the final execution counts.

## Remaining release checks

Linux/GCC, Linux/Clang/libc++, Windows/MSVC, and the changed GitHub Actions jobs require remote execution. Docker is installed on this host, but no daemon is running, so no local Linux/container result is claimed. The local shared and multi-configuration builds exercise packaging paths without establishing Windows portability.

The DOM benchmark is a baseline for selected generated workloads. Artaxerces retains more requested memory than libxml2 on node-heavy fixtures, and performance depends on the workload and API. Compact DOM storage and representative application workloads are the next measured optimization targets. Streaming allocation plateaus do not imply bounded DOM storage.

The fuzz campaigns and suite results provide regression evidence; they do not establish exhaustive correctness, hostile-input readiness, or general Xerces feature parity. Longer scheduled fuzzing and real application integration remain useful before a production release.
