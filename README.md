# Artaxerces

Artaxerces is a C++23 streaming XML parser written from scratch. It provides XML 1.0 parsing, Namespaces 1.0, DTD validation, and push and pull interfaces. The library has no production dependencies beyond the C++ standard library.

The motivation is to explore a modern successor to Apache Xerces: maintainable code, explicit resource ownership, controlled external resource access, and measured correctness, speed, and memory use. The [Xerces project](https://xerces.apache.org/xerces-c/) describes a shortage of active maintainers. Library age alone does not establish performance or security; this project measures its behavior against Xerces and libxml2.

The initial release focuses on streaming parsing and DTD validation. DOM, serialization, XML 1.1, XSD, and Xerces API compatibility are future work.

Memory efficiency takes priority over marginal throughput gains. Optimizations are assessed against peak allocation, retained storage, and whole-process memory as well as speed. The [grammar-memory investigation](docs/grammar-memory.md) records one such tradeoff.

## Build and test

A compiler and standard library supporting C++23 `std::expected`, CMake 3.25+, and optionally Ninja are required.

```sh
cmake --preset debug
cmake --build --preset debug
ctest --preset debug
```

Without Ninja, use `cmake -S . -B build` and your platform's default generator. For a release build, use the `release` preset. Optional competitor development packages enable the benchmark adapters; they are never linked into the parser library. On Homebrew, pass `-DCMAKE_PREFIX_PATH="/opt/homebrew/opt/libxml2;/opt/homebrew/opt/xerces-c"` when configuring to select those installations.

## Push interface

```cpp
#include <artaxerces/parser.hpp>
#include <iostream>
#include <utility>

int main() {
    using namespace artaxerces;
    Options options{Validation::dtd};
    PushParser parser(std::move(options), [](const Event& event) {
        if (event.kind == EventKind::text) std::cout << event.text;
        return true; // false cancels parsing
    });
    auto result = parser.feed(
        "<!DOCTYPE greeting [<!ELEMENT greeting (#PCDATA)>]>"
        "<greeting>Hello, world!</greeting>", true);
    if (!result) {
        std::cerr << result.error().message << '\n';
        return 1;
    }
}
```

Feed arbitrary byte chunks and mark the last feed `final=true`. UTF-8, UTF-16, references, and markup can span feeds. Select `Validation::well_formed` when DTD validity checking is unnecessary. Namespace processing defaults to enabled.

`PullReader` accepts an application-defined `ByteSource`; `next()` returns a borrowed event, an error, or `nullptr` at EOF. Both interfaces use the same resumable parser core. See [the API and implementation notes](docs/design.md).

## Correctness and measurements

```sh
# Download the pinned, checksummed W3C suite and run recognition/output checks.
python3 tools/conformance.py --fetch
python3 tools/conformance.py --pull --chunk 1 --output build/conformance-pull.json

# AddressSanitizer and UndefinedBehaviorSanitizer.
cmake --preset asan
cmake --build --preset asan
ctest --preset asan

# Release comparisons; Python 3.12+ is used by the suite download tooling.
cmake --preset release
cmake --build --preset release
python3 tools/differential.py
python3 tools/benchmark.py --sizes 1024,1048576 --repeats 3
python3 tools/memory.py
```

The W3C runner checks XML 1.0 Fifth Edition and Namespaces 1.0 Third Edition, distinguishes optional encodings and specification editions, and compares expected historical canonical output. No unexpected failures are permitted. Details and reproducible commands are in [testing](docs/testing.md); recorded results and measurement limits are in [measurements](docs/measurements.md). The [dense-entity investigation](docs/entity-investigation.md) explains the Xerces outlier and provides a standalone reproducer.

External DTDs and entities require an explicit application resolver. The library performs no implicit file or network access. Configurable nesting, entity-expansion, content-model, and allocation limits produce structured errors. These checks and the test results are evidence about this implementation; a new parser still needs continued review and fuzzing before being trusted with hostile production input.

## Install

```sh
cmake --install build-release --prefix /your/install/prefix
```

Consumers use `find_package(artaxerces CONFIG REQUIRED)` and link `artaxerces::artaxerces`. Public declarations are in [parser.hpp](include/artaxerces/parser.hpp).

Normative references: [XML 1.0 Fifth Edition](https://www.w3.org/TR/xml/) and [Namespaces in XML 1.0 Third Edition](https://www.w3.org/TR/xml-names/).
