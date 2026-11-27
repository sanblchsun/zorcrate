#include "console.h"

#include <windows.h>

#include <algorithm>
#include <vector>

namespace zorcrate {
namespace {

std::string ToUtf8(const std::wstring& text) {
  if (text.empty()) return std::string();
  const int needed = WideCharToMultiByte(CP_UTF8, 0, text.data(),
                                         static_cast<int>(text.size()),
                                         nullptr, 0, nullptr, nullptr);
  if (needed <= 0) return std::string();
  std::string out(static_cast<size_t>(needed), '\0');
  WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()),
                      out.data(), needed, nullptr, nullptr);
  return out;
}

}  // namespace

Console::Console(unsigned long std_handle) {
  handle_ = GetStdHandle(std_handle);
  if (handle_ == INVALID_HANDLE_VALUE) handle_ = nullptr;

  DWORD mode = 0;
  is_console_ = handle_ != nullptr && GetConsoleMode(handle_, &mode) != 0;
}

Console& Console::Out() {
  static Console instance(STD_OUTPUT_HANDLE);
  return instance;
}

Console& Console::Err() {
  static Console instance(STD_ERROR_HANDLE);
  return instance;
}

void Console::Write(const std::wstring& text) {
  if (handle_ == nullptr || text.empty()) return;

  if (is_console_) {
    // Длинный текст может не уйти одним вызовом, дописываем остаток.
    size_t written_total = 0;
    while (written_total < text.size()) {
      DWORD written = 0;
      const DWORD chunk =
          static_cast<DWORD>(std::min<size_t>(text.size() - written_total, 8192));
      if (!WriteConsoleW(handle_, text.data() + written_total, chunk, &written,
                         nullptr) ||
          written == 0) {
        return;
      }
      written_total += written;
    }
    return;
  }

  // Перенаправленный вывод: UTF-8 — то, что ожидают конвейеры и файлы.
  const std::string utf8 = ToUtf8(text);
  size_t written_total = 0;
  while (written_total < utf8.size()) {
    DWORD written = 0;
    const DWORD chunk =
        static_cast<DWORD>(std::min<size_t>(utf8.size() - written_total, 65536));
    if (!WriteFile(handle_, utf8.data() + written_total, chunk, &written,
                   nullptr) ||
        written == 0) {
      return;
    }
    written_total += written;
  }
}

bool Console::ReadPassword(const std::wstring& prompt, std::wstring* out) {
  if (out == nullptr) return false;
  out->clear();

  HANDLE input = GetStdHandle(STD_INPUT_HANDLE);
  if (input == INVALID_HANDLE_VALUE || input == nullptr) return false;

  DWORD mode = 0;
  if (!GetConsoleMode(input, &mode)) return false;   // ввод перенаправлен

  Console::Out().Write(prompt);

  // Отключаем отображение вводимого; остальные режимы сохраняем, чтобы
  // работали забой и ввод по строке.
  const DWORD quiet_mode = mode & ~static_cast<DWORD>(ENABLE_ECHO_INPUT);
  SetConsoleMode(input, quiet_mode);

  std::wstring line;
  wchar_t buffer[256];
  for (;;) {
    DWORD read = 0;
    if (!ReadConsoleW(input, buffer, 256, &read, nullptr) || read == 0) break;
    line.append(buffer, read);
    if (line.find(L'\n') != std::wstring::npos) break;
  }

  SetConsoleMode(input, mode);
  Console::Out().Line();   // перевод строки за пользователя

  // Убираем завершающие символы конца строки.
  while (!line.empty() && (line.back() == L'\n' || line.back() == L'\r')) {
    line.pop_back();
  }
  *out = line;
  return true;
}

void Console::Line(const std::wstring& text) {
  Write(text);
  Write(L"\r\n");
}

}  // namespace zorcrate
