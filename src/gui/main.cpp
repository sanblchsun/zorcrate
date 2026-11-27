// main.cpp — точка входа графической программы.
//
//   zorcrate-gui.exe <архив>              открыть
//   zorcrate-gui.exe --extract <архив>    распаковать, спросив куда
//   zorcrate-gui.exe --extract-here <а>   распаковать рядом с архивом
//   zorcrate-gui.exe --extract-to <а>     распаковать в папку с именем архива
//   zorcrate-gui.exe --test <архив>       проверить целостность
//   zorcrate-gui.exe --add <пути...>      диалог создания архива
//   zorcrate-gui.exe --add-zip <пути...>  сразу zip с предложенным именем
//   zorcrate-gui.exe ... --list <файл>    добавить пути из файла
//
// Доводы, кроме первого, подаёт расширение оболочки: пункты меню
// Проводника запускают эту же программу.

#include <windows.h>
#include <shellapi.h>

#include <string>
#include <vector>

#include "platform/win/assoc.h"
#include "window.h"

namespace {

// Читает список путей из файла в UTF-16 и удаляет его.
//
// Так приходит выделение, не умещающееся в командную строку: её предел —
// 32767 знаков, а тысяча файлов его переполняет. Файл временный, и ждать
// от него больших объёмов не приходится.
std::vector<std::wstring> ReadListFile(const std::wstring& path) {
  std::vector<std::wstring> paths;

  HANDLE file = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ,
                            nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL,
                            nullptr);
  if (file == INVALID_HANDLE_VALUE) return paths;

  LARGE_INTEGER size = {};
  std::wstring text;
  if (GetFileSizeEx(file, &size) && size.QuadPart > 0 &&
      size.QuadPart < 64 * 1024 * 1024) {
    std::vector<wchar_t> buffer(
        static_cast<size_t>(size.QuadPart) / sizeof(wchar_t));
    DWORD read = 0;
    if (ReadFile(file, buffer.data(),
                 static_cast<DWORD>(buffer.size() * sizeof(wchar_t)), &read,
                 nullptr)) {
      text.assign(buffer.data(), read / sizeof(wchar_t));
    }
  }
  CloseHandle(file);
  DeleteFileW(path.c_str());

  size_t start = 0;
  if (!text.empty() && text[0] == 0xFEFF) start = 1;   // метка порядка байт

  while (start < text.size()) {
    size_t end = text.find(L'\n', start);
    if (end == std::wstring::npos) end = text.size();
    std::wstring line = text.substr(start, end - start);
    while (!line.empty() && (line.back() == L'\r' || line.back() == L'\n')) {
      line.pop_back();
    }
    if (!line.empty()) paths.push_back(line);
    start = end + 1;
  }
  return paths;
}

zorcrate::gui::StartupRequest ParseCommandLine() {
  using zorcrate::gui::StartupAction;
  zorcrate::gui::StartupRequest request;

  // Командная строка разбирается штатным средством системы, а не вручную.
  //
  // Самодельный разбор спотыкается на кавычках вокруг путей с пробелами,
  // на экранировании и на лишних пробелах, которые добавляют разные
  // способы запуска. Именно так программа и не открывала файл, переданный
  // ей из оболочки.
  int count = 0;
  LPWSTR* arguments = CommandLineToArgvW(GetCommandLineW(), &count);
  if (arguments == nullptr) return request;

  std::vector<std::wstring> paths;
  // Первый элемент — путь к самой программе.
  for (int i = 1; i < count; ++i) {
    const std::wstring argument = arguments[i];

    if (argument == L"--extract") {
      request.action = StartupAction::kExtractAsk;
    } else if (argument == L"--extract-here") {
      request.action = StartupAction::kExtractHere;
    } else if (argument == L"--extract-to") {
      request.action = StartupAction::kExtractTo;
    } else if (argument == L"--test") {
      request.action = StartupAction::kTest;
    } else if (argument == L"--add") {
      request.action = StartupAction::kCreate;
    } else if (argument == L"--add-zip") {
      request.action = StartupAction::kCreateZip;
    } else if (argument == L"--list" && i + 1 < count) {
      const std::vector<std::wstring> listed = ReadListFile(arguments[++i]);
      paths.insert(paths.end(), listed.begin(), listed.end());
    } else {
      paths.push_back(argument);
    }
  }
  LocalFree(arguments);

  switch (request.action) {
    case StartupAction::kCreate:
    case StartupAction::kCreateZip:
      request.sources = std::move(paths);
      break;
    default:
      if (!paths.empty()) request.archive = paths.front();
      break;
  }
  return request;
}

// Поправляет записи о связанных форматах, если они устарели.
//
// Связь хранится в реестре ссылкой на путь к этой программе и на номера
// значков внутри неё. Номера принадлежат выпуску: у .tgz, например, был
// общий значок с .gz, а стал свой. Обновление программы реестр не
// трогает, и у того, кто связал форматы раньше, остался бы значок от
// прежнего выпуска. Установщик это чинит, но только тому, от чьего
// имени шла установка, — остальным на той же машине чинить некому.
//
// Отсюда и здесь. Правятся только записи, которые уже ведут на эту
// самую копию программы, и только те из них, которые разошлись с
// нынешним выпуском: обычный запуск не пишет в реестр ничего. Связать
// что-нибудь новое это не может по устройству, см. assoc.h — в том
// числе и поэтому делается молча и без вопросов.
void RefreshOwnAssociations() {
  auto gui = zorcrate::win::GuiExecutablePath();
  if (!gui.ok()) return;
  ZORCRATE_UNUSED_OK(zorcrate::win::RefreshFormats(
      gui.value(), zorcrate::win::RefreshScope::kThisCopyOnly));
}

}  // namespace

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE, PWSTR, int show_command) {
  RefreshOwnAssociations();

  zorcrate::gui::MainWindow window;
  if (!window.Create(instance, show_command, ParseCommandLine())) {
    MessageBoxW(nullptr, L"Не удалось создать окно программы.", L"Zorcrate",
                MB_OK | MB_ICONERROR);
    return 1;
  }
  return window.RunMessageLoop();
}
