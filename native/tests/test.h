// Copyright (C) 2026 Thermetery Technology Co Limited
// SPDX-License-Identifier: GPL-3.0-or-later
// Self-registering test cases. One executable holds every core test; its
// optional argument selects the cases whose name starts with it.
#pragma once

#include <cstdio>
#include <sstream>
#include <string>
#include <vector>

namespace test {

struct Case {
    const char* name;
    void (*run)();
};
inline std::vector<Case>& cases() {
    static std::vector<Case> all;
    return all;
}
inline int& failures() {
    static int count = 0;
    return count;
}
struct Register {
    Register(const char* name, void (*run)()) { cases().push_back({name, run}); }
};

template <typename T, typename = void>
struct Printable : std::false_type {};
template <typename T>
struct Printable<T, std::void_t<decltype(std::declval<std::ostream&>() << std::declval<const T&>())>>
    : std::true_type {};

template <typename T>
std::string text(const T& value) {
    if constexpr (Printable<T>::value) {
        std::ostringstream out;
        out << value;
        return out.str();
    } else {
        return "(value)";
    }
}
inline bool report(bool ok, const char* file, int line, const std::string& what) {
    if (!ok) {
        ++failures();
        std::printf("  %s:%d: %s\n", file, line, what.c_str());
    }
    return ok;
}
// A function, so that a temporary behind either side lives until both are compared and printed.
template <typename A, typename E>
void equal(const A& actual, const E& expected, const char* file, int line, const char* name) {
    report(actual == expected, file, line, name + (" is " + text(actual)) + ", expected " + text(expected));
}

}  // namespace test

#define TEST(name)                                              \
    static void test_##name();                                  \
    static const test::Register register_##name(#name, test_##name); \
    static void test_##name()

// Report and continue; both sides are printed when they can be.
#define CHECK(expression) test::report(static_cast<bool>(expression), __FILE__, __LINE__, #expression)
#define CHECK_EQ(actual, expected) test::equal((actual), (expected), __FILE__, __LINE__, #actual)
// Report and leave the test: what follows would be meaningless.
#define REQUIRE(expression) \
    do {                    \
        if (!CHECK(expression)) return; \
    } while (false)
