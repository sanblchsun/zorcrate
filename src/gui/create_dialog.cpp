#include "create_dialog.h"

#include <commdlg.h>

#include "dialog_builder.h"
#include "theme.h"
#include "platform/win/fs.h"
#include "resource.h"

namespace zorcrate::gui {
namespace {

// Состояние диалога, передаётся обработчику.
struct DialogState {
  const std::vector<std::wstring>* sources = nullptr;
  CreateArchiveRequest* request = nullptr;
  int format = 0;        // что выбрано в списке форматов сейчас
  int level_index = 2;   // «обычное»: чем сжимали, пока это имело смысл
};

// Форматы, которые Zorcrate создаёт, в порядке показа.
//
// Расширение здесь не для красоты: именно по нему window.cpp потом
// выбирает, чем писать архив. Список в окне и выбор при записи сходятся
// на этом расширении, и другого источника истины о формате нет — иначе
// человек выбрал бы в списке одно, а получил другое.
const struct {
  const wchar_t* title;
  const wchar_t* short_title;  // для фильтра окна «Обзор»
  const wchar_t* extension;
  const wchar_t* also;    // второе привычное расширение; nullptr — нет
  bool compresses;        // имеет ли смысл степень сжатия
  bool encrypts;          // есть ли в формате шифрование
} kFormats[] = {
    {L"ZIP — открывается везде, с паролем (рекомендуется)",
     L"Архив ZIP", L".zip", nullptr, true, true},
    {L"7z — сжимает плотнее, но нужен архиватор",
     L"Архив 7z", L".7z", nullptr, true, false},
    {L"TAR — без сжатия, как принято в системах Unix",
     L"Архив tar", L".tar", nullptr, false, false},
    {L"TAR.GZ — тот же tar, сжатый gzip",
     L"Архив tar.gz", L".tar.gz", L".tgz", true, false},
};
constexpr int kFormatCount = static_cast<int>(sizeof(kFormats) /
                                              sizeof(kFormats[0]));

bool EndsWithIgnoringCase(const std::wstring& text, const std::wstring& tail) {
  if (text.size() < tail.size()) return false;
  return CompareStringOrdinal(text.c_str() + (text.size() - tail.size()),
                              static_cast<int>(tail.size()), tail.c_str(),
                              static_cast<int>(tail.size()),
                              TRUE) == CSTR_EQUAL;
}

// Какой формат означает это имя. -1 — ни один из тех, что мы создаём.
int FormatOfName(const std::wstring& path) {
  for (int i = 0; i < kFormatCount; ++i) {
    if (EndsWithIgnoringCase(path, kFormats[i].extension)) return i;
    if (kFormats[i].also != nullptr &&
        EndsWithIgnoringCase(path, kFormats[i].also)) {
      return i;
    }
  }
  return -1;
}

// Имя с расширением выбранного формата.
//
// Известное расширение заменяется, незнакомое остаётся на месте:
// «отчёт.за.2026» — не имя с расширением, и отрезать от него «.2026»
// значило бы испортить имя.
std::wstring WithFormat(const std::wstring& path, int format) {
  if (format < 0 || format >= kFormatCount) return path;

  std::wstring base = path;
  const int present = FormatOfName(base);
  if (present >= 0) {
    const std::wstring tail =
        EndsWithIgnoringCase(base, kFormats[present].extension)
            ? kFormats[present].extension
            : kFormats[present].also;
    base.resize(base.size() - tail.size());
  }
  return base + kFormats[format].extension;
}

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

// Приводит окно в согласие с выбранным форматом.
//
// Степень сжатия у tar бессмысленна: там нечего сжимать, и список
// уровней только сбивал бы с толку. Шифрование есть лишь в zip, и поля
// пароля для остальных форматов не просто отключаются, а очищаются:
// иначе человек ввёл бы пароль, сменил формат — и ушёл с архивом без
// защиты, уверенный, что защита есть.
void ApplyFormat(HWND dialog, DialogState* state, int format) {
  if (state == nullptr || format < 0 || format >= kFormatCount) return;

  // Уровень, выбранный для сжимающего формата, запоминается: вернувшись
  // к нему, человек найдёт свой выбор, а не «без сжатия».
  if (kFormats[state->format].compresses) {
    const LRESULT chosen =
        SendDlgItemMessageW(dialog, IDC_LEVEL, CB_GETCURSEL, 0, 0);
    if (chosen >= 0) state->level_index = static_cast<int>(chosen);
  }
  state->format = format;

  const bool compresses = kFormats[format].compresses;
  EnableWindow(GetDlgItem(dialog, IDC_LEVEL), compresses ? TRUE : FALSE);
  SendDlgItemMessageW(
      dialog, IDC_LEVEL, CB_SETCURSEL,
      static_cast<WPARAM>(compresses ? state->level_index : 0), 0);

  const bool encrypts = kFormats[format].encrypts;
  for (const int id : {IDC_PASSWORD, IDC_PASSWORD_AGAIN, IDC_SHOW_PASSWORD,
                       IDC_AES_BITS}) {
    EnableWindow(GetDlgItem(dialog, id), encrypts ? TRUE : FALSE);
  }
  if (!encrypts) {
    SetDlgItemTextW(dialog, IDC_PASSWORD, L"");
    SetDlgItemTextW(dialog, IDC_PASSWORD_AGAIN, L"");
  }
  SetDlgItemTextW(dialog, IDC_CRYPTO_GROUP,
                  encrypts ? L"Шифрование (необязательно)"
                           : L"Шифрование — только в формате ZIP");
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

      HWND formats = GetDlgItem(dialog, IDC_FORMAT);
      for (const auto& item : kFormats) {
        SendMessageW(formats, CB_ADDSTRING, 0,
                     reinterpret_cast<LPARAM>(item.title));
      }

      const std::wstring suggested = SuggestArchiveName(*state->sources);
      SetDlgItemTextW(dialog, IDC_ARCHIVE_PATH, suggested.c_str());
      const int suggested_format = FormatOfName(suggested);
      SendMessageW(
          formats, CB_SETCURSEL,
          static_cast<WPARAM>(suggested_format < 0 ? 0 : suggested_format), 0);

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

      ApplyFormat(dialog, state, suggested_format < 0 ? 0 : suggested_format);

      SetFocus(GetDlgItem(dialog, IDC_ARCHIVE_PATH));
      return FALSE;   // фокус расставлен вручную
    }

    case WM_COMMAND:
      if (state == nullptr) break;
      switch (LOWORD(wparam)) {
        case IDC_FORMAT:
          if (HIWORD(wparam) == CBN_SELCHANGE) {
            const LRESULT chosen =
                SendDlgItemMessageW(dialog, IDC_FORMAT, CB_GETCURSEL, 0, 0);
            if (chosen >= 0 && chosen < kFormatCount) {
              const int format = static_cast<int>(chosen);
              SetDlgItemTextW(
                  dialog, IDC_ARCHIVE_PATH,
                  WithFormat(GetText(dialog, IDC_ARCHIVE_PATH), format)
                      .c_str());
              ApplyFormat(dialog, state, format);
            }
            return TRUE;
          }
          break;

        case IDC_ARCHIVE_PATH:
          // Имя можно набрать и руками. Список тогда следует за
          // расширением, а не наоборот: писать архив всё равно будет
          // оно, и показывать в списке что-то другое значило бы врать.
          if (HIWORD(wparam) == EN_CHANGE) {
            const int format = FormatOfName(GetText(dialog, IDC_ARCHIVE_PATH));
            if (format >= 0 && format != state->format) {
              SendDlgItemMessageW(dialog, IDC_FORMAT, CB_SETCURSEL,
                                  static_cast<WPARAM>(format), 0);
              ApplyFormat(dialog, state, format);
            }
            return TRUE;
          }
          break;

        case IDC_BROWSE: {
          wchar_t path[MAX_PATH] = {};
          wcsncpy(path, GetText(dialog, IDC_ARCHIVE_PATH).c_str(),
                  MAX_PATH - 1);

          // Фильтр собирается из того же списка форматов: «Обзор»,
          // предлагающий не то, что окно умеет создавать, хуже, чем
          // никакой.
          std::wstring filter;
          for (const auto& item : kFormats) {
            filter += item.short_title;
            filter.push_back(L'\0');
            filter += std::wstring(L"*") + item.extension;
            if (item.also != nullptr) {
              filter += std::wstring(L";*") + item.also;
            }
            filter.push_back(L'\0');
          }
          filter += L"Все файлы";
          filter.push_back(L'\0');
          filter += L"*.*";
          filter.push_back(L'\0');
          filter.push_back(L'\0');

          // Расширение без точки: его система подставит, если человек
          // наберёт имя без расширения вовсе.
          const std::wstring preferred =
              std::wstring(kFormats[state->format].extension).substr(1);

          OPENFILENAMEW save = {};
          save.lStructSize = sizeof(save);
          save.hwndOwner = dialog;
          save.lpstrFilter = filter.c_str();
          save.nFilterIndex = static_cast<DWORD>(state->format + 1);
          save.lpstrFile = path;
          save.nMaxFile = MAX_PATH;
          save.lpstrDefExt = preferred.c_str();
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
            MessageBoxW(dialog, L"Укажите имя архива.", L"Zorcrate",
                        MB_OK | MB_ICONINFORMATION);
            SetFocus(GetDlgItem(dialog, IDC_ARCHIVE_PATH));
            return TRUE;
          }

          // Формат определяется расширением имени — и если оно ни на
          // что не похоже, раньше молча получался zip с чужим
          // расширением. Теперь это отказ: человек выбирал формат, а не
          // имя файла.
          const int format = FormatOfName(path);
          if (format < 0) {
            MessageBoxW(dialog,
                        L"По имени не видно, какой формат создавать.\n\n"
                        L"Выберите формат в списке — расширение "
                        L"подставится само.",
                        L"Zorcrate", MB_OK | MB_ICONINFORMATION);
            SetFocus(GetDlgItem(dialog, IDC_FORMAT));
            return TRUE;
          }

          const std::wstring password = GetText(dialog, IDC_PASSWORD);
          const std::wstring again = GetText(dialog, IDC_PASSWORD_AGAIN);
          // Опечатка в пароле при создании означает безвозвратно
          // недоступные данные, поэтому его просят ввести дважды.
          if (password != again) {
            MessageBoxW(dialog, L"Пароли не совпадают.", L"Zorcrate",
                        MB_OK | MB_ICONWARNING);
            SetFocus(GetDlgItem(dialog, IDC_PASSWORD_AGAIN));
            return TRUE;
          }
          // Поля пароля для таких форматов отключены и очищены, так что
          // сюда дойти неоткуда. Проверка всё равно стоит: выдать архив
          // без защиты в ответ на введённый пароль — худшее, что может
          // сделать архиватор.
          if (!password.empty() && !kFormats[format].encrypts) {
            MessageBoxW(dialog,
                        L"Шифрование есть только в формате ZIP.\n\n"
                        L"Выберите ZIP или уберите пароль.",
                        L"Zorcrate", MB_OK | MB_ICONWARNING);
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

  DialogBuilder builder(L"Создание архива", 330, 218);

  builder.AddStatic(L"Что архивируем:", -1, 10, 10, 70, 9);
  builder.AddStatic(L"", IDC_SOURCE_INFO, 85, 10, 235, 9);

  builder.AddStatic(L"Формат:", -1, 10, 28, 70, 9);
  builder.AddComboBox(IDC_FORMAT, 85, 26, 235, 90);

  builder.AddStatic(L"Имя архива:", -1, 10, 46, 70, 9);
  builder.AddEdit(IDC_ARCHIVE_PATH, 85, 44, 180, 13);
  builder.AddButton(L"Обзор...", IDC_BROWSE, 270, 44, 50, 14);

  builder.AddStatic(L"Сжатие:", -1, 10, 68, 70, 9);
  builder.AddComboBox(IDC_LEVEL, 85, 66, 235, 90);

  builder.AddGroupBox(L"Шифрование (необязательно)", 10, 90, 310, 76,
                      IDC_CRYPTO_GROUP);
  builder.AddStatic(L"Пароль:", -1, 20, 106, 60, 9);
  builder.AddEdit(IDC_PASSWORD, 85, 104, 225, 13, true);
  builder.AddStatic(L"Повторите:", -1, 20, 124, 60, 9);
  builder.AddEdit(IDC_PASSWORD_AGAIN, 85, 122, 225, 13, true);
  builder.AddCheckBox(L"Показать пароль", IDC_SHOW_PASSWORD, 85, 140, 100, 10);
  builder.AddStatic(L"Способ:", -1, 20, 154, 60, 9);
  builder.AddComboBox(IDC_AES_BITS, 85, 152, 225, 60);

  builder.AddButton(L"Создать", IDOK, 200, 176, 55, 16, true);
  builder.AddButton(L"Отмена", IDCANCEL, 262, 176, 55, 16);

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
                L"Zorcrate", MB_OK | MB_ICONERROR);
    return false;
  }
  return result == IDOK;
}

}  // namespace zorcrate::gui
