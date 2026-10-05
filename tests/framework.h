// framework.h — минимум для регистрации тестов и проверок.

#pragma once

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

// Печатаем std::wstring как UTF-8, иначе сообщение об ошибке нечитаемо.
std::string ToUtf8(const std::wstring& text);

template <class T>
std::string Describe(const T& value) {
  std::ostringstream os;
  os << value;
  return os.str();
}

inline std::string Describe(const std::wstring& value) {
  return "\"" + ToUtf8(value) + "\"";
}

inline std::string Describe(const std::string& value) {
  return "\"" + value + "\"";
}

}  // namespace zor_test

#define ZOR_TEST(name)                                        \
  static void name();                                         \
  static ::zor_test::Registrar zor_registrar_##name(#name, name); \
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
