#include <cstring>

#include "test.hpp"

namespace agora::test {

int run_all(int argc, char** argv) {
  const char* filter = argc > 1 ? argv[1] : nullptr;
  int ran = 0;
  int failed_cases = 0;
  for (const Case& c : registry()) {
    if (filter && std::strstr(c.name, filter) == nullptr) continue;
    ++ran;
    const int before = failures();
    try {
      c.fn();
    } catch (const AbortTest&) {
      // already reported
    } catch (const std::exception& ex) {
      report(__FILE__, __LINE__, std::string("unexpected exception: ") + ex.what());
    } catch (...) {
      report(__FILE__, __LINE__, "unexpected non-standard exception");
    }
    const bool ok = failures() == before;
    if (!ok) ++failed_cases;
    std::printf("[%s] %s\n", ok ? " OK " : "FAIL", c.name);
  }
  std::printf("\n%d test case(s) run, %d failed, %d check failure(s)\n", ran, failed_cases, failures());
  if (ran == 0) {
    std::printf("no test matched the filter\n");
    return 2;
  }
  return failed_cases == 0 ? 0 : 1;
}

}  // namespace agora::test

int main(int argc, char** argv) { return agora::test::run_all(argc, argv); }
