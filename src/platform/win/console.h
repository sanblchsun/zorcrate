// zor_console.h — вывод текста в консоль Windows без потери символов.
//
// Проблема, которую решает этот файл: printf/cout выводят через текущую кодовую
// страницу, и любое имя файла вне неё превращается в "?". Имена внутри архивов
// бывают на любом языке, поэтому в консоль пишем через WriteConsoleW, а при
// перенаправлении в файл или конвейер — в UTF-8.

#pragma once

#include <string>

namespace zor {

class Console {
 public:
  // Потоки создаются один раз на процесс.
  static Console& Out();
  static Console& Err();

  void Write(const std::wstring& text);
  void Line(const std::wstring& text = std::wstring());

  // true, если вывод идёт в настоящую консоль, а не в файл или конвейер.
  // По этому признаку решается, уместны ли прогресс-бар и цвет.
  bool IsConsole() const { return is_console_; }

  // Читает строку с клавиатуры, не отображая вводимое.
  //
  // Нужно для паролей: заданный параметром командной строки пароль виден
  // в списке процессов любому пользователю системы и остаётся в журнале
  // команд оболочки.
  //
  // Возвращает false, если ввод недоступен — например, когда программа
  // запущена без консоли.
  static bool ReadPassword(const std::wstring& prompt, std::wstring* out);

 private:
  explicit Console(unsigned long std_handle);

  void* handle_ = nullptr;
  bool is_console_ = false;
};

}  // namespace zor
