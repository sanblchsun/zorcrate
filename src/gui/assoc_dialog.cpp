#include "assoc_dialog.h"

#include <shellapi.h>

#include <string>
#include <vector>

#include "dialog_builder.h"
#include "theme.h"
#include "platform/win/assoc.h"
#include "platform/win/fs.h"
#include "shell/registration.h"
#include "resource.h"

namespace zorcrate::gui {
namespace {

int CheckBoxId(size_t index) {
  return IDC_ASSOC_FIRST + static_cast<int>(index);
}

// Ставит или снимает команды меню.
//
// Они записываются на всю машину и требуют прав администратора, которых
// у окна нет и быть не должно. Поэтому их ставит консольная программа,
// запущенная с повышением прав: согласие спрашивает сама система, а не
// мы, и отказ — это просто отказ, а не ошибка.
std::wstring ApplyMenu(HWND dialog, bool enable) {
  const std::wstring cli =
      zorcrate::win::JoinPath(zorcrate::win::ProgramDirectory(), L"zorcrate.exe");
  if (!zorcrate::win::PathExists(cli)) {
    return L"рядом с программой нет zorcrate.exe: команды меню ставит она";
  }

  SHELLEXECUTEINFOW info = {};
  info.cbSize = sizeof(info);
  info.fMask = SEE_MASK_NOCLOSEPROCESS;
  info.hwnd = dialog;
  info.lpVerb = L"runas";
  info.lpFile = cli.c_str();
  info.lpParameters = enable ? L"menu on" : L"menu off";
  info.nShow = SW_HIDE;

  if (!ShellExecuteExW(&info)) {
    if (GetLastError() == ERROR_CANCELLED) return std::wstring();
    return L"не удалось запросить права администратора";
  }
  if (info.hProcess != nullptr) {
    WaitForSingleObject(info.hProcess, 60000);
    CloseHandle(info.hProcess);
  }
  return std::wstring();
}

// Применяет отметки: связывает отмеченное, отменяет снятое. Два списка,
// а не один, потому что снятая отметка — это отдельное действие, и
// отличить «не трогали» от «сняли» можно только сравнением с тем, что
// было при открытии диалога.
std::wstring Apply(HWND dialog) {
  const auto& formats = zorcrate::win::KnownFormats();
  std::vector<const zorcrate::win::FormatAssociation*> wanted;
  std::vector<const zorcrate::win::FormatAssociation*> unwanted;

  for (size_t i = 0; i < formats.size(); ++i) {
    if (IsDlgButtonChecked(dialog, CheckBoxId(i)) == BST_CHECKED) {
      wanted.push_back(&formats[i]);
    } else {
      unwanted.push_back(&formats[i]);
    }
  }

  zorcrate::win::RegisterReport registered;
  if (!wanted.empty()) {
    const zorcrate::Status status =
        zorcrate::win::RegisterFormats(wanted, &registered);
    if (!status.ok()) return zorcrate::win::Utf8ToWide(status.message());
  }
  if (!unwanted.empty()) {
    // Снятые отменяются и тогда, когда связаны не были: лишние вызовы
    // здесь безвредны, а проверять каждое расширение заново — лишний
    // код ради экономии нескольких обращений к реестру.
    const zorcrate::Status status = zorcrate::win::UnregisterFormats(unwanted);
    if (!status.ok()) return zorcrate::win::Utf8ToWide(status.message());
  }

  // Команды в меню Проводника — дело отдельное от значков, но живут в
  // том же окне: человеку это одна настройка «как Zorcrate встроен в систему».
  const bool menu =
      IsDlgButtonChecked(dialog, IDC_SHELL_MENU) == BST_CHECKED;
  if (menu != zorcrate::shell::MenuRegistered()) {
    const std::wstring failure = ApplyMenu(dialog, menu);
    if (!failure.empty()) return failure;
  }

  // Расширения, для которых программа выбрана в «Параметрах» Windows.
  // Промолчать здесь нельзя: отметка стоит, а файлы открываются
  // по-прежнему — со стороны это выглядит как «не работает».
  if (!registered.kept_by_user.empty()) {
    std::wstring listed;
    for (const std::wstring& extension : registered.kept_by_user) {
      if (!listed.empty()) listed += L", ";
      listed += extension;
    }
    const std::wstring text =
        L"Эти форматы остались за прежней программой: " + listed +
        L".\n\nДля них выбор сделан в «Параметрах» Windows, и он старше "
        L"любой записи в реестре. Подделывать его Zorcrate не станет — так "
        L"поступают программы, которые потом не выгнать.\n\n"
        L"Открыть «Параметры», чтобы изменить выбор?";
    if (MessageBoxW(dialog, text.c_str(), L"Zorcrate",
                    MB_YESNO | MB_ICONINFORMATION) == IDYES) {
      zorcrate::win::OpenDefaultAppsSettings();
    }
  }
  return std::wstring();
}

INT_PTR CALLBACK DialogProcedure(HWND dialog, UINT message, WPARAM wparam,
                                 LPARAM lparam) {
  (void)lparam;
  // Цвета тёмного оформления. В светлой теме обработчик ничего не
  // делает, и диалог рисует система.
  INT_PTR colored = 0;
  if (HandleDialogMessage(dialog, message, wparam, lparam, &colored)) {
    return colored;
  }

  switch (message) {
    case WM_INITDIALOG: {
      ApplyDialogTheme(dialog);
      const auto& formats = zorcrate::win::KnownFormats();
      for (size_t i = 0; i < formats.size(); ++i) {
        auto state = zorcrate::win::QueryFormat(formats[i]);
        const bool on = state.ok() && state.value().offered;
        CheckDlgButton(dialog, CheckBoxId(i),
                       on ? BST_CHECKED : BST_UNCHECKED);
      }
      CheckDlgButton(dialog, IDC_SHELL_MENU,
                     zorcrate::shell::MenuRegistered() ? BST_CHECKED
                                                  : BST_UNCHECKED);
      return TRUE;
    }

    case WM_COMMAND:
      switch (LOWORD(wparam)) {
        case IDOK: {
          const std::wstring error = Apply(dialog);
          if (!error.empty()) {
            MessageBoxW(dialog, error.c_str(), L"Zorcrate",
                        MB_OK | MB_ICONWARNING);
            return TRUE;   // диалог остаётся открытым
          }
          EndDialog(dialog, 1);
          return TRUE;
        }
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

}  // namespace

bool ShowAssociationsDialog(HWND parent, HINSTANCE instance) {
  DialogBuilder builder(L"Связать форматы с Zorcrate", 252, 170);

  builder.AddStatic(
      L"Отмеченные форматы будут открываться в Zorcrate и получат его значки. "
      L"Снятая отметка возвращает формат прежней программе — ровно той, "
      L"что открывала его до Zorcrate.",
      -1, 12, 8, 228, 36);

  const auto& formats = zorcrate::win::KnownFormats();
  for (size_t i = 0; i < formats.size(); ++i) {
    const int column = static_cast<int>(i % 3);
    const int row = static_cast<int>(i / 3);
    builder.AddCheckBox(formats[i].extension, CheckBoxId(i),
                        14 + column * 76, 52 + row * 16, 70, 12);
  }

  builder.AddCheckBox(L"Команды Zorcrate в контекстном меню Проводника",
                      IDC_SHELL_MENU, 14, 110, 226, 12);
  builder.AddStatic(
      L"Пункт «Zorcrate»: открыть, извлечь, добавить в архив. Ставится на всю "
      L"машину, поэтому система спросит права администратора.",
      -1, 24, 124, 216, 20);

  builder.AddButton(L"Применить", IDOK, 122, 148, 56, 14, true);
  builder.AddButton(L"Отмена", IDCANCEL, 184, 148, 56, 14);

  return builder.Show(parent, instance, DialogProcedure, 0) == 1;
}

}  // namespace zorcrate::gui
