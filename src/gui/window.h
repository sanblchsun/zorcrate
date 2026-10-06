// window.h — главное окно архиватора.
//
// Список файлов построен на штатном элементе ListView в режиме с
// обратными вызовами: сам он хранит только номера строк, а содержимое
// запрашивает у программы по мере отрисовки. Иначе архив из сотен тысяч
// файлов занимал бы десятки мегабайт на одни только строки списка и
// открывался бы секундами.

#pragma once

#include <windows.h>

#include <memory>
#include <string>
#include <vector>

#include "zor/archive/reader.h"

namespace zor::gui {

class MainWindow {
 public:
  MainWindow();
  ~MainWindow();

  MainWindow(const MainWindow&) = delete;
  MainWindow& operator=(const MainWindow&) = delete;

  // Создаёт окно. archive_path — архив, открываемый сразу при запуске.
  bool Create(HINSTANCE instance, int show_command,
              const std::wstring& archive_path);

  // Цикл обработки сообщений. Возвращает код выхода программы.
  int RunMessageLoop();

 private:
  class Impl;
  std::unique_ptr<Impl> impl_;
};

}  // namespace zor::gui
