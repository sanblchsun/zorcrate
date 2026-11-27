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

#include "zorcrate/archive/reader.h"

namespace zorcrate::gui {

// Что программа должна сделать сразу после запуска. Обычный запуск —
// kOpen; остальное приходит из контекстного меню Проводника, и окно
// тогда не показывается вовсе: видно только ход работы.
enum class StartupAction {
  kOpen,
  kExtractAsk,    // спросить, куда
  kExtractHere,   // рядом с архивом
  kExtractTo,     // в папку с именем архива
  kTest,
  kCreate,        // диалог создания архива
  kCreateZip,     // сразу zip с предложенным именем
};

struct StartupRequest {
  StartupAction action = StartupAction::kOpen;
  std::wstring archive;                // для действий над архивом
  std::vector<std::wstring> sources;   // для создания
};

class MainWindow {
 public:
  MainWindow();
  ~MainWindow();

  MainWindow(const MainWindow&) = delete;
  MainWindow& operator=(const MainWindow&) = delete;

  // Создаёт окно и выполняет действие, заданное при запуске.
  bool Create(HINSTANCE instance, int show_command,
              const StartupRequest& request);

  // Цикл обработки сообщений. Возвращает код выхода программы.
  int RunMessageLoop();

 private:
  class Impl;
  std::unique_ptr<Impl> impl_;
};

}  // namespace zorcrate::gui
