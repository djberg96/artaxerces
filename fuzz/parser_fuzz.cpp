#include "harness.hpp"
extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size) {
    if (size>16384) return 0;
    auto bytes=std::as_bytes(std::span(data,size));
    auto seed=fuzz_harness::seed(bytes);
    for (auto mode : {artaxerces::Validation::well_formed,artaxerces::Validation::dtd})
        fuzz_harness::check(fuzz_harness::options(mode,seed),bytes,seed);
    return 0;
}
