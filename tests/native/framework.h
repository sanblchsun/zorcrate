// framework.h — крошечный тестовый раннер.
//
// Внешний фреймворк не нужен: тесты ядра должны собираться и нативно на
// Linux, и кросс-компилятором под Windows, без лишних зависимостей.

#pragma once

#include <cstdint>
#include <sstream>
#include <string>
#include <vector>

namespace zor_test {

struct TestCase {
  const char* name;
  void (*body)();
};

std::vector<TestCase>& Registry();
void ReportFailure(const char* file, int line, const std::string& message);

extern int g_failures;

struct Registrar {
  Registrar(const char* name, void (*body)()) {
    Registry().push_back({name, body});
  }
};

template <class T>
std::string Describe(const T& value) {
  std::ostringstream os;
  os << value;
  return os.str();
}

inline std::string Describe(const std::string& value) {
  return "\"" + value + "\"";
}

inline std::string Describe(bool value) { return value ? "true" : "false"; }

}  // namespace zor_test

#define ZOR_TEST(name)                                             \
  static void name();                                              \
  static ::zor_test::Registrar zor_registrar_##name(#name, name);  \
  static void name()

#define ZOR_EXPECT_EQ(actual, expected)                                   \
  do {                                                                    \
    const auto zor_a = (actual);                                          \
    const auto zor_b = (expected);                                        \
    if (!(zor_a == zor_b)) {                                              \
      ::zor_test::ReportFailure(                                          \
          __FILE__, __LINE__,                                             \
          std::string(#actual) + " = " + ::zor_test::Describe(zor_a) +    \
              ", ожидалось " + ::zor_test::Describe(zor_b));              \
    }                                                                     \
  } while (false)

#define ZOR_EXPECT_TRUE(expr)                                             \
  do {                                                                    \
    if (!(expr)) {                                                        \
      ::zor_test::ReportFailure(__FILE__, __LINE__,                       \
                                std::string(#expr) + " ложно");           \
    }                                                                     \
  } while (false)

#define ZOR_EXPECT_FALSE(expr)                                            \
  do {                                                                    \
    if ((expr)) {                                                         \
      ::zor_test::ReportFailure(__FILE__, __LINE__,                       \
                                std::string(#expr) + " истинно");         \
    }                                                                     \
  } while (false)

// Проверка, что операция ядра завершилась успешно: при ошибке печатает
// сообщение из Status, иначе причина провала теста остаётся неизвестной.
#define ZOR_EXPECT_OK(expr)                                               \
  do {                                                                    \
    const auto zor_status = (expr);                                       \
    if (!zor_status.ok()) {                                               \
      ::zor_test::ReportFailure(                                          \
          __FILE__, __LINE__,                                             \
          std::string(#expr) + " вернуло ошибку: " + zor_status.message());\
    }                                                                     \
  } while (false)

#define ZOR_EXPECT_ERROR(expr, expected_code)                             \
  do {                                                                    \
    const auto zor_status = (expr);                                       \
    if (zor_status.ok()) {                                                \
      ::zor_test::ReportFailure(__FILE__, __LINE__,                       \
                                std::string(#expr) + " неожидано успешно");\
    } else if (zor_status.code() != (expected_code)) {                    \
      ::zor_test::ReportFailure(                                          \
          __FILE__, __LINE__,                                             \
          std::string(#expr) + " вернуло «" +                             \
              ::zor::ErrorName(zor_status.code()) + "», ожидалось «" +    \
              ::zor::ErrorName(expected_code) + "»");                     \
    }                                                                     \
  } while (false)
