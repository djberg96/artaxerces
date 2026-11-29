# Dense entity investigation

The dense-entity slowdown is reproducible inside Xerces-C++ 3.3.0 on this macOS/ARM64 system. Removing the benchmark's UTF-8 conversion, digest computation, and content handler does not remove it. The observations support a per-reference exception-unwinding cost rather than a cost proportional to expanded text size.

The [raw measurements](../reports/entity-investigation.json) use three fresh-process samples per configuration. The benchmark binary was frozen before changing the Artaxerces core, so all 52 configurations use the same implementation. High-amplification synthetic cases explicitly raise libxml2's allowance to 10,000; application defaults are unchanged. libxml2 2.14+ is needed to apply that allowance through the reader API.

## Callback work

The reproduction contains 349,490 references, each expanding to nine ASCII characters (3,145,410 characters total). Median Xerces times with DTD validation:

| Callback work | Seconds | Text callbacks |
|---|---:|---:|
| UTF-8 conversion and digest | 7.0665 | 349,490 |
| UTF-8 conversion without digest | 7.1067 | 349,490 |
| Count UTF-16 units without conversion | 7.0477 | 349,490 |
| No content handler | 7.2388 | 0 |

Without DTD validation, the full-callback run takes 7.0986 seconds and the no-content-handler run takes 7.1124 seconds. Conversion, hashing, and validity checking do not explain the slowdown. The handler variants are diagnostics; the no-handler run makes no event-equivalence claim.

## Reference count and expanded size

Holding expanded output at 3,145,410 ASCII characters:

| General entity references | Replacement characters | Xerces seconds |
|---|---:|---:|
| 0 (literal text) | — | 0.01254 |
| 1,024 | 3,071 plus literal remainder | 0.03370 |
| 8,192 | 383 plus literal remainder | 0.18216 |
| 65,536 | 47 plus literal remainder | 1.35863 |
| 349,490 | 9 | 7.14099 |

At a fixed 8,192 references, increasing each replacement from one character to 1,024 characters raises time only from 0.16722 to 0.19988 seconds, despite a thousandfold increase in expanded output. A control with 349,490 numeric character references takes 0.01208 seconds. General entity references follow the expensive path.

## Native profile

The saved [Xerces profile](../reports/profiles/xerces-entities.txt) contains 1,353 main-thread samples. In 881 of them, the stack enters `__cxa_throw` from `ReaderMgr::popReader`; much of the work below it is macOS unwind metadata lookup. This is a sample distribution, not an exact wall-time breakdown.

The tagged [upstream implementation](https://github.com/apache/xerces-c/blob/v3.3.0/src/xercesc/internal/ReaderMgr.cpp#L1036-L1088) throws `EndOfEntityException` on reader completion when its end-of-entity flags request notification. The profile locates the expensive throw in that normal parser path. Both the source and callback controls support the same explanation.

The extreme throughput ratio in the initial report is therefore specific to this workload, library build, runtime, and operating system. It is not evidence of a general speed advantage, nor a claim about Xerces on Linux or Windows. No upstream library modification is necessary for this project.

## Standalone reproduction

`benchmarks/xerces_entity_repro.cpp` links only Xerces and the C++ runtime. It performs no transcoding or digest work and generates its input before timing. The CMake target appears when Xerces is installed:

```sh
cmake --build build-release --target xerces-entity-repro
build-release/xerces-entity-repro 349490 9 none
build-release/xerces-entity-repro 349490 9 count
```

The full controlled experiment is reproducible with:

```sh
python3 tools/entity_audit.py --repeats 3
```

Source hashes and raw samples are retained in the report. Content digests match across the normal adapters for each input; count/transcode diagnostics additionally verify the expected number of ASCII character units.
