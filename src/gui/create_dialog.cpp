#include "create_dialog.h"

#include <commdlg.h>

#include "dialog_builder.h"
#include "theme.h"
#include "platform/win/fs.h"
#include "resource.h"

namespace zor::gui {
namespace {

// Состояние диалога, передаётся обработчику.
struct DialogState {
  const std::vector<std::wstring>* sources = nullptr;
  CreateArchiveRequest* request = nullptr;
};

// Уровни сжатия в понятных человеку словах: цифры 0-9 сами по себе
// ничего не говорят.
const struct {
  const wchar_t* title;
  int level;
} kLevels[] = {
    {L"Без сжатия — быстро, размер как у исходных файлов", 0},
    {L"Быстрое — заметно быстрее, сжимает чуть хуже", 1},
    {L"Обычное — разумное сочетание (рекомендуется)", 6},
    {L"Плотное — меньше размер, заметно дольше", 9},
};

std::wstring GetText(HWND dialog, int id) {
  const int length = GetWindowTextLengthW(GetDlgItem(dialog, id));
  if (length <= 0) return std::wstring();

  std::wstring text(static_cast<size_t>(length) + 1, L'\0');
  GetDlgItemTextW(dialog, id, text.data(), length + 1);
  text.resize(static_cast<size_t>(length));
  return text;
}

}  // namespace

// Предлагает имя архива по тому, что в него кладут: для одного объекта —
// по его имени, для нескольких — по имени папки, в которой они лежат.
std::wstring SuggestArchiveName(const std::vector<std::wstring>& sources) {
  if (sources.empty()) return L"архив.zip";

  std::wstring base = sources.front();
  while (!base.empty() && (base.back() == L'\\' || base.back() == L'/')) {
    base.pop_back();
  }

  const size_t slash = base.find_last_of(L"\\/");
  const std::wstring directory =
      slash == std::wstring::npos ? std::wstring() : base.substr(0, slash + 1);
  std::wstring name =
      slash == std::wstring::npos ? base : base.substr(slash + 1);

  if (sources.size() > 1) {
    std::wstring parent = directory;
    while (!parent.empty() && (parent.back() == L'\\' || parent.back() == L'/')) {
      parent.pop_back();
    }
    const size_t up = parent.find_last_of(L"\\/");
    name = up == std::wstring::npos ? parent : parent.substr(up + 1);
    // В корне диска папки нет, и «C:.zip» никуда не годится.
    if (name.empty() || name.back() == L':') name = L"архив";
  } else if (!win::IsDirectory(base)) {
    // У файла расширение отбрасывается: «отчёт.docx» даёт «отчёт.zip».
    // У папки отбрасывать нечего, а точка в её имени — часть имени.
    const size_t dot = name.find_last_of(L'.');
    if (dot != std::wstring::npos && dot > 0) name = name.substr(0, dot);
  }

  return directory + name + L".zip";
}

namespace {

INT_PTR CALLBACK DialogProcedure(HWND dialog, UINT message, WPARAM wparam,
                                 LPARAM lparam) {
  auto* state = reinterpret_cast<DialogState*>(
      GetWindowLongPtrW(dialog, GWLP_USERDATA));

  // Цвета тёмного оформления. В светлой теме обработчик ничего не
  // делает, и диалог рисует система.
  INT_PTR colored = 0;
  if (HandleDialogMessage(dialog, message, wparam, lparam, &colored)) {
    return colored;
  }

  switch (message) {
    case WM_INITDIALOG: {
      ApplyDialogTheme(dialog);
      state = reinterpret_cast<DialogState*>(lparam);
      SetWindowLongPtrW(dialog, GWLP_USERDATA, lparam);

      // Что архивируем.
      std::wstring info;
      if (state->sources->size() == 1) {
        info = state->sources->front();
      } else {
        info = L"выбрано объектов: " +
               std::to_wstring(state->sources->size());
      }
      SetDlgItemTextW(dialog, IDC_SOURCE_INFO, info.c_str());

      SetDlgItemTextW(dialog, IDC_ARCHIVE_PATH,
                      SuggestArchiveName(*state->sources).c_str());

      HWND levels = GetDlgItem(dialog, IDC_LEVEL);
      for (const auto& item : kLevels) {
        SendMessageW(levels, CB_ADDSTRING, 0,
                     reinterpret_cast<LPARAM>(item.title));
      }
      SendMessageW(levels, CB_SETCURSEL, 2, 0);   // обычное сжатие

      HWND bits = GetDlgItem(dialog, IDC_AES_BITS);
      for (const wchar_t* item : {L"AES-256 (надёжнее)", L"AES-192",
                                  L"AES-128 (быстрее)"}) {
        SendMessageW(bits, CB_ADDSTRING, 0,
                     reinterpret_cast<LPARAM>(item));
      }
      SendMessageW(bits, CB_SETCURSEL, 0, 0);

      SetFocus(GetDlgItem(dialog, IDC_ARCHIVE_PATH));
      return FALSE;   // фокус расставлен вручную
    }

    case WM_COMMAND:
      switch (LOWORD(wparam)) {
        case IDC_BROWSE: {
          wchar_t path[MAX_PATH] = {};
          wcsncpy(path, GetText(dialog, IDC_ARCHIVE_PATH).c_str(),
                  MAX_PATH - 1);

          OPENFILENAMEW save = {};
          save.lStructSize = sizeof(save);
          save.hwndOwner = dialog;
          save.lpstrFilter =
              L"Архив ZIP\0*.zip\0Архив 7z\0*.7z\0Все файлы\0*.*\0";
          save.lpstrFile = path;
          save.nMaxFile = MAX_PATH;
          save.lpstrDefExt = L"zip";
          save.Flags = OFN_OVERWRITEPROMPT | OFN_PATHMUSTEXIST;
          if (GetSaveFileNameW(&save)) {
            SetDlgItemTextW(dialog, IDC_ARCHIVE_PATH, path);
          }
          return TRUE;
        }

        case IDC_SHOW_PASSWORD: {
          // Показать введённый пароль: иногда нужно убедиться, что
          // раскладка не подвела.
          const bool show =
              IsDlgButtonChecked(dialog, IDC_SHOW_PASSWORD) == BST_CHECKED;
          const wchar_t mask = show ? 0 : L'\x25CF';
          for (const int id : {IDC_PASSWORD, IDC_PASSWORD_AGAIN}) {
            HWND field = GetDlgItem(dialog, id);
            SendMessageW(field, EM_SETPASSWORDCHAR, mask, 0);
            InvalidateRect(field, nullptr, TRUE);
          }
          return TRUE;
        }

        case IDOK: {
          const std::wstring path = GetText(dialog, IDC_ARCHIVE_PATH);
          if (path.empty()) {
            MessageBoxW(dialog, L"Укажите имя архива.", L"Zor",
                        MB_OK | MB_ICONINFORMATION);
            SetFocus(GetDlgItem(dialog, IDC_ARCHIVE_PATH));
            return TRUE;
          }

          const std::wstring password = GetText(dialog, IDC_PASSWORD);
          const std::wstring again = GetText(dialog, IDC_PASSWORD_AGAIN);
          // Опечатка в пароле при создании означает безвозвратно
          // недоступные данные, поэтому его просят ввести дважды.
          if (password != again) {
            MessageBoxW(dialog, L"Пароли не совпадают.", L"Zor",
                        MB_OK | MB_ICONWARNING);
            SetFocus(GetDlgItem(dialog, IDC_PASSWORD_AGAIN));
            return TRUE;
          }

          const LRESULT level_index =
              SendDlgItemMessageW(dialog, IDC_LEVEL, CB_GETCURSEL, 0, 0);
          const LRESULT bits_index =
              SendDlgItemMessageW(dialog, IDC_AES_BITS, CB_GETCURSEL, 0, 0);

          state->request->archive_path = path;
          state->request->password = password;
          state->request->level =
              (level_index >= 0 &&
               level_index < static_cast<LRESULT>(
                                 sizeof(kLevels) / sizeof(kLevels[0])))
                  ? kLevels[level_index].level
                  : 6;
          state->request->aes_bits =
              bits_index == 1 ? 192 : (bits_index == 2 ? 128 : 256);

          EndDialog(dialog, IDOK);
          return TRUE;
        }

        case IDCANCEL:
          EndDialog(dialog, IDCANCEL);
          return TRUE;

        default:
          break;
      }
      break;

    case WM_CLOSE:
      EndDialog(dialog, IDCANCEL);
      return TRUE;

    default:
      break;
  }
  return FALSE;
}

}  // namespace

bool ShowCreateArchiveDialog(HWND parent, HINSTANCE instance,
                             const std::vector<std::wstring>& sources,
                             CreateArchiveRequest* request) {
  if (request == nullptr || sources.empty()) return false;

  DialogBuilder builder(L"Создание архива", 330, 200);

  builder.AddStatic(L"Что архивируем:", -1, 10, 10, 70, 9);
  builder.AddStatic(L"", IDC_SOURCE_INFO, 85, 10, 235, 9);

  builder.AddStatic(L"Имя архива:", -1, 10, 28, 70, 9);
  builder.AddEdit(IDC_ARCHIVE_PATH, 85, 26, 180, 13);
  builder.AddButton(L"Обзор...", IDC_BROWSE, 270, 26, 50, 14);

  builder.AddStatic(L"Сжатие:", -1, 10, 50, 70, 9);
  builder.AddComboBox(IDC_LEVEL, 85, 48, 235, 90);

  builder.AddGroupBox(L"Шифрование (необязательно)", 10, 72, 310, 76);
  builder.AddStatic(L"Пароль:", -1, 20, 88, 60, 9);
  builder.AddEdit(IDC_PASSWORD, 85, 86, 225, 13, true);
  builder.AddStatic(L"Повторите:", -1, 20, 106, 60, 9);
  builder.AddEdit(IDC_PASSWORD_AGAIN, 85, 104, 225, 13, true);
  builder.AddCheckBox(L"Показать пароль", IDC_SHOW_PASSWORD, 85, 122, 100, 10);
  builder.AddStatic(L"Способ:", -1, 20, 136, 60, 9);
  builder.AddComboBox(IDC_AES_BITS, 85, 134, 225, 60);

  builder.AddButton(L"Создать", IDOK, 200, 158, 55, 16, true);
  builder.AddButton(L"Отмена", IDCANCEL, 262, 158, 55, 16);

  DialogState state;
  state.sources = &sources;
  state.request = request;

  const INT_PTR result = builder.Show(parent, instance, DialogProcedure,
                                      reinterpret_cast<LPARAM>(&state));

  // Значение -1 означает, что диалог не удалось создать: обычно это
  // ошибка в собранном шаблоне. Молчать здесь нельзя — со стороны
  // выглядит так, будто программа не отзывается на команду.
  if (result == -1) {
    const DWORD error = GetLastError();
    MessageBoxW(parent,
                (L"Не удалось открыть окно создания архива.\nКод Windows: " +
                 std::to_wstring(error))
                    .c_str(),
                L"Zor", MB_OK | MB_ICONERROR);
    return false;
  }
  return result == IDOK;
}

}  // namespace zor::gui
