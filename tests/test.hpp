#pragma once

#include <exception>
#include <iostream>
#include <string_view>
#include <vector>

namespace test {
struct Case { std::string_view name; void (*run)(); };
inline std::vector<Case>& cases() {
    static std::vector<Case> registered;
    return registered;
}
struct Register {
    Register(std::string_view name, void (*run)()) { cases().push_back({name, run}); }
};
inline int failures = 0;
inline std::string_view current;
inline void check(bool success, std::string_view expression, const char* file, int line) {
    if (success) return;
    std::cerr << file << ':' << line << " [" << current << "] " << expression << '\n';
    ++failures;
}
inline int run(int argc, char** argv) {
    if (argc > 2) {
        std::cerr << "Usage: " << argv[0] << " [TEST_NAME|--list-tests]\n";
        return 2;
    }
    const std::string_view selected = argc == 2 ? argv[1] : "";
    if (selected == "--list-tests") {
        for (const auto& entry : cases()) std::cout << entry.name << '\n';
        return 0;
    }
    std::size_t count = 0;
    for (const auto& entry : cases()) {
        if (!selected.empty() && entry.name != selected) continue;
        current = entry.name;
        const auto before = failures;
        try { entry.run(); }
        catch (const std::exception& error) {
            std::cerr << '[' << current << "] Unexpected exception: " << error.what() << '\n';
            ++failures;
        }
        catch (...) {
            std::cerr << '[' << current << "] Unexpected non-standard exception\n";
            ++failures;
        }
        std::cout << (failures == before ? "PASS " : "FAIL ") << current << '\n';
        ++count;
    }
    if (!count) {
        std::cerr << "Unknown test: " << selected << '\n';
        return 2;
    }
    std::cout << "Tests: " << count << ", failures: " << failures << '\n';
    return failures ? 1 : 0;
}
} // namespace test

#define TEST_JOIN_IMPL(a, b) a##b
#define TEST_JOIN(a, b) TEST_JOIN_IMPL(a, b)
#define TEST_CASE(name) \
    static void TEST_JOIN(test_case_, __LINE__)(); \
    static const test::Register TEST_JOIN(test_registration_, __LINE__)(name, &TEST_JOIN(test_case_, __LINE__)); \
    static void TEST_JOIN(test_case_, __LINE__)()
#define CHECK(...) test::check(static_cast<bool>((__VA_ARGS__)), #__VA_ARGS__, __FILE__, __LINE__)
