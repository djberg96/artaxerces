#include "harness.hpp"

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size) {
    using namespace artaxerces;
    using namespace fuzz_harness;
    if (size>16384) return 0;
    const auto bytes=std::as_bytes(std::span(data,size));
    const auto value=seed(bytes);
    constexpr std::string_view instance="<!DOCTYPE r SYSTEM 'root.dtd'><r>&g;</r>";
    constexpr std::string_view grammar="<!ELEMENT r ANY><!ELEMENT a ANY><!ENTITY g SYSTEM 'general.ent'>";
    constexpr std::string_view with_parameter="<!ENTITY % part SYSTEM 'part.dtd'>%part;<!ELEMENT r ANY><!ENTITY g 'text'>";
    for (int scenario=0;scenario<3;++scenario) {
        for (auto mode : {Validation::well_formed,Validation::dtd}) {
            auto opts=options(mode,value);
            opts.source_name="memory:/document.xml";
            opts.resolver=[=](const ResourceRequest& request) -> Result<ResolvedSource> {
                std::span<const std::byte> resource;
                std::string identity="memory:/";
                identity+=request.system_id;
                if (request.system_id=="root.dtd") {
                    if (scenario==0) resource=bytes;
                    else {
                        const auto content=scenario==2 ? with_parameter : grammar;
                        resource=std::as_bytes(std::span(content.data(),content.size()));
                    }
                } else if (request.system_id=="general.ent") {
                    if (scenario==1) resource=bytes;
                    else { constexpr std::string_view text="text";resource=std::as_bytes(std::span(text.data(),text.size())); }
                } else if (request.system_id=="part.dtd") resource=bytes;
                else return std::unexpected(Error{ErrorCode::resolver,"Unknown fuzz resource",{}, {}});
                return ResolvedSource{std::make_unique<Source>(resource,value^seed(resource)),identity};
            };
            check(opts,std::as_bytes(std::span(instance.data(),instance.size())),value);
        }
    }
    return 0;
}
