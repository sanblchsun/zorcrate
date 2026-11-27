// setup_main.cpp — установщик Zorcrate.
//
//   zorcrate-setup.exe                      окно установки
//   zorcrate-setup.exe /silent              поставить без вопросов
//     /dir=<каталог>   куда ставить
//     /all | /user     для всех пользователей или только для себя
//     /no-assoc        не связывать расширения
//     /no-menu         без команд в меню Проводника
//     /no-startmenu    без ярлыка
//   zorcrate-setup.exe /?                   справка по ключам
//   zorcrate-setup.exe /machine-stage …     внутреннее: часть с правами
//
// Запущенная из cmd, молчаливая установка рассказывает о себе в ту же
// консоль и заканчивается кодом выхода, см. kExit* ниже. Своей консоли
// оконная программа не получает, но консоль запустившего наследует —
// этого и достаточно, см. console.h.
//
// Почему установка разделена на две части. Запись для всех пользователей
// требует прав администратора, а права получает отдельный процесс — и
// ветвь реестра «текущий пользователь» у него уже другая, администратора.
// Поэтому файлы, ярлык для всех и команды меню ставит процесс с правами,
// а связь расширений — тот, который запустил человек. Иначе значки
// появились бы у администратора, а не у того, кто ставил.

#include <windows.h>
#include <shellapi.h>
#include <shlobj.h>

#include <string>
#include <vector>

#include "dialog_builder.h"
#include "theme.h"
#include "platform/win/assoc.h"
#include "platform/win/console.h"
#include "platform/win/fs.h"
#include "platform/win/install.h"
#include "setup/payload.h"
#include "shell/registration.h"
#include "zorcrate_version.h"

namespace {

using zorcrate::win::InstallOptions;
using zorcrate::win::InstallScope;

enum : int {
  IDC_SCOPE_ALL = 101,
  IDC_SCOPE_USER = 102,
  IDC_DIRECTORY = 103,
  IDC_BROWSE = 104,
  IDC_ASSOCIATE = 105,
  IDC_SHELL_MENU = 106,
  IDC_START_MENU = 107,
  IDC_STATUS = 108,
  IDC_MENU_NOTE = 109,
};

// Коды выхода. Нужны молчаливой установке: окна у неё нет, и сказать о
// себе она может только этим числом.
enum : int {
  kExitOk = 0,
  kExitFailed = 1,
  kExitBadArguments = 2,
  kExitCancelled = 3,
};

struct Arguments {
  InstallOptions options;
  bool silent = false;
  bool machine_stage = false;   // часть с правами администратора
  bool help = false;            // /? — рассказать о ключах и уйти
  bool bad = false;
  std::wstring complaint;
};

bool StartsWith(const std::wstring& text, const wchar_t* prefix) {
  const size_t length = wcslen(prefix);
  return text.size() >= length && text.compare(0, length, prefix) == 0;
}

Arguments ParseArguments() {
  Arguments result;
  // Каталог по умолчанию ставится после разбора: он зависит от того, для
  // кого ставят, а порядок доводов произволен.
  bool directory_given = false;

  int count = 0;
  LPWSTR* words = CommandLineToArgvW(GetCommandLineW(), &count);
  if (words == nullptr) return result;

  for (int i = 1; i < count; ++i) {
    const std::wstring word = words[i];
    if (word == L"/?" || word == L"/help" || word == L"--help" ||
        word == L"/h") {
      result.help = true;
    } else if (word == L"/silent" || word == L"/S" || word == L"/s") {
      result.silent = true;
    } else if (word == L"/machine-stage") {
      result.machine_stage = true;
      result.silent = true;
      // Связь расширений этой частью не делается никогда: см. заголовок.
      result.options.associate = false;
    } else if (word == L"/all") {
      result.options.scope = InstallScope::kAllUsers;
    } else if (word == L"/user") {
      result.options.scope = InstallScope::kCurrentUser;
    } else if (word == L"/assoc") {
      result.options.associate = true;
    } else if (word == L"/no-assoc") {
      result.options.associate = false;
    } else if (word == L"/menu") {
      result.options.shell_menu = true;
    } else if (word == L"/no-menu") {
      result.options.shell_menu = false;
    } else if (word == L"/startmenu") {
      result.options.start_menu = true;
    } else if (word == L"/no-startmenu") {
      result.options.start_menu = false;
    } else if (StartsWith(word, L"/dir=")) {
      result.options.directory = word.substr(5);
      directory_given = true;
    } else {
      result.bad = true;
      result.complaint = L"непонятный довод: " + word;
    }
  }
  LocalFree(words);

  if (!directory_given || result.options.directory.empty()) {
    result.options.directory =
        zorcrate::win::DefaultDirectory(result.options.scope);
  }
  return result;
}

// Доводы для части с правами администратора.
std::wstring StageArguments(const InstallOptions& options) {
  std::wstring arguments = L"/machine-stage /all";
  arguments += L" /dir=\"" + options.directory + L"\"";
  arguments += options.shell_menu ? L" /menu" : L" /no-menu";
  arguments += options.start_menu ? L" /startmenu" : L" /no-startmenu";
  return arguments;
}

// Строка в журнал установки; сам журнал — ниже, у молчаливой установки.
void WriteLog(const std::wstring& message);

// Часть, которой нужны права на машинной установке: файлы, запись о
// программе, ярлык, команды меню.
zorcrate::Status InstallFiles(const InstallOptions& options) {
  if (!zorcrate::win::CreateDirectories(options.directory)) {
    return zorcrate::Fail(zorcrate::Error::kIoWrite,
                     "не создан каталог " +
                         zorcrate::win::WideToUtf8(options.directory));
  }

  // Установка поверх прежней: файл, загруженный в чужой процесс,
  // система перезаписать не даёт, а zorcrate-shell.dll Проводник держит
  // внутри себя. Такие файлы убираются с дороги до распаковки — иначе
  // новый выпуск встаёт рядом с библиотекой от прежнего.
  std::vector<zorcrate::win::BusyFile> moved;
  const zorcrate::Status busy =
      zorcrate::win::MoveBusyFilesAside(options.directory, &moved);
  for (const zorcrate::win::BusyFile& file : moved) {
    std::wstring line = L"занятый файл убран с дороги: " + file.path;
    if (file.gone) {
      line += L" — и удалён";
    } else {
      line += L" → " + file.moved_to;
      if (file.at_reboot) line += L" (удалится при перезагрузке)";
    }
    WriteLog(line);
  }
  ZORCRATE_RETURN_IF_ERROR(busy);

  auto files = zorcrate::setup::ExtractPayload(options.directory, nullptr, nullptr);
  if (!files.ok()) return files.status();

  ZORCRATE_RETURN_IF_ERROR(
      zorcrate::win::WriteInstalledList(options.directory, files.value()));
  ZORCRATE_RETURN_IF_ERROR(zorcrate::win::RegisterInstallation(options, zorcrate::kZorcrateVersionWide));

  if (options.start_menu) {
    ZORCRATE_RETURN_IF_ERROR(zorcrate::win::CreateStartMenuShortcut(options));
  }
  if (options.shell_menu) {
    ZORCRATE_RETURN_IF_ERROR(zorcrate::shell::RegisterMenu(
        zorcrate::win::JoinPath(options.directory, L"zorcrate-shell.dll")));
  }
  return zorcrate::Status::Ok();
}

// Увидит ли Проводник наши команды меню, если их записать.
//
// 32-разрядная сборка на 64-разрядной Windows — не увидит. Её записи
// система уводит в раздел WOW6432Node, а Проводник там не смотрит: он
// 64-разрядный и 32-разрядную библиотеку внутрь себя всё равно не
// загрузит. Поставить такие команды значило бы записать в реестр то,
// что никогда не сработает, и сказать «готово».
bool MenuSupported() {
  BOOL wow64 = FALSE;
  if (!IsWow64Process(GetCurrentProcess(), &wow64)) return true;
  return wow64 == FALSE;
}

zorcrate::Status Validate(const InstallOptions& options) {
  if (!zorcrate::setup::HasPayload()) {
    return zorcrate::Fail(zorcrate::Error::kInternal,
                     "этот установщик собран без поставляемых файлов");
  }
  if (!zorcrate::win::IsAbsolutePath(options.directory)) {
    return zorcrate::Fail(zorcrate::Error::kInvalidArgument,
                     "каталог установки должен быть полным путём");
  }
  if (options.scope == InstallScope::kCurrentUser && options.shell_menu) {
    // Не прихоть: запись о расширении оболочки читается только из ветви
    // всей машины, а библиотека при установке для себя лежит в каталоге,
    // куда может писать этот пользователь. Тогда Проводник любого другого
    // пользователя загружал бы внутрь себя файл, подменить который может
    // первый. Такую установку мы не делаем.
    return zorcrate::Fail(zorcrate::Error::kInvalidArgument,
                     "команды меню Проводника ставятся только при установке "
                     "для всех пользователей");
  }
  if (options.shell_menu && !MenuSupported()) {
    return zorcrate::Fail(zorcrate::Error::kUnsupported,
                     "это 32-разрядная сборка, а система 64-разрядная: "
                     "команды меню Проводник не увидит, поставьте сборку "
                     "x86_64");
  }
  return zorcrate::Status::Ok();
}

// Весь порядок установки целиком.
zorcrate::Status Perform(const Arguments& arguments, HWND parent) {
  const InstallOptions& options = arguments.options;
  ZORCRATE_RETURN_IF_ERROR(Validate(options));

  if (arguments.machine_stage) {
    // Нас уже запустили с правами; делаем ровно свою часть.
    return InstallFiles(options);
  }

  if (options.scope == InstallScope::kAllUsers && !zorcrate::win::Elevated()) {
    auto code = zorcrate::win::RunElevated(zorcrate::win::ExecutablePath(),
                                      StageArguments(options), parent);
    if (!code.ok()) return code.status();
    if (code.value() != kExitOk) {
      return zorcrate::Fail(zorcrate::Error::kInternal,
                       "часть установки с правами администратора не удалась "
                       "(код " + std::to_string(code.value()) + ")");
    }
  } else {
    ZORCRATE_RETURN_IF_ERROR(InstallFiles(options));
  }

  const std::wstring gui = zorcrate::win::JoinPath(options.directory, L"zorcrate-gui.exe");
  if (options.associate) {
    std::vector<const zorcrate::win::FormatAssociation*> formats;
    for (const zorcrate::win::FormatAssociation& format :
         zorcrate::win::KnownFormats()) {
      formats.push_back(&format);
    }
    ZORCRATE_RETURN_IF_ERROR(zorcrate::win::RegisterFormats(formats, gui));
    return zorcrate::Status::Ok();
  }

  // Отметка снята — значит, новых связей не просили. Но те, что уже
  // есть, принадлежат прежней копии программы: в реестре записан её
  // путь и номера значков, какими они были в том выпуске. Обновление
  // реестр не трогает, и после него у человека остаётся связь, которая
  // ведёт на старые сведения, — а при переустановке в другой каталог
  // просто перестаёт работать.
  //
  // Поэтому записи уже связанных форматов переписываются всегда.
  // Ничего нового при этом не связывается, см. assoc.h.
  std::vector<std::wstring> refreshed;
  const zorcrate::Status status = zorcrate::win::RefreshFormats(
      gui, zorcrate::win::RefreshScope::kRepoint, &refreshed);
  if (!status.ok()) return status;
  if (!refreshed.empty()) {
    std::wstring listed;
    for (const std::wstring& extension : refreshed) {
      if (!listed.empty()) listed += L' ';
      listed += extension;
    }
    WriteLog(L"обновлены записи связанных расширений: " + listed);
  }
  return zorcrate::Status::Ok();
}

// Молчаливая установка говорит о себе кодом выхода, но причину отказа
// где-то назвать надо: окна у неё нет, а консоли у графической программы
// не бывает.
void WriteLog(const std::wstring& message) {
  // То же сообщение — в консоль запустившего, если она есть. Своей
  // консоли у оконной программы нет, и когда её запустили из
  // Проводника, здесь не происходит ничего.
  zorcrate::Console::Out().Line(message);

  std::wstring temp(MAX_PATH + 1, L'\0');
  const DWORD written =
      GetTempPathW(static_cast<DWORD>(temp.size()), temp.data());
  if (written == 0 || written > temp.size()) return;
  temp.resize(written);

  const std::wstring path = zorcrate::win::JoinPath(temp, L"zorcrate-setup.log");
  HANDLE file = CreateFileW(path.c_str(), FILE_APPEND_DATA, FILE_SHARE_READ,
                            nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL,
                            nullptr);
  if (file == INVALID_HANDLE_VALUE) return;
  const std::string text = zorcrate::win::WideToUtf8(message) + "\r\n";
  DWORD ignored = 0;
  ZORCRATE_UNUSED_OK(WriteFile(file, text.data(),
                          static_cast<DWORD>(text.size()), &ignored, nullptr));
  CloseHandle(file);
}

// --------------------------------------------------------------------------
// Окно установки
// --------------------------------------------------------------------------

Arguments* g_arguments = nullptr;

void SetStatus(HWND dialog, const std::wstring& text) {
  SetDlgItemTextW(dialog, IDC_STATUS, text.c_str());
  // Полосы хода здесь нет, поэтому строка состояния — единственный знак
  // жизни; без немедленной перерисовки она появилась бы после работы.
  HWND status = GetDlgItem(dialog, IDC_STATUS);
  if (status != nullptr) {
    UpdateWindow(status);
  }
}

InstallScope ChosenScope(HWND dialog) {
  return IsDlgButtonChecked(dialog, IDC_SCOPE_USER) == BST_CHECKED
             ? InstallScope::kCurrentUser
             : InstallScope::kAllUsers;
}

void UpdateMenuAvailability(HWND dialog) {
  const bool all_users = ChosenScope(dialog) == InstallScope::kAllUsers;
  const bool available = all_users && MenuSupported();
  EnableWindow(GetDlgItem(dialog, IDC_SHELL_MENU), available ? TRUE : FALSE);
  if (!available) CheckDlgButton(dialog, IDC_SHELL_MENU, BST_UNCHECKED);

  const wchar_t* note =
      L"Пункт «Zorcrate»: открыть, извлечь, добавить в архив.";
  if (!MenuSupported()) {
    note = L"Недоступно: это 32-разрядная сборка, а система 64-разрядная — "
           L"Проводник такие команды не видит.";
  } else if (!all_users) {
    note = L"Недоступно при установке только для себя: эту запись читает "
           L"Проводник всех пользователей.";
  }
  SetDlgItemTextW(dialog, IDC_MENU_NOTE, note);
}

// Меняет каталог вслед за выбором «для кого», но только если человек не
// вписал туда своё.
void UpdateDirectory(HWND dialog, InstallScope previous) {
  wchar_t current[MAX_PATH + 1] = {};
  GetDlgItemTextW(dialog, IDC_DIRECTORY, current, MAX_PATH);
  if (zorcrate::win::DefaultDirectory(previous) == current) {
    SetDlgItemTextW(dialog, IDC_DIRECTORY,
                    zorcrate::win::DefaultDirectory(ChosenScope(dialog)).c_str());
  }
}

void BrowseForDirectory(HWND dialog) {
  wchar_t chosen[MAX_PATH + 1] = {};
  BROWSEINFOW info = {};
  info.hwndOwner = dialog;
  info.pszDisplayName = chosen;
  info.lpszTitle = L"Куда поставить Zorcrate";
  info.ulFlags = BIF_RETURNONLYFSDIRS | BIF_USENEWUI;

  LPITEMIDLIST picked = SHBrowseForFolderW(&info);
  if (picked == nullptr) return;

  wchar_t path[MAX_PATH + 1] = {};
  if (SHGetPathFromIDListW(picked, path)) {
    // К выбранной папке дописывается «Zorcrate»: человек указывает, где быть
    // программе, а не какой каталог ею занять. Иначе выбор «Program
    // Files» рассыпал бы по нему наши файлы.
    std::wstring directory = path;
    if (zorcrate::win::FileName(directory) != L"Zorcrate") {
      directory = zorcrate::win::JoinPath(directory, L"Zorcrate");
    }
    SetDlgItemTextW(dialog, IDC_DIRECTORY, directory.c_str());
  }
  CoTaskMemFree(picked);
}

void CollectFromDialog(HWND dialog, Arguments* arguments) {
  InstallOptions& options = arguments->options;
  options.scope = ChosenScope(dialog);

  wchar_t directory[MAX_PATH + 1] = {};
  GetDlgItemTextW(dialog, IDC_DIRECTORY, directory, MAX_PATH);
  options.directory = directory;

  options.associate = IsDlgButtonChecked(dialog, IDC_ASSOCIATE) == BST_CHECKED;
  options.shell_menu =
      IsDlgButtonChecked(dialog, IDC_SHELL_MENU) == BST_CHECKED;
  options.start_menu =
      IsDlgButtonChecked(dialog, IDC_START_MENU) == BST_CHECKED;
}

void Install(HWND dialog) {
  CollectFromDialog(dialog, g_arguments);

  EnableWindow(GetDlgItem(dialog, IDOK), FALSE);
  SetStatus(dialog, L"Установка…");

  const zorcrate::Status status = Perform(*g_arguments, dialog);
  if (!status.ok()) {
    EnableWindow(GetDlgItem(dialog, IDOK), TRUE);
    SetStatus(dialog, L"Не установлено.");
    const std::wstring message = zorcrate::win::Utf8ToWide(status.message());
    MessageBoxW(dialog, message.c_str(), L"Установка Zorcrate",
                MB_OK | (status.code() == zorcrate::Error::kCancelled
                             ? MB_ICONINFORMATION
                             : MB_ICONWARNING));
    return;
  }

  SetStatus(dialog, L"Готово: Zorcrate в " + g_arguments->options.directory);
  SetDlgItemTextW(dialog, IDCANCEL, L"Закрыть");
  // Кнопка установки больше не нужна: повторное нажатие поставило бы всё
  // заново, а это не то, чего ждут от окна с надписью «Готово».
  EnableWindow(GetDlgItem(dialog, IDOK), FALSE);
  EnableWindow(GetDlgItem(dialog, IDC_BROWSE), FALSE);
}

INT_PTR CALLBACK DialogProcedure(HWND dialog, UINT message, WPARAM wparam,
                                 LPARAM lparam) {
  (void)lparam;
  // Установщик следует тому же оформлению, что и сама программа: он её
  // первое окно, и светлое окно перед тёмной программой выглядело бы
  // чужим.
  INT_PTR colored = 0;
  if (zorcrate::gui::HandleDialogMessage(dialog, message, wparam, lparam,
                                    &colored)) {
    return colored;
  }

  switch (message) {
    case WM_INITDIALOG: {
      zorcrate::gui::ApplyDialogTheme(dialog);
      const InstallOptions& options = g_arguments->options;
      CheckDlgButton(dialog,
                     options.scope == InstallScope::kAllUsers ? IDC_SCOPE_ALL
                                                              : IDC_SCOPE_USER,
                     BST_CHECKED);
      SetDlgItemTextW(dialog, IDC_DIRECTORY, options.directory.c_str());
      CheckDlgButton(dialog, IDC_ASSOCIATE,
                     options.associate ? BST_CHECKED : BST_UNCHECKED);
      CheckDlgButton(dialog, IDC_SHELL_MENU,
                     options.shell_menu ? BST_CHECKED : BST_UNCHECKED);
      CheckDlgButton(dialog, IDC_START_MENU,
                     options.start_menu ? BST_CHECKED : BST_UNCHECKED);
      UpdateMenuAvailability(dialog);

      zorcrate::win::Installation found;
      if (zorcrate::win::FindInstallation(&found)) {
        SetStatus(dialog, L"Уже стоит " + found.version + L" в " +
                              found.directory + L"; будет обновлён.");
        SetDlgItemTextW(dialog, IDOK, L"Обновить");
        SetDlgItemTextW(dialog, IDC_DIRECTORY, found.directory.c_str());
        CheckDlgButton(dialog, IDC_SCOPE_ALL,
                       found.scope == InstallScope::kAllUsers ? BST_CHECKED
                                                              : BST_UNCHECKED);
        CheckDlgButton(dialog, IDC_SCOPE_USER,
                       found.scope == InstallScope::kAllUsers ? BST_UNCHECKED
                                                              : BST_CHECKED);
        UpdateMenuAvailability(dialog);
      }
      return TRUE;
    }

    case WM_COMMAND:
      switch (LOWORD(wparam)) {
        case IDC_SCOPE_ALL:
          UpdateDirectory(dialog, InstallScope::kCurrentUser);
          UpdateMenuAvailability(dialog);
          return TRUE;
        case IDC_SCOPE_USER:
          UpdateDirectory(dialog, InstallScope::kAllUsers);
          UpdateMenuAvailability(dialog);
          return TRUE;
        case IDC_BROWSE:
          BrowseForDirectory(dialog);
          return TRUE;
        case IDOK:
          Install(dialog);
          return TRUE;
        case IDCANCEL:
          EndDialog(dialog, 0);
          return TRUE;
        default:
          break;
      }
      break;

    case WM_CLOSE:
      EndDialog(dialog, 0);
      return TRUE;

    default:
      break;
  }
  return FALSE;
}

int ShowWindowFlow(HINSTANCE instance, Arguments* arguments) {
  zorcrate::gui::DialogBuilder builder(
      std::wstring(L"Установка Zorcrate ") + zorcrate::kZorcrateVersionWide, 284, 192);

  builder.AddStatic(L"Простой бесплатный архиватор. Ничего постороннего не "
                    L"ставит и в сеть не выходит.",
                    -1, 12, 8, 260, 18);

  builder.AddGroupBox(L"Для кого", 12, 30, 260, 50);
  builder.AddRadioButton(L"Для всех пользователей (нужны права "
                         L"администратора)",
                         IDC_SCOPE_ALL, 20, 42, 244, 10, true);
  builder.AddRadioButton(L"Только для меня", IDC_SCOPE_USER, 20, 56, 244, 10,
                         false);
  builder.AddStatic(L"Установка для себя прав не требует.", -1, 32, 68, 232, 9);

  builder.AddStatic(L"Каталог:", -1, 12, 90, 32, 9);
  builder.AddEdit(IDC_DIRECTORY, 46, 88, 162, 12);
  builder.AddButton(L"Обзор…", IDC_BROWSE, 214, 88, 58, 12);

  builder.AddCheckBox(L"Связать архивы с Zorcrate: значки и открытие щелчком",
                      IDC_ASSOCIATE, 12, 108, 260, 10);
  builder.AddCheckBox(L"Команды Zorcrate в контекстном меню Проводника",
                      IDC_SHELL_MENU, 12, 122, 260, 10);
  builder.AddStatic(L"", IDC_MENU_NOTE, 22, 134, 250, 18);
  builder.AddCheckBox(L"Ярлык в меню «Пуск»", IDC_START_MENU, 12, 152, 260,
                      10);

  builder.AddStatic(L"", IDC_STATUS, 12, 168, 260, 9);
  builder.AddButton(L"Установить", IDOK, 150, 176, 58, 14, true);
  builder.AddButton(L"Отмена", IDCANCEL, 214, 176, 58, 14);

  g_arguments = arguments;
  builder.Show(nullptr, instance, DialogProcedure, 0);
  return kExitOk;
}

}  // namespace

// Справка по ключам. Та же и в окне, если консоли нет: человек,
// запустивший «zorcrate-setup.exe /?» двойным щелчком, тоже заслуживает
// ответа.
void ShowUsage() {
  const std::wstring text =
      L"Установка Zorcrate " + std::wstring(zorcrate::kZorcrateVersionWide) +
      L"\n"
      L"\n"
      L"  zorcrate-setup.exe                   окно установки\n"
      L"  zorcrate-setup.exe /silent [ключи]   без вопросов, для сценариев\n"
      L"\n"
      L"Ключи:\n"
      L"  /all             для всех пользователей, в Program Files;\n"
      L"                   нужны права администратора\n"
      L"  /user            только для себя, в AppData\\Local\\Programs\n"
      L"  /dir=<каталог>   куда ставить\n"
      L"  /no-assoc        не связывать расширения архивов\n"
      L"  /no-menu         без команд в меню Проводника\n"
      L"  /no-startmenu    без ярлыка в меню «Пуск»\n"
      L"  /?               эта справка\n"
      L"\n"
      L"Коды выхода: 0 — готово, 1 — не удалось, 2 — ошибка в ключах,\n"
      L"3 — отказано в правах администратора.\n"
      L"\n"
      L"Из cmd это выглядит так:\n"
      L"  zorcrate-setup.exe /silent /all /menu\n"
      L"  if errorlevel 1 echo установка не удалась\n"
      L"\n"
      L"Ход установки идёт и в консоль, и в журнал %TEMP%\\zorcrate-setup.log.";

  if (zorcrate::Console::Out().Available()) {
    zorcrate::Console::Out().Line(text);
    return;
  }
  MessageBoxW(nullptr, text.c_str(), L"Установка Zorcrate",
              MB_OK | MB_ICONINFORMATION);
}

// Чем кончилась молчаливая установка — словами, а не только кодом.
void ReportOutcome(const Arguments& arguments, const zorcrate::Status& status) {
  if (status.ok()) {
    WriteLog(L"готово: Zorcrate " + std::wstring(zorcrate::kZorcrateVersionWide) +
             L" поставлен в " + arguments.options.directory);
    return;
  }
  WriteLog(L"ошибка: " + zorcrate::win::Utf8ToWide(status.message()));
}

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE, PWSTR, int) {
  Arguments arguments = ParseArguments();

  if (arguments.help) {
    ShowUsage();
    return kExitOk;
  }

  if (arguments.bad) {
    if (!arguments.silent) {
      MessageBoxW(nullptr, arguments.complaint.c_str(), L"Установка Zorcrate",
                  MB_OK | MB_ICONWARNING);
    }
    WriteLog(L"ошибка в доводах: " + arguments.complaint);
    WriteLog(L"ключи перечисляет «zorcrate-setup.exe /?»");
    return kExitBadArguments;
  }

  if (!arguments.silent) return ShowWindowFlow(instance, &arguments);

  if (!arguments.machine_stage) {
    WriteLog(L"установка Zorcrate " + std::wstring(zorcrate::kZorcrateVersionWide) + L": " +
             (arguments.options.scope == InstallScope::kAllUsers
                  ? L"для всех пользователей"
                  : L"только для себя") +
             L", " + arguments.options.directory);
  }

  const zorcrate::Status status = Perform(arguments, nullptr);
  ReportOutcome(arguments, status);
  if (status.ok()) return kExitOk;
  return status.code() == zorcrate::Error::kCancelled ? kExitCancelled : kExitFailed;
}
