#include "framework.h"

#include <cstdio>

namespace zorcrate_test {

std::vector<TestCase>& Registry() {
  static std::vector<TestCase> cases;
  return cases;
}

int g_failures = 0;

void ReportFailure(const char* file, int line, const std::string& message) {
  std::fprintf(stderr, "    %s:%d\n      %s\n", file, line, message.c_str());
  ++g_failures;
}

}  // namespace zorcrate_test

int main() {
  int failed_cases = 0;

  for (const auto& test : zorcrate_test::Registry()) {
    const int before = zorcrate_test::g_failures;
    test.body();
    if (zorcrate_test::g_failures != before) {
      ++failed_cases;
      std::printf("  ПРОВАЛ  %s\n", test.name);
    } else {
      std::printf("  ок      %s\n", test.name);
    }
  }

  std::printf("\nТестов: %zu, провалено: %d, проверок не прошло: %d\n",
              zorcrate_test::Registry().size(), failed_cases, zorcrate_test::g_failures);
  return failed_cases == 0 ? 0 : 1;
}
