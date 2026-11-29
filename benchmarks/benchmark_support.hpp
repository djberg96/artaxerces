#pragma once

#include <artaxerces/parser.hpp>
#include "allocation_tracker.hpp"
#include <algorithm>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <iterator>
#include <stdexcept>
#include <string>
#include <vector>
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <psapi.h>
#else
#include <sys/resource.h>
#endif
#ifdef HAVE_LIBXML2
#include <libxml/xmlmemory.h>
// The optional allocation measurement needs this legacy API. Some platform
// SDKs deprecate it or reject setup; callers must then report absent counters.
// Isolate that known deprecation here without hiding other compiler warnings.
#if defined(__GNUC__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wdeprecated-declarations"
#elif defined(_MSC_VER)
#pragma warning(push)
#pragma warning(disable: 4996)
#endif
inline bool setup_xml_allocations(xmlFreeFunc release, xmlMallocFunc allocate, xmlReallocFunc reallocate, xmlStrdupFunc duplicate) {
    return xmlMemSetup(release, allocate, reallocate, duplicate) == 0;
}
#if defined(__GNUC__)
#pragma GCC diagnostic pop
#elif defined(_MSC_VER)
#pragma warning(pop)
#endif
#endif
#ifdef HAVE_XERCES
#include <xercesc/util/PlatformUtils.hpp>
#include <xercesc/util/BinInputStream.hpp>
#include <xercesc/framework/MemoryManager.hpp>
#include <xercesc/sax/InputSource.hpp>
#endif

using namespace artaxerces;
using SV = std::string_view;
struct Attr { std::string name, uri, value; };
struct Digest {
    std::uint64_t hash = 14695981039346656037ull, elements = 0, text_bytes = 0;
    std::uint64_t text_callbacks = 0, text_units = 0, transcode_sentinel = 0;
    bool in_text = false;
    void bytes(SV s) { for (unsigned char c : s) { hash ^= c; hash *= 1099511628211ull; } }
    void field(SV s) { bytes(s); bytes(SV("\0", 1)); }
    void start(SV name, SV uri, std::vector<Attr> attrs) {
        in_text = false; ++elements; bytes("<"); field(name); field(uri);
        std::sort(attrs.begin(), attrs.end(), [](const auto& a, const auto& b) { return a.name < b.name; });
        for (const auto& a : attrs) { field(a.name); field(a.uri); field(a.value); } bytes(">");
    }
    void end(SV name, SV uri) { in_text = false; bytes("</"); field(name); field(uri); bytes(">"); }
    void text(SV value) { ++text_callbacks; if (value.empty()) return; if (!in_text) bytes("#"); in_text = true; bytes(value); text_bytes += value.size(); }
};
static std::uint64_t rss() {
#ifdef _WIN32
    PROCESS_MEMORY_COUNTERS counters{}; GetProcessMemoryInfo(GetCurrentProcess(), &counters, sizeof(counters)); return counters.PeakWorkingSetSize;
#else
    rusage usage{}; getrusage(RUSAGE_SELF, &usage);
#ifdef __APPLE__
    return static_cast<std::uint64_t>(usage.ru_maxrss);
#else
    return static_cast<std::uint64_t>(usage.ru_maxrss) * 1024;
#endif
#endif
}
struct Input {
    std::ifstream file; std::string memory; std::size_t offset = 0; bool resident;
    Input(const std::string& path, bool mem) : file(path, std::ios::binary), resident(mem) {
        if (!file) throw std::runtime_error("Cannot open input");
        if (resident) memory.assign(std::istreambuf_iterator<char>(file), {});
    }
    std::size_t read(std::span<char> into) {
        if (resident) { auto n = std::min(into.size(), memory.size() - offset); if (n) std::memcpy(into.data(), memory.data() + offset, n); offset += n; return n; }
        file.read(into.data(), static_cast<std::streamsize>(into.size())); if (file.bad()) throw std::runtime_error("Input read failed"); return static_cast<std::size_t>(file.gcount());
    }
};
class ArtaxSource final : public ByteSource {
    Input& input_;
public:
    explicit ArtaxSource(Input& input) : input_(input) {}
    Result<std::size_t> read(std::span<std::byte> destination) override {
        return input_.read(std::span(reinterpret_cast<char*>(destination.data()), destination.size()));
    }
};
#ifdef HAVE_XERCES
namespace xc = xercesc;
static std::string utf8(const XMLCh* s, std::size_t length = static_cast<std::size_t>(-1)) {
    std::string out;
    if (!s) return out;
    for (std::size_t i = 0; i < length && s[i]; ++i) {
        std::uint32_t c = s[i];
        if (c >= 0xd800 && c <= 0xdbff && i + 1 < length && s[i + 1]) { c = 0x10000 + ((c - 0xd800) << 10) + s[++i] - 0xdc00; }
        if (c < 0x80) out += static_cast<char>(c);
        else if (c < 0x800) { out += static_cast<char>(0xc0 | (c >> 6)); out += static_cast<char>(0x80 | (c & 63)); }
        else if (c < 0x10000) { out += static_cast<char>(0xe0 | (c >> 12)); out += static_cast<char>(0x80 | ((c >> 6) & 63)); out += static_cast<char>(0x80 | (c & 63)); }
        else { out += static_cast<char>(0xf0 | (c >> 18)); out += static_cast<char>(0x80 | ((c >> 12) & 63)); out += static_cast<char>(0x80 | ((c >> 6) & 63)); out += static_cast<char>(0x80 | (c & 63)); }
    }
    return out;
}
class XercesMemory final : public xc::MemoryManager {
public:
    AllocationTracker tracker;
    xc::MemoryManager* getExceptionMemoryManager() override { return xc::XMLPlatformUtils::fgMemoryManager; }
    void* allocate(XMLSize_t n) override { return tracker.allocate(n); }
    void deallocate(void* p) override { tracker.release(p); }
};
class XercesStream final : public xc::BinInputStream {
    Input& input_; XMLFilePos pos_ = 0;
public:
    explicit XercesStream(Input& i) : input_(i) {}
    XMLFilePos curPos() const override { return pos_; }
    XMLSize_t readBytes(XMLByte* const out, const XMLSize_t n) override { auto count = input_.read(std::span(reinterpret_cast<char*>(out), std::min<std::size_t>(n, 8192))); pos_ += count; return count; }
    const XMLCh* getContentType() const override { return nullptr; }
};
class XercesInput final : public xc::InputSource {
    Input& input_;
public:
    explicit XercesInput(Input& i) : input_(i) {}
    xc::BinInputStream* makeStream() const override { return new XercesStream(input_); }
};
#endif
