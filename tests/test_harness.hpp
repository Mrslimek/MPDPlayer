#pragma once

// Minimal check framework for the unit tests: counts checks/failures and
// reports them per executable (exit code 1 on any failure, so `meson test`
// goes red). Deliberately dependency-free.

#include <cstdio>
#include <string>

namespace testharness {

  inline int& checkCount() {
    static int count = 0;
    return count;
  }

  inline int& failCount() {
    static int count = 0;
    return count;
  }

  inline int report(const char* suite) {
    std::printf("%s: %d checks, %d failures\n", suite, checkCount(), failCount());
    return failCount() == 0 ? 0 : 1;
  }

} // namespace testharness

#define CHECK(cond)                                                                                                    \
  do {                                                                                                                 \
    ++testharness::checkCount();                                                                                       \
    if (!(cond)) {                                                                                                     \
      ++testharness::failCount();                                                                                      \
      std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);                                            \
    }                                                                                                                  \
  } while (0)

#define CHECK_EQ_STR(actual, expected)                                                                                 \
  do {                                                                                                                 \
    ++testharness::checkCount();                                                                                       \
    const std::string actualValue = (actual);                                                                          \
    const std::string expectedValue = (expected);                                                                      \
    if (actualValue != expectedValue) {                                                                                \
      ++testharness::failCount();                                                                                      \
      std::fprintf(stderr, "FAIL %s:%d: %s == %s (got \"%s\", want \"%s\")\n", __FILE__, __LINE__, #actual, #expected, \
                   actualValue.c_str(), expectedValue.c_str());                                                        \
    }                                                                                                                  \
  } while (0)

#define CHECK_EQ_INT(actual, expected)                                                                                 \
  do {                                                                                                                 \
    ++testharness::checkCount();                                                                                       \
    const long long actualValue = static_cast<long long>(actual);                                                      \
    const long long expectedValue = static_cast<long long>(expected);                                                  \
    if (actualValue != expectedValue) {                                                                                \
      ++testharness::failCount();                                                                                      \
      std::fprintf(stderr, "FAIL %s:%d: %s == %s (got %lld, want %lld)\n", __FILE__, __LINE__, #actual, #expected,     \
                   actualValue, expectedValue);                                                                        \
    }                                                                                                                  \
  } while (0)
