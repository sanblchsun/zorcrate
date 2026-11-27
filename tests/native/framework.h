// framework.h — крошечный тестовый раннер.
//
// Внешний фреймворк не нужен: тесты ядра должны собираться и нативно на
// Linux, и кросс-компилятором под Windows, без лишних зависимостей.

#pragma once

#include <cstdint>
#include <sstream>
#include <string>
#include <vector>

namespace zorcrate_test {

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

}  // namespace zorcrate_test

#define ZORCRATE_TEST(name)                                             \
  static void name();                                              \
  static ::zorcrate_test::Registrar zorcrate_registrar_##name(#name, name);  \
  static void name()

#define ZORCRATE_EXPECT_EQ(actual, expected)                                   \
  do {                                                                    \
    const auto zorcrate_a = (actual);                                          \
    const auto zorcrate_b = (expected);                                        \
    if (!(zorcrate_a == zorcrate_b)) {                                              \
      ::zorcrate_test::ReportFailure(                                          \
          __FILE__, __LINE__,                                             \
          std::string(#actual) + " = " + ::zorcrate_test::Describe(zorcrate_a) +    \
              ", ожидалось " + ::zorcrate_test::Describe(zorcrate_b));              \
    }                                                                     \
  } while (false)

#define ZORCRATE_EXPECT_TRUE(expr)                                             \
  do {                                                                    \
    if (!(expr)) {                                                        \
      ::zorcrate_test::ReportFailure(__FILE__, __LINE__,                       \
                                std::string(#expr) + " ложно");           \
    }                                                                     \
  } while (false)

#define ZORCRATE_EXPECT_FALSE(expr)                                            \
  do {                                                                    \
    if ((expr)) {                                                         \
      ::zorcrate_test::ReportFailure(__FILE__, __LINE__,                       \
                                std::string(#expr) + " истинно");         \
    }                                                                     \
  } while (false)

// Проверка, что операция ядра завершилась успешно: при ошибке печатает
// сообщение из Status, иначе причина провала теста остаётся неизвестной.
#define ZORCRATE_EXPECT_OK(expr)                                               \
  do {                                                                    \
    const auto zorcrate_status = (expr);                                       \
    if (!zorcrate_status.ok()) {                                               \
      ::zorcrate_test::ReportFailure(                                          \
          __FILE__, __LINE__,                                             \
          std::string(#expr) + " вернуло ошибку: " + zorcrate_status.message());\
    }                                                                     \
  } while (false)

#define ZORCRATE_EXPECT_ERROR(expr, expected_code)                             \
  do {                                                                    \
    const auto zorcrate_status = (expr);                                       \
    if (zorcrate_status.ok()) {                                                \
      ::zorcrate_test::ReportFailure(__FILE__, __LINE__,                       \
                                std::string(#expr) + " неожидано успешно");\
    } else if (zorcrate_status.code() != (expected_code)) {                    \
      ::zorcrate_test::ReportFailure(                                          \
          __FILE__, __LINE__,                                             \
          std::string(#expr) + " вернуло «" +                             \
              ::zorcrate::ErrorName(zorcrate_status.code()) + "», ожидалось «" +    \
              ::zorcrate::ErrorName(expected_code) + "»");                     \
    }                                                                     \
  } while (false)
