// test_main.cpp — крошечный раннер.
//
// Внешний фреймворк сюда не тянем: тесты должны собираться тем же кросс-
// компилятором и запускаться под wine без лишних зависимостей.

#include "framework.h"

#include <windows.h>

#include <cstdio>

namespace zor_test {

std::string ToUtf8(const std::wstring& text) {
  if (text.empty()) return std::string();
  const int needed =
      WideCharToMultiByte(CP_UTF8, 0, text.data(),
                          static_cast<int>(text.size()), nullptr, 0, nullptr,
                          nullptr);
  if (needed <= 0) return std::string();
  std::string out(static_cast<size_t>(needed), '\0');
  WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()),
                      out.data(), needed, nullptr, nullptr);
  return out;
}

std::vector<TestCase>& Registry() {
  static std::vector<TestCase> cases;
  return cases;
}

int g_failures = 0;

void ReportFailure(const char* file, int line, const std::string& message) {
  std::fprintf(stderr, "  ОШИБКА %s:%d\n    %s\n", file, line, message.c_str());
  ++g_failures;
}

}  // namespace zor_test

int main() {
  // Вывод теста читает человек и CI, UTF-8 здесь достаточно.
  SetConsoleOutputCP(CP_UTF8);

  int failed_cases = 0;
  for (const auto& test : zor_test::Registry()) {
    const int before = zor_test::g_failures;
    std::printf("[ ЗАПУСК  ] %s\n", test.name);
    test.body();
    if (zor_test::g_failures != before) {
      ++failed_cases;
      std::printf("[ ПРОВАЛ  ] %s\n", test.name);
    } else {
      std::printf("[  ОК     ] %s\n", test.name);
    }
  }

  std::printf("\nВсего тестов: %zu, провалено: %d, проверок не прошло: %d\n",
              zor_test::Registry().size(), failed_cases,
              zor_test::g_failures);
  return failed_cases == 0 ? 0 : 1;
}
