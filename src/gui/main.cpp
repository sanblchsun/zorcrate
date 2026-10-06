// main.cpp — точка входа графической программы.

#include <windows.h>
#include <shellapi.h>

#include <string>

#include "window.h"

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE, PWSTR, int show_command) {
  // Командная строка разбирается штатным средством системы, а не вручную.
  //
  // Самодельный разбор спотыкается на кавычках вокруг путей с пробелами,
  // на экранировании и на лишних пробелах, которые добавляют разные
  // способы запуска. Именно так программа и не открывала файл, переданный
  // ей из оболочки.
  std::wstring archive_path;

  int argument_count = 0;
  LPWSTR* arguments = CommandLineToArgvW(GetCommandLineW(), &argument_count);
  if (arguments != nullptr) {
    // Первый элемент — путь к самой программе.
    if (argument_count > 1) archive_path = arguments[1];
    LocalFree(arguments);
  }

  zor::gui::MainWindow window;
  if (!window.Create(instance, show_command, archive_path)) {
    MessageBoxW(nullptr, L"Не удалось создать окно программы.", L"Zor",
                MB_OK | MB_ICONERROR);
    return 1;
  }
  return window.RunMessageLoop();
}
