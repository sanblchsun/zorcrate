#include "password_dialog.h"

#include "dialog_builder.h"
#include "theme.h"
#include "platform/win/fs.h"
#include "resource.h"

namespace zorcrate::gui {
namespace {

// Сообщение окну-посреднику: «спроси пароль в своём потоке».
constexpr UINT kAskPasswordMessage = WM_APP + 1;
constexpr wchar_t kBridgeClass[] = L"ZorcratePasswordBridge";

// Что передаётся посреднику и что он возвращает.
struct AskPasswordCall {
  const std::wstring* entry_name = nullptr;
  std::wstring* password = nullptr;
  bool accepted = false;
};

struct DialogState {
  const std::wstring* entry_name = nullptr;
  std::wstring* password = nullptr;
};

std::wstring GetText(HWND dialog, int id) {
  const int length = GetWindowTextLengthW(GetDlgItem(dialog, id));
  if (length <= 0) return std::wstring();

  std::wstring text(static_cast<size_t>(length) + 1, L'\0');
  GetDlgItemTextW(dialog, id, text.data(), length + 1);
  text.resize(static_cast<size_t>(length));
  return text;
}

// Длинный путь внутри архива не влезает в строку диалога, а обрезать начало
// бессмысленно: именно хвост отличает один файл от другого.
std::wstring ShortenForDisplay(const std::wstring& path, size_t limit) {
  if (path.size() <= limit) return path;
  return L"..." + path.substr(path.size() - (limit - 3));
}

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

      SetDlgItemTextW(dialog, IDC_ASK_ENTRY,
                      ShortenForDisplay(*state->entry_name, 60).c_str());
      SendDlgItemMessageW(dialog, IDC_ASK_PASSWORD, EM_SETPASSWORDCHAR,
                          L'\x25CF', 0);

      SetFocus(GetDlgItem(dialog, IDC_ASK_PASSWORD));
      return FALSE;   // фокус расставлен вручную
    }

    case WM_COMMAND:
      switch (LOWORD(wparam)) {
        case IDC_ASK_SHOW: {
          // Пароль вводят по одному разу и без подтверждения, так что
          // возможность посмотреть на него здесь нужнее, чем при создании.
          const bool show =
              IsDlgButtonChecked(dialog, IDC_ASK_SHOW) == BST_CHECKED;
          HWND field = GetDlgItem(dialog, IDC_ASK_PASSWORD);
          SendMessageW(field, EM_SETPASSWORDCHAR, show ? 0 : L'\x25CF', 0);
          InvalidateRect(field, nullptr, TRUE);
          return TRUE;
        }

        case IDOK: {
          const std::wstring typed = GetText(dialog, IDC_ASK_PASSWORD);
          if (typed.empty()) {
            MessageBoxW(dialog, L"Введите пароль или нажмите «Отмена».",
                        L"Zorcrate", MB_OK | MB_ICONINFORMATION);
            SetFocus(GetDlgItem(dialog, IDC_ASK_PASSWORD));
            return TRUE;
          }
          *state->password = typed;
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

// Окно-посредник: существует только чтобы принять сообщение и тем самым
// перенести показ диалога в основной поток.
LRESULT CALLBACK BridgeProcedure(HWND window, UINT message, WPARAM wparam,
                                 LPARAM lparam) {
  if (message == kAskPasswordMessage) {
    auto* call = reinterpret_cast<AskPasswordCall*>(lparam);
    auto instance = reinterpret_cast<HINSTANCE>(
        GetWindowLongPtrW(window, GWLP_USERDATA));

    // Родителем берём активное окно потока: во время распаковки это окно
    // хода работы, и запрос появится поверх него, а не под ним.
    HWND parent = GetActiveWindow();

    call->accepted =
        ShowPasswordDialog(parent, instance, *call->entry_name,
                           call->password);
    return 0;
  }
  return DefWindowProcW(window, message, wparam, lparam);
}

HWND CreateBridgeWindow(HINSTANCE instance) {
  WNDCLASSEXW description = {};
  description.cbSize = sizeof(description);
  description.lpfnWndProc = BridgeProcedure;
  description.hInstance = instance;
  description.lpszClassName = kBridgeClass;
  RegisterClassExW(&description);   // повторная регистрация безвредна

  HWND window = CreateWindowExW(0, kBridgeClass, L"", 0, 0, 0, 0, 0,
                                HWND_MESSAGE, nullptr, instance, nullptr);
  if (window != nullptr) {
    SetWindowLongPtrW(window, GWLP_USERDATA,
                      reinterpret_cast<LONG_PTR>(instance));
  }
  return window;
}

}  // namespace

// --------------------------------------------------------------------------

bool ShowPasswordDialog(HWND parent, HINSTANCE instance,
                        const std::wstring& entry_name,
                        std::wstring* password) {
  if (password == nullptr) return false;

  // Флажок и кнопки стоят на разных строках: на одной они перекрывались бы,
  // а перекрытие элементов не мешает им работать и потому легко проходит
  // проверку, оставаясь заметным только человеку.
  DialogBuilder builder(L"Введите пароль", 260, 96);

  builder.AddStatic(L"Элемент зашифрован:", -1, 10, 10, 90, 9);
  builder.AddStatic(L"", IDC_ASK_ENTRY, 10, 23, 240, 9);

  builder.AddStatic(L"Пароль:", -1, 10, 42, 40, 9);
  builder.AddEdit(IDC_ASK_PASSWORD, 55, 40, 195, 13, true);
  builder.AddCheckBox(L"Показать пароль", IDC_ASK_SHOW, 55, 58, 100, 10);

  builder.AddButton(L"ОК", IDOK, 130, 74, 55, 16, true);
  builder.AddButton(L"Отмена", IDCANCEL, 192, 74, 55, 16);

  DialogState state;
  state.entry_name = &entry_name;
  state.password = password;

  const INT_PTR result = builder.Show(parent, instance, DialogProcedure,
                                      reinterpret_cast<LPARAM>(&state));
  if (result == -1) {
    const DWORD error = GetLastError();
    MessageBoxW(parent,
                (L"Не удалось открыть окно ввода пароля.\nКод Windows: " +
                 std::to_wstring(error))
                    .c_str(),
                L"Zorcrate", MB_OK | MB_ICONERROR);
    return false;
  }
  return result == IDOK;
}

// --------------------------------------------------------------------------

GuiPasswordProvider::GuiPasswordProvider(HINSTANCE instance)
    : bridge_(CreateBridgeWindow(instance)) {}

GuiPasswordProvider::~GuiPasswordProvider() {
  if (bridge_ != nullptr) DestroyWindow(bridge_);

  // Пароль не оставляем в памяти дольше, чем нужно: процесс мог быть
  // выгружен в файл подкачки.
  if (!password_.empty()) {
    SecureZeroMemory(password_.data(), password_.size());
  }
}

Result<std::string> GuiPasswordProvider::RequestPassword(
    const std::string& entry_path) {
  if (known_) return password_;
  if (refused_) {
    return Fail(Error::kPasswordRequired, "пароль не введён");
  }

  const std::wstring entry_name = win::Utf8ToWide(entry_path);
  std::wstring typed;

  AskPasswordCall call;
  call.entry_name = &entry_name;
  call.password = &typed;

  if (bridge_ == nullptr) {
    return Fail(Error::kInternal, "окно ввода пароля недоступно");
  }

  // Основной поток покажет диалог и вернётся сюда только с ответом.
  SendMessageW(bridge_, kAskPasswordMessage, 0,
               reinterpret_cast<LPARAM>(&call));

  if (!call.accepted || typed.empty()) {
    // Отказ запоминается до конца операции: иначе архив из тысячи
    // зашифрованных файлов задал бы вопрос тысячу раз.
    refused_ = true;
    return Fail(Error::kPasswordRequired, "пароль не введён");
  }

  password_ = win::WideToUtf8(typed);
  known_ = true;
  SecureZeroMemory(typed.data(), typed.size() * sizeof(wchar_t));
  return password_;
}

void GuiPasswordProvider::Forget() {
  if (!password_.empty()) {
    SecureZeroMemory(password_.data(), password_.size());
  }
  password_.clear();
  known_ = false;
  refused_ = false;
}

}  // namespace zorcrate::gui
