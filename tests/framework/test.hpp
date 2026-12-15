#pragma once
// Minimal self-registering test harness (see docs/adr/0003-in-house-test-harness.md).
//
//   TEST_CASE("name") { CHECK(a == b); REQUIRE(ptr != nullptr); }
//
// CHECK records a failure and continues; REQUIRE aborts the current test.
// Run a subset with:  <binary> <substring>

#include <cstdio>
#include <exception>
#include <functional>
#include <sstream>
#include <string>
#include <vector>

namespace agora::test {

struct Case {
  const char* name;
  std::function<void()> fn;
};

inline std::vector<Case>& registry() {
  static std::vector<Case> cases;
  return cases;
}

struct Registrar {
  Registrar(const char* name, std::function<void()> fn) { registry().push_back({name, std::move(fn)}); }
};

struct AbortTest {};

inline int& failures() {
  static int n = 0;
  return n;
}

inline void report(const char* file, int line, const std::string& what) {
  ++failures();
  std::fprintf(stderr, "  FAIL %s:%d: %s\n", file, line, what.c_str());
}

int run_all(int argc, char** argv);

}  // namespace agora::test

#define AGORA_CAT2(a, b) a##b
#define AGORA_CAT(a, b) AGORA_CAT2(a, b)
#define TEST_CASE(name)                                                                     \
  static void AGORA_CAT(agora_test_fn_, __LINE__)();                                        \
  static const ::agora::test::Registrar AGORA_CAT(agora_test_reg_, __LINE__){               \
      name, &AGORA_CAT(agora_test_fn_, __LINE__)};                                          \
  static void AGORA_CAT(agora_test_fn_, __LINE__)()

#define CHECK(expr)                                                       \
  do {                                                                    \
    if (!(expr)) ::agora::test::report(__FILE__, __LINE__, "CHECK(" #expr ")"); \
  } while (0)

#define REQUIRE(expr)                                                       \
  do {                                                                      \
    if (!(expr)) {                                                          \
      ::agora::test::report(__FILE__, __LINE__, "REQUIRE(" #expr ")");      \
      throw ::agora::test::AbortTest{};                                     \
    }                                                                       \
  } while (0)

#define CHECK_EQ(a, b)                                                                        \
  do {                                                                                        \
    /* Copies, not references: `a` may be e.g. *optional_returning_call(), */                 \
    /* whose reference would dangle once this declaration ends (UB at -O3). */                   \
    const auto agora_a_ = (a);                                                                \
    const auto agora_b_ = (b);                                                                \
    if (!(agora_a_ == agora_b_)) {                                                            \
      std::ostringstream agora_os_;                                                           \
      agora_os_ << "CHECK_EQ(" #a ", " #b "): " << agora_a_ << " != " << agora_b_;            \
      ::agora::test::report(__FILE__, __LINE__, agora_os_.str());                             \
    }                                                                                         \
  } while (0)

#define FAIL(msg) ::agora::test::report(__FILE__, __LINE__, (msg))
