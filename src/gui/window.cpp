#include "window.h"

#include <commctrl.h>
#include <commdlg.h>
#include <shellapi.h>
#include <shlobj.h>

#include <algorithm>
#include <map>
#include <set>

#include "assoc_dialog.h"
#include "create_dialog.h"
#include "password_dialog.h"
#include "platform/win/disk_sink.h"
#include "progress_dialog.h"
#include "platform/win/fs.h"
#include "resource.h"
#include "theme.h"
#include "zorcrate_version.h"
#include "dpi.h"
#include "zorcrate/format/sevenzip/sevenzip_writer.h"
#include "zorcrate/format/zip/zip_writer.h"
#include "zorcrate/archive/dos_time.h"
#include "zorcrate/format/cab/cab_reader.h"
#include "zorcrate/format/iso/iso_reader.h"
#include "zorcrate/format/packed/packed_reader.h"
#ifdef ZORCRATE_HAVE_UNRAR
#include "zorcrate/format/rar/rar_reader.h"
#endif
#include "zorcrate/format/sevenzip/sevenzip_reader.h"
#include "zorcrate/format/tar/tar_reader.h"
#include "zorcrate/codec/deflate.h"
#include "zorcrate/format/tar/tar_writer.h"
#include "zorcrate/format/zip/zip_reader.h"

namespace zorcrate::gui {
namespace {

constexpr wchar_t kWindowClass[] = L"ZorcrateMainWindow";
constexpr wchar_t kAppTitle[] = L"Zorcrate";

// Столбцы списка файлов.
enum Column {
  kColumnName = 0,
  kColumnSize,
  kColumnPacked,
  kColumnModified,
  kColumnMethod,
  kColumnCount,
};

// Заголовки и ширины столбцов. Ширины заданы в точках базового масштаба
// и пересчитываются под экран.
constexpr struct {
  const wchar_t* title;
  int width;
  int format;
} kColumns[kColumnCount] = {
    {L"Имя", 320, LVCFMT_LEFT},
    {L"Размер", 100, LVCFMT_RIGHT},
    {L"Сжат", 100, LVCFMT_RIGHT},
    {L"Изменён", 130, LVCFMT_LEFT},
    {L"Метод", 140, LVCFMT_LEFT},
};

std::wstring FormatSize(uint64_t bytes) {
  if (bytes < 1024) return std::to_wstring(bytes) + L" Б";

  const wchar_t* const units[] = {L"КБ", L"МБ", L"ГБ", L"ТБ", L"ПБ"};
  double value = static_cast<double>(bytes) / 1024.0;
  size_t unit = 0;
  while (value >= 1024.0 && unit + 1 < sizeof(units) / sizeof(units[0])) {
    value /= 1024.0;
    ++unit;
  }

  wchar_t buffer[32];
  if (value < 10.0) {
    swprintf(buffer, 32, L"%.1f %ls", value, units[unit]);
  } else {
    swprintf(buffer, 32, L"%.0f %ls", value, units[unit]);
  }
  return buffer;
}

std::wstring FormatTimestamp(const Timestamp& stamp) {
  uint16_t dos_date = 0;
  uint16_t dos_time = 0;
  TimestampToDosTime(stamp, &dos_date, &dos_time);

  wchar_t buffer[32];
  swprintf(buffer, 32, L"%04u-%02u-%02u %02u:%02u",
           1980u + ((dos_date >> 9) & 0x7F), (dos_date >> 5) & 0x0F,
           dos_date & 0x1F, (dos_time >> 11) & 0x1F, (dos_time >> 5) & 0x3F);
  return buffer;
}

// Включает или убирает объёмную рамку элемента.
//
// Рисует её система своими цветами, и при тёмной теме это белая черта
// поверх тёмного окна — ни оформление, ни WM_CTLCOLOR* на неё не
// действуют. Убирается она только снятием признака.
void SetFrameEdge(HWND control, LONG_PTR bit, bool on) {
  if (control == nullptr) return;
  const LONG_PTR style = GetWindowLongPtrW(control, GWL_EXSTYLE);
  const LONG_PTR wanted = on ? (style | bit) : (style & ~bit);
  if (wanted == style) return;
  SetWindowLongPtrW(control, GWL_EXSTYLE, wanted);
  SetWindowPos(control, nullptr, 0, 0, 0, 0,
               SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE |
                   SWP_FRAMECHANGED);
}

// Запрашивает у пользователя каталог.
bool AskForDirectory(HWND owner, const std::wstring& title,
                     std::wstring* result) {
  BROWSEINFOW info = {};
  info.hwndOwner = owner;
  info.lpszTitle = title.c_str();
  info.ulFlags = BIF_RETURNONLYFSDIRS | BIF_NEWDIALOGSTYLE;

  LPITEMIDLIST selected = SHBrowseForFolderW(&info);
  if (selected == nullptr) return false;

  wchar_t path[MAX_PATH] = {};
  const bool ok = SHGetPathFromIDListW(selected, path) != FALSE;
  CoTaskMemFree(selected);

  if (ok) *result = path;
  return ok;
}

}  // namespace

// --------------------------------------------------------------------------

class MainWindow::Impl {
 public:
  bool Create(HINSTANCE instance, int show_command,
              const StartupRequest& request);
  int RunMessageLoop();

 private:
  // Один видимый ряд списка: либо каталог, либо файл архива.
  struct Row {
    std::wstring name;        // имя без пути
    bool is_directory = false;
    size_t entry_index = 0;   // для файлов — номер элемента в архиве
    uint64_t size = 0;
    uint64_t packed = 0;
    std::wstring modified;
    std::wstring method;
    bool encrypted = false;
  };

  static LRESULT CALLBACK WindowProc(HWND window, UINT message, WPARAM wparam,
                                     LPARAM lparam);
  LRESULT HandleMessage(UINT message, WPARAM wparam, LPARAM lparam);

  void CreateToolbar();
  void CreateChildren();
  void LayoutChildren();

  // Пересчитывает интерфейс под новый масштаб экрана.
  void ApplyDpi(int dpi);
  int Scaled(int value) const { return Scale(value, dpi_); }
  void OnCommand(int id);
  void OnListNotify(LPNMHDR header);
  void OnGetDisplayInfo(NMLVDISPINFOW* info);
  void OnDoubleClick();

  bool OpenArchive(const std::wstring& path, bool report_errors = true);
  void CloseArchive();
  void RebuildRows();
  void NavigateTo(const std::string& directory);
  void NavigateUp();
  void ExtractSelected(bool ask_destination);
  void ExtractTo(const std::wstring& destination);
  void TestArchive();
  void CreateArchive(const std::vector<std::wstring>& sources);
  void CreateArchiveWith(const std::vector<std::wstring>& sources,
                         const CreateArchiveRequest& request);
  void RunStartupAction(const StartupRequest& request);
  void CreateFromFolder();
  void CreateFromFiles();
  void UpdateStatus(const std::wstring& text);
  void ShowError(const std::wstring& text);
  void ForgetPasswordIfRejected(const Status& status);

  // Оформление. Применяется при создании окна, при смене выбора в меню и
  // при оповещении системы о смене её собственной темы.
  void ApplyTheme();
  void SetTheme(ThemeChoice choice);
  bool DrawToolbar(LPNMTBCUSTOMDRAW draw, LRESULT* result);
  bool DrawListHeader(LPNMCUSTOMDRAW draw, LRESULT* result);
  void DrawStatusPart(const DRAWITEMSTRUCT* draw);
  void PaintMenuBarEdge();

  // Полоса с заголовками столбцов и строка состояния рисуют текст
  // системным цветом, и перекрасить их иначе нельзя: первой приходят
  // извещения об отрисовке к списку, а не к окну, вторая стирает фон
  // сама. Поэтому оба элемента подменяются своими обработчиками.
  static LRESULT CALLBACK ListSubclass(HWND window, UINT message,
                                       WPARAM wparam, LPARAM lparam,
                                       UINT_PTR id, DWORD_PTR data);
  static LRESULT CALLBACK StatusSubclass(HWND window, UINT message,
                                         WPARAM wparam, LPARAM lparam,
                                         UINT_PTR id, DWORD_PTR data);
  static LRESULT CALLBACK HeaderSubclass(HWND window, UINT message,
                                         WPARAM wparam, LPARAM lparam,
                                         UINT_PTR id, DWORD_PTR data);

  HINSTANCE instance_ = nullptr;
  HWND window_ = nullptr;
  HWND list_ = nullptr;
  HWND status_ = nullptr;
  HWND toolbar_ = nullptr;
  HWND path_bar_ = nullptr;

  // Масштаб экрана и шрифт под него. Шрифт общий для всех элементов:
  // каждый из них иначе взял бы системный растровый, который не
  // масштабируется и выглядит как в девяностые.
  int dpi_ = kBaseDpi;
  // Запущено из меню Проводника: окна не видно, и сообщать об успехе
  // нечем — да и незачем. Распакованные файлы на месте, это и есть
  // ответ; окно с итогом пришлось бы закрывать вручную после каждого
  // действия, а их бывает по десятку подряд.
  bool interactive_ = true;
  HFONT font_ = nullptr;

  ThemeChoice theme_choice_ = ThemeChoice::kSystem;
  bool dark_ = false;
  // Текст строки состояния: в тёмной теме её рисует программа, и текст
  // системе больше не отдаётся.
  std::wstring status_text_;
  HMENU menu_ = nullptr;

  std::wstring archive_path_;
  SeekableReaderPtr source_;
  ArchiveReaderPtr archive_;

  // Источник пароля живёт дольше читателя: тот хранит указатель на него.
  std::unique_ptr<GuiPasswordProvider> password_;

  // Текущий каталог внутри архива: пустая строка — корень.
  std::string current_directory_;
  std::vector<Row> rows_;
};

// --------------------------------------------------------------------------

LRESULT CALLBACK MainWindow::Impl::WindowProc(HWND window, UINT message,
                                              WPARAM wparam, LPARAM lparam) {
  Impl* self = nullptr;

  if (message == WM_NCCREATE) {
    auto* create = reinterpret_cast<CREATESTRUCTW*>(lparam);
    self = static_cast<Impl*>(create->lpCreateParams);
    SetWindowLongPtrW(window, GWLP_USERDATA,
                      reinterpret_cast<LONG_PTR>(self));
    self->window_ = window;
  } else {
    self = reinterpret_cast<Impl*>(GetWindowLongPtrW(window, GWLP_USERDATA));
  }

  if (self != nullptr) return self->HandleMessage(message, wparam, lparam);
  return DefWindowProcW(window, message, wparam, lparam);
}

LRESULT MainWindow::Impl::HandleMessage(UINT message, WPARAM wparam,
                                        LPARAM lparam) {
  switch (message) {
    case WM_CREATE:
      CreateChildren();
      return 0;

    case WM_SIZE:
      LayoutChildren();
      return 0;

    case WM_COMMAND:
      OnCommand(LOWORD(wparam));
      return 0;

    case WM_NOTIFY: {
      auto* notification = reinterpret_cast<LPNMHDR>(lparam);
      // Панель инструментов рисует подписи системным цветом текста, и
      // в тёмной теме они оказались бы чёрными на тёмном.
      if (notification->hwndFrom == toolbar_ &&
          notification->code == NM_CUSTOMDRAW) {
        LRESULT result = CDRF_DODEFAULT;
        if (DrawToolbar(reinterpret_cast<LPNMTBCUSTOMDRAW>(lparam), &result)) {
          return result;
        }
        return CDRF_DODEFAULT;
      }
      OnListNotify(notification);
      return 0;
    }

    case WM_CTLCOLORSTATIC:
      // Строка с местом внутри архива — поле, а не панель: цвет у неё
      // тот же, что у списка. Без рамки, которую в тёмной теме пришлось
      // убрать, иначе она сливалась бы с панелью над собой.
      if (dark_ && reinterpret_cast<HWND>(lparam) == path_bar_) {
        const Palette palette = PaletteFor(true);
        auto context = reinterpret_cast<HDC>(wparam);
        SetTextColor(context, palette.text);
        SetBkColor(context, palette.window);
        return reinterpret_cast<LRESULT>(WindowBrush(true));
      }
      [[fallthrough]];
    case WM_CTLCOLORBTN:
    case WM_CTLCOLOREDIT:
    case WM_CTLCOLORLISTBOX: {
      INT_PTR brush = 0;
      if (HandleDialogColors(message, wparam, lparam, &brush)) {
        return static_cast<LRESULT>(brush);
      }
      break;
    }

    case WM_ERASEBKGND:
      if (dark_) {
        RECT client = {};
        GetClientRect(window_, &client);
        FillRect(reinterpret_cast<HDC>(wparam), &client, SurfaceBrush(true));
        return 1;
      }
      break;

    case WM_MEASUREITEM:
      if (MeasureMenuItem(reinterpret_cast<MEASUREITEMSTRUCT*>(lparam),
                          dark_)) {
        return TRUE;
      }
      break;

    case WM_DRAWITEM: {
      auto* draw = reinterpret_cast<DRAWITEMSTRUCT*>(lparam);
      if (DrawMenuItem(draw, dark_)) return TRUE;
      if (draw != nullptr && draw->hwndItem == status_) {
        DrawStatusPart(draw);
        return TRUE;
      }
      break;
    }

    case WM_NCPAINT: {
      // Полоса меню лежит вне клиентской области, и под ней система
      // проводит черту цветом окна — при тёмной теме это белая линия
      // во всю ширину. Другого способа её убрать нет: рисует её
      // обработчик по умолчанию, и запретить ему нельзя, можно только
      // закрасить следом.
      const LRESULT drawn = DefWindowProcW(window_, message, wparam, lparam);
      PaintMenuBarEdge();
      return drawn;
    }

    case WM_NCACTIVATE: {
      const LRESULT drawn = DefWindowProcW(window_, message, wparam, lparam);
      PaintMenuBarEdge();
      return drawn;
    }

    case WM_SETTINGCHANGE:
      // О смене своей темы система сообщает этим же сообщением, назвав
      // в lparam раздел настроек.
      if (lparam != 0 &&
          CompareStringOrdinal(reinterpret_cast<const wchar_t*>(lparam), -1,
                               L"ImmersiveColorSet", -1, TRUE) == CSTR_EQUAL) {
        ForgetSystemTheme();
        if (theme_choice_ == ThemeChoice::kSystem) ApplyTheme();
      }
      break;

    case WM_DROPFILES: {
      // Перетаскивание архива открывает его, перетаскивание прочих
      // файлов предлагает сложить их в новый архив.
      auto drop = reinterpret_cast<HDROP>(wparam);
      const UINT count = DragQueryFileW(drop, 0xFFFFFFFF, nullptr, 0);

      std::vector<std::wstring> dropped;
      for (UINT i = 0; i < count; ++i) {
        wchar_t path[MAX_PATH] = {};
        if (DragQueryFileW(drop, i, path, MAX_PATH) != 0) {
          dropped.emplace_back(path);
        }
      }
      DragFinish(drop);

      if (dropped.empty()) return 0;

      // Один файл, похожий на архив, открываем; всё остальное архивируем.
      if (dropped.size() == 1) {
        auto info = win::QueryFileInfo(dropped.front());
        // Молча: если файл окажется не архивом, мы просто предложим
        // положить его в новый, и сообщение об ошибке было бы лишним.
        if (info.ok() && !info.value().is_directory &&
            OpenArchive(dropped.front(), false)) {
          return 0;
        }
      }
      CreateArchive(dropped);
      return 0;
    }

    case WM_DPICHANGED: {
      // Система сообщает новый масштаб и предлагает прямоугольник окна:
      // его надо принять, иначе окно останется прежнего размера в
      // точках и станет вдвое меньше на вид.
      const RECT* suggested = reinterpret_cast<const RECT*>(lparam);
      SetWindowPos(window_, nullptr, suggested->left, suggested->top,
                   suggested->right - suggested->left,
                   suggested->bottom - suggested->top,
                   SWP_NOZORDER | SWP_NOACTIVATE);
      ApplyDpi(static_cast<int>(HIWORD(wparam)));
      return 0;
    }

    case WM_DESTROY:
      if (font_ != nullptr) {
        DeleteObject(font_);
        font_ = nullptr;
      }
      PostQuitMessage(0);
      return 0;

    default:
      break;
  }
  return DefWindowProcW(window_, message, wparam, lparam);
}

// Панель с основными действиями. Подписи текстом, без значков: значок
// без подписи приходится угадывать, а подпись понятна сразу.
//
// Создаётся заново при каждой смене масштаба, и это не лень. Ширину
// кнопки панель измеряет один раз, когда кнопку добавляют, и запоминает.
// После смены шрифта подписи становятся шире, а кнопки остаются
// прежними: «Добавить» превращается в «Доба…». Ни TB_AUTOSIZE, ни
// сброс ширины через TB_SETBUTTONINFO измерения не повторяют —
// проверено на экране с масштабом 150%.
void MainWindow::Impl::CreateToolbar() {
  toolbar_ = CreateWindowExW(
      0, TOOLBARCLASSNAMEW, L"",
      WS_CHILD | WS_VISIBLE | TBSTYLE_FLAT | TBSTYLE_LIST | CCS_NODIVIDER,
      0, 0, 0, 0, window_, reinterpret_cast<HMENU>(IDC_TOOLBAR), instance_,
      nullptr);

  SendMessageW(toolbar_, TB_BUTTONSTRUCTSIZE, sizeof(TBBUTTON), 0);
  SendMessageW(toolbar_, TB_SETEXTENDEDSTYLE, 0, TBSTYLE_EX_MIXEDBUTTONS);

  const struct {
    const wchar_t* text;
    int command;
  } buttons[] = {
      {L"Добавить", IDM_FILE_CREATE_FILES},
      {L"Извлечь", IDM_ACTION_EXTRACT_TO},
      {L"Проверить", IDM_ACTION_TEST},
      {L"Вверх", IDM_VIEW_UP},
  };

  std::vector<TBBUTTON> items;
  for (const auto& button : buttons) {
    const INT_PTR label = SendMessageW(
        toolbar_, TB_ADDSTRINGW, 0,
        reinterpret_cast<LPARAM>(
            (std::wstring(button.text) + L"\0\0").c_str()));

    TBBUTTON item = {};
    item.iBitmap = I_IMAGENONE;
    item.idCommand = button.command;
    item.fsState = TBSTATE_ENABLED;
    item.fsStyle = BTNS_BUTTON | BTNS_AUTOSIZE | BTNS_SHOWTEXT;
    item.iString = label;
    items.push_back(item);
  }
  SendMessageW(toolbar_, TB_ADDBUTTONS, items.size(),
               reinterpret_cast<LPARAM>(items.data()));

  if (font_ != nullptr) {
    SendMessageW(toolbar_, WM_SETFONT, reinterpret_cast<WPARAM>(font_), TRUE);
  }
  SendMessageW(toolbar_, TB_AUTOSIZE, 0, 0);
}

void MainWindow::Impl::CreateChildren() {
  // Строка с текущим местом внутри архива: без неё непонятно, в каком
  // каталоге находишься после перехода вглубь.
  path_bar_ = CreateWindowExW(
      WS_EX_STATICEDGE, L"STATIC", L"",
      WS_CHILD | WS_VISIBLE | SS_LEFTNOWORDWRAP | SS_CENTERIMAGE, 0, 0, 0, 0,
      window_, reinterpret_cast<HMENU>(IDC_PATH_BAR), instance_, nullptr);

  // Список файлов. Режим с обратными вызовами: содержимое запрашивается
  // по мере отрисовки, поэтому открытие огромного архива не требует
  // создания сотен тысяч строк.
  list_ = CreateWindowExW(
      WS_EX_CLIENTEDGE, WC_LISTVIEWW, L"",
      WS_CHILD | WS_VISIBLE | LVS_REPORT | LVS_OWNERDATA | LVS_SHOWSELALWAYS,
      0, 0, 0, 0, window_, reinterpret_cast<HMENU>(IDC_FILE_LIST), instance_,
      nullptr);

  ListView_SetExtendedListViewStyle(
      list_, LVS_EX_FULLROWSELECT | LVS_EX_DOUBLEBUFFER | LVS_EX_GRIDLINES);

  for (int i = 0; i < kColumnCount; ++i) {
    LVCOLUMNW column = {};
    column.mask = LVCF_TEXT | LVCF_WIDTH | LVCF_FMT;
    column.pszText = const_cast<wchar_t*>(kColumns[i].title);
    column.cx = Scaled(kColumns[i].width);
    column.fmt = kColumns[i].format;
    ListView_InsertColumn(list_, i, &column);
  }

  status_ = CreateWindowExW(0, STATUSCLASSNAMEW, L"",
                            WS_CHILD | WS_VISIBLE | SBARS_SIZEGRIP, 0, 0, 0, 0,
                            window_, reinterpret_cast<HMENU>(IDC_STATUS_BAR),
                            instance_, nullptr);

  SetWindowSubclass(list_, ListSubclass, 1,
                    reinterpret_cast<DWORD_PTR>(this));
  SetWindowSubclass(ListView_GetHeader(list_), HeaderSubclass, 3,
                    reinterpret_cast<DWORD_PTR>(this));
  SetWindowSubclass(status_, StatusSubclass, 2,
                    reinterpret_cast<DWORD_PTR>(this));

  // Масштаб становится известен только теперь: он берётся от экрана, на
  // котором оказалось окно.
  ApplyDpi(DpiForWindow(window_));

  DragAcceptFiles(window_, TRUE);
  UpdateStatus(L"Откройте архив: Файл → Открыть или перетащите его в окно");
}

// Пересчитывает всё, что зависит от масштаба: шрифт элементов, ширины
// столбцов и разметку. Вызывается при создании окна и при переносе его
// на экран с другим масштабом.
void MainWindow::Impl::ApplyDpi(int dpi) {
  dpi_ = dpi;

  HFONT font = CreateInterfaceFont(dpi_);
  if (font != nullptr) {
    // Старый шрифт удаляется только после того, как все элементы
    // перешли на новый: удалить используемый шрифт — значит остаться
    // без текста.
    for (HWND control : {path_bar_, list_, status_}) {
      if (control != nullptr) {
        SendMessageW(control, WM_SETFONT, reinterpret_cast<WPARAM>(font),
                     TRUE);
      }
    }
    if (font_ != nullptr) DeleteObject(font_);
    font_ = font;
  }

  // Панель пересоздаётся: измерить подписи заново она умеет только так.
  // Поле обнуляется до разрушения окна, а не после: DestroyWindow по
  // дороге рассылает сообщения, и обработчик, вызванный из них, нашёл
  // бы в поле уже недействительный описатель.
  if (toolbar_ != nullptr) {
    HWND previous = toolbar_;
    toolbar_ = nullptr;
    DestroyWindow(previous);
  }
  CreateToolbar();

  if (list_ != nullptr) {
    for (int i = 0; i < kColumnCount; ++i) {
      ListView_SetColumnWidth(list_, i, Scaled(kColumns[i].width));
    }
  }
  LayoutChildren();

  // Панель создана заново и об оформлении ничего не знает.
  if (window_ != nullptr) ApplyTheme();

  // Перерисовать всё целиком. Строка с путём — это STATIC, а он
  // подложку под собой не стирает: после смены шрифта на её месте
  // оставались обе надписи разом, старая под новой.
  InvalidateRect(window_, nullptr, TRUE);
}

void MainWindow::Impl::LayoutChildren() {
  RECT client = {};
  GetClientRect(window_, &client);

  // Панель и строка состояния сами выбирают высоту, список занимает
  // всё оставшееся место.
  SendMessageW(toolbar_, TB_AUTOSIZE, 0, 0);
  RECT toolbar_rect = {};
  GetWindowRect(toolbar_, &toolbar_rect);
  const int toolbar_height = toolbar_rect.bottom - toolbar_rect.top;

  SendMessageW(status_, WM_SIZE, 0, 0);
  RECT status_rect = {};
  GetWindowRect(status_, &status_rect);
  const int status_height = status_rect.bottom - status_rect.top;

  const int path_height = Scaled(22);
  MoveWindow(path_bar_, 0, toolbar_height, client.right, path_height, TRUE);

  const int list_top = toolbar_height + path_height;
  MoveWindow(list_, 0, list_top, client.right,
             client.bottom - list_top - status_height, TRUE);
}

void MainWindow::Impl::UpdateStatus(const std::wstring& text) {
  status_text_ = text;
  if (status_ == nullptr) return;

  if (dark_) {
    // Текст строки состояния система рисует цветом COLOR_BTNTEXT, то
    // есть почти чёрным, и задать другой нечем: ни WM_CTLCOLOR*, ни
    // оформление на неё не действуют. Поэтому часть объявляется
    // рисуемой вручную, а текст хранится у нас.
    SendMessageW(status_, SB_SETTEXTW, SBT_OWNERDRAW, 0);
    InvalidateRect(status_, nullptr, TRUE);
  } else {
    SendMessageW(status_, SB_SETTEXTW, 0,
                 reinterpret_cast<LPARAM>(status_text_.c_str()));
  }
}

// --------------------------------------------------------------------------
// Оформление
// --------------------------------------------------------------------------

void MainWindow::Impl::ApplyTheme() {
  dark_ = DarkWanted(theme_choice_);
  const Palette palette = PaletteFor(dark_);

  ApplyFrameTheme(window_, dark_);
  SetFrameEdge(list_, WS_EX_CLIENTEDGE, !dark_);
  SetFrameEdge(path_bar_, WS_EX_STATICEDGE, !dark_);
  ApplyControlTheme(list_, dark_);
  ApplyControlTheme(ListView_GetHeader(list_), dark_);
  ApplyControlTheme(toolbar_, dark_);
  ApplyControlTheme(path_bar_, dark_);
  ApplyControlTheme(status_, dark_);

  if (list_ != nullptr) {
    ListView_SetBkColor(list_, palette.window);
    ListView_SetTextBkColor(list_, palette.window);
    ListView_SetTextColor(list_, palette.text);

    // Сетка рисуется цветом, который задать нельзя: в тёмной теме она
    // выходит светлее строк и расчерчивает список ярче самого списка.
    DWORD extended = LVS_EX_FULLROWSELECT | LVS_EX_DOUBLEBUFFER;
    if (!dark_) extended |= LVS_EX_GRIDLINES;
    ListView_SetExtendedListViewStyle(list_, extended);
  }

  // Отметка у выбранного оформления ставится до ApplyMenuTheme:
  // CheckMenuRadioItem задаёт тип пункта целиком, и признак своей
  // отрисовки надо выставлять после него.
  if (menu_ != nullptr) {
    const UINT chosen = theme_choice_ == ThemeChoice::kLight
                            ? IDM_VIEW_THEME_LIGHT
                            : theme_choice_ == ThemeChoice::kDark
                                  ? IDM_VIEW_THEME_DARK
                                  : IDM_VIEW_THEME_SYSTEM;
    CheckMenuRadioItem(menu_, IDM_VIEW_THEME_SYSTEM, IDM_VIEW_THEME_DARK,
                       chosen, MF_BYCOMMAND);
    ApplyMenuTheme(menu_, dark_);
    DrawMenuBar(window_);
    PaintMenuBarEdge();
  }

  UpdateStatus(status_text_);
  InvalidateRect(window_, nullptr, TRUE);
}

void MainWindow::Impl::SetTheme(ThemeChoice choice) {
  theme_choice_ = choice;
  SaveThemeChoice(choice);
  ApplyTheme();
}

bool MainWindow::Impl::DrawToolbar(LPNMTBCUSTOMDRAW draw, LRESULT* result) {
  if (!dark_ || draw == nullptr) return false;
  const Palette palette = PaletteFor(true);

  if (draw->nmcd.dwDrawStage == CDDS_PREPAINT) {
    FillRect(draw->nmcd.hdc, &draw->nmcd.rc, SurfaceBrush(true));
    *result = CDRF_NOTIFYITEMDRAW;
    return true;
  }
  if (draw->nmcd.dwDrawStage == CDDS_ITEMPREPAINT) {
    const UINT state = draw->nmcd.uItemState;
    if ((state & (CDIS_HOT | CDIS_SELECTED)) != 0) {
      HBRUSH brush = CreateSolidBrush((state & CDIS_SELECTED) != 0
                                          ? palette.pressed
                                          : palette.hot);
      FillRect(draw->nmcd.hdc, &draw->nmcd.rc, brush);
      DeleteObject(brush);
    }
    draw->clrText =
        (state & CDIS_DISABLED) != 0 ? palette.dim_text : palette.text;
    // TBCDRF_USECDCOLORS обязателен, и это главное здесь. Без него панель
    // при включённом оформлении рисует подпись не заданным цветом, а
    // цветом оформления, то есть почти чёрным: заданный цвет она просто
    // не спрашивает. Подписи оказываются чёрными на тёмной панели —
    // измерено, самая светлая точка подписи совпадала с фоном.
    *result = TBCDRF_NOEDGES | TBCDRF_NOBACKGROUND | TBCDRF_NOOFFSET |
              TBCDRF_USECDCOLORS;
    return true;
  }
  return false;
}

bool MainWindow::Impl::DrawListHeader(LPNMCUSTOMDRAW draw, LRESULT* result) {
  if (!dark_ || draw == nullptr) return false;
  const Palette palette = PaletteFor(true);

  if (draw->dwDrawStage == CDDS_PREPAINT) {
    // Полоса заголовков закрашивается целиком, а не по столбцам: за
    // последним столбцом остаётся пустое место, и его система рисует
    // своим цветом — белым прямоугольником поверх тёмного окна.
    FillRect(draw->hdc, &draw->rc, SurfaceBrush(true));
    *result = CDRF_NOTIFYITEMDRAW;
    return true;
  }
  if (draw->dwDrawStage != CDDS_ITEMPREPAINT) return false;

  const bool hot = (draw->uItemState & CDIS_HOT) != 0;
  HBRUSH brush = CreateSolidBrush(hot ? palette.hot : palette.surface);
  FillRect(draw->hdc, &draw->rc, brush);
  DeleteObject(brush);

  // Разделитель столбцов: без него заголовки сливаются в одну полосу.
  RECT separator = draw->rc;
  separator.left = separator.right - 1;
  HBRUSH line = CreateSolidBrush(palette.line);
  FillRect(draw->hdc, &separator, line);
  DeleteObject(line);

  wchar_t title[128] = {};
  HDITEMW column = {};
  column.mask = HDI_TEXT | HDI_FORMAT;
  column.pszText = title;
  column.cchTextMax = sizeof(title) / sizeof(title[0]) - 1;
  Header_GetItem(draw->hdr.hwndFrom, static_cast<int>(draw->dwItemSpec),
                 &column);

  RECT text = draw->rc;
  text.left += Scaled(6);
  text.right -= Scaled(6);
  SetBkMode(draw->hdc, TRANSPARENT);
  SetTextColor(draw->hdc, palette.text);

  UINT flags = DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS;
  if ((column.fmt & HDF_RIGHT) != 0) {
    flags |= DT_RIGHT;
  } else if ((column.fmt & HDF_CENTER) != 0) {
    flags |= DT_CENTER;
  }
  DrawTextW(draw->hdc, title, -1, &text, flags);

  *result = CDRF_SKIPDEFAULT;
  return true;
}

// Закрашивает черту под полосой меню цветом панелей.
void MainWindow::Impl::PaintMenuBarEdge() {
  if (!dark_ || window_ == nullptr) return;

  MENUBARINFO info = {};
  info.cbSize = sizeof(info);
  if (!GetMenuBarInfo(window_, OBJID_MENU, 0, &info)) return;

  RECT window = {};
  if (!GetWindowRect(window_, &window)) return;

  HDC context = GetWindowDC(window_);
  if (context == nullptr) return;

  // Координаты полосы система отдаёт экранные, а рисуем мы в своих.
  RECT line = {};
  line.left = info.rcBar.left - window.left;
  line.right = info.rcBar.right - window.left;
  line.top = info.rcBar.bottom - window.top;
  line.bottom = line.top + 1;
  FillRect(context, &line, SurfaceBrush(true));
  ReleaseDC(window_, context);
}

void MainWindow::Impl::DrawStatusPart(const DRAWITEMSTRUCT* draw) {
  if (draw == nullptr) return;
  const Palette palette = PaletteFor(dark_);

  FillRect(draw->hDC, &draw->rcItem, SurfaceBrush(dark_));
  SetBkMode(draw->hDC, TRANSPARENT);
  SetTextColor(draw->hDC, palette.text);

  HFONT previous = nullptr;
  if (font_ != nullptr) {
    previous = static_cast<HFONT>(SelectObject(draw->hDC, font_));
  }
  RECT text = draw->rcItem;
  text.left += Scaled(4);
  DrawTextW(draw->hDC, status_text_.c_str(), -1, &text,
            DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS);
  if (previous != nullptr) SelectObject(draw->hDC, previous);
}

LRESULT CALLBACK MainWindow::Impl::ListSubclass(HWND window, UINT message,
                                                WPARAM wparam, LPARAM lparam,
                                                UINT_PTR id, DWORD_PTR data) {
  (void)id;
  auto* self = reinterpret_cast<Impl*>(data);
  if (message == WM_NOTIFY && self != nullptr) {
    auto* notification = reinterpret_cast<LPNMHDR>(lparam);
    // Извещения об отрисовке заголовков приходят списку, а не окну:
    // полоса заголовков — его дочернее окно. Иначе их было бы не
    // перехватить.
    if (notification->code == NM_CUSTOMDRAW &&
        notification->hwndFrom == ListView_GetHeader(window)) {
      LRESULT result = CDRF_DODEFAULT;
      if (self->DrawListHeader(reinterpret_cast<LPNMCUSTOMDRAW>(lparam),
                               &result)) {
        return result;
      }
    }
  }
  return DefSubclassProc(window, message, wparam, lparam);
}

LRESULT CALLBACK MainWindow::Impl::HeaderSubclass(HWND window, UINT message,
                                                  WPARAM wparam,
                                                  LPARAM lparam, UINT_PTR id,
                                                  DWORD_PTR data) {
  (void)id;
  auto* self = reinterpret_cast<Impl*>(data);
  if (message == WM_PAINT && self != nullptr && self->dark_) {
    const LRESULT result = DefSubclassProc(window, message, wparam, lparam);

    // Место правее последнего столбца полоса заголовков рисует сама и
    // своим цветом: извещения об отрисовке приходят только на столбцы,
    // а это не столбец. Белый прямоугольник поверх тёмного окна —
    // именно он.
    RECT empty = {};
    GetClientRect(window, &empty);
    const int count = Header_GetItemCount(window);
    RECT last = {};
    if (count > 0 && Header_GetItemRect(window, count - 1, &last)) {
      empty.left = last.right;
    }
    if (empty.left < empty.right) {
      HDC context = GetDC(window);
      if (context != nullptr) {
        FillRect(context, &empty, SurfaceBrush(true));
        ReleaseDC(window, context);
      }
    }
    return result;
  }
  return DefSubclassProc(window, message, wparam, lparam);
}

LRESULT CALLBACK MainWindow::Impl::StatusSubclass(HWND window, UINT message,
                                                  WPARAM wparam,
                                                  LPARAM lparam, UINT_PTR id,
                                                  DWORD_PTR data) {
  (void)id;
  auto* self = reinterpret_cast<Impl*>(data);
  if (message == WM_ERASEBKGND && self != nullptr && self->dark_) {
    // Строка состояния стирает фон сама, системным цветом панелей.
    RECT client = {};
    GetClientRect(window, &client);
    FillRect(reinterpret_cast<HDC>(wparam), &client, SurfaceBrush(true));
    return 1;
  }
  return DefSubclassProc(window, message, wparam, lparam);
}

void MainWindow::Impl::ShowError(const std::wstring& text) {
  MessageBoxW(window_, text.c_str(), kAppTitle, MB_OK | MB_ICONWARNING);
}

// --------------------------------------------------------------------------
// Работа с архивом
// --------------------------------------------------------------------------

bool MainWindow::Impl::OpenArchive(const std::wstring& path,
                                   bool report_errors) {
  CloseArchive();

  auto source = win::OpenFileReader(path);
  if (!source.ok()) {
    if (report_errors) {
      ShowError(L"Не удалось открыть файл:\n" +
                win::Utf8ToWide(source.status().message()));
    }
    return false;
  }

  // Формат определяется по содержимому: расширение может не соответствовать.
  uint8_t probe[1024] = {};
  size_t probe_size = 0;
  {
    auto got = source.value()->Read(probe, sizeof(probe));
    if (got.ok()) probe_size = got.value();
    ZORCRATE_UNUSED_OK(source.value()->Seek(0));
  }

  // Источник пароля создаётся один раз и в основном потоке: он заводит
  // окно-посредник, через которое запрос попадает из потока распаковки сюда.
  if (password_ == nullptr) {
    password_ = std::make_unique<GuiPasswordProvider>(instance_);
  }

  OpenOptions options;
  options.password = password_.get();

  Result<ArchiveReaderPtr> opened =
      Fail(Error::kNotArchive, "формат не определён");

  packed::Method packed_method = packed::Method::kGzip;

  if (packed::LooksLikePacked(probe, probe_size, &packed_method)) {
    // Внутри gz и bz2 почти всегда tar, и читатель покажет его
    // содержимым, а не одним элементом.
    packed::PackedOpenOptions packed_options;
    packed_options.common = options;
    packed_options.archive_name = win::WideToUtf8(win::FileName(path));
    opened = packed::Open(source.value().get(), packed_method, packed_options);
  } else if (cab::LooksLikeCab(probe, probe_size)) {
    opened = cab::Open(source.value().get(), options);
  } else if (iso::LooksLikeIso(source.value().get())) {
    opened = iso::Open(source.value().get(), options);
#ifdef ZORCRATE_HAVE_UNRAR
  } else if (rar::LooksLikeRar(probe, probe_size)) {
    // RAR открывается по пути: распаковщик RARLAB работает с файлом сам.
    opened = rar::Open(win::WideToUtf8(path), options);
#endif
  } else if (sevenzip::LooksLikeSevenZip(probe, probe_size)) {
    opened = sevenzip::Open(source.value().get(), options);
  } else if (zip::LooksLikeZip(probe, probe_size)) {
    opened = zip::Open(source.value().get(), options);
  } else if (tar::LooksLikeTar(probe, probe_size)) {
    opened = tar::Open(source.value().get(), options);
  } else {
    opened = zip::Open(source.value().get(), options);
  }

  if (!opened.ok()) {
    // У архива с зашифрованным оглавлением пароль спрашивается уже при
    // открытии. Отказ от ввода — это отмена, а не поломка архива, и окно
    // с красным значком здесь только пугало бы.
    if (opened.status().code() == Error::kPasswordRequired) {
      ForgetPasswordIfRejected(opened.status());
      UpdateStatus(L"Архив не открыт: пароль не введён");
      return false;
    }
    if (opened.status().code() == Error::kWrongPassword) {
      ForgetPasswordIfRejected(opened.status());
      if (report_errors) {
        ShowError(L"Пароль не подошёл. Откройте архив ещё раз "
                  L"и введите пароль заново.");
      }
      return false;
    }
    if (report_errors) {
      ShowError(L"Не удалось прочитать архив:\n" +
                win::Utf8ToWide(opened.status().message()));
    }
    return false;
  }

  source_ = std::move(source.value());
  archive_ = std::move(opened.value());
  archive_path_ = path;
  current_directory_.clear();

  SetWindowTextW(window_,
                 (win::FileName(path) + L" — " + kAppTitle).c_str());
  RebuildRows();
  return true;
}

void MainWindow::Impl::CloseArchive() {
  archive_.reset();
  source_.reset();
  if (password_ != nullptr) password_->Forget();
  archive_path_.clear();
  current_directory_.clear();
  rows_.clear();
  ListView_SetItemCountEx(list_, 0, 0);
  SetWindowTextW(window_, kAppTitle);
  if (path_bar_ != nullptr) SetWindowTextW(path_bar_, L"");
  UpdateStatus(L"Архив не открыт");
}

// Собирает ряды для текущего каталога.
//
// В архиве пути хранятся целиком, а показывать нужно по одному уровню,
// поэтому имена разбираются и подкаталоги собираются на лету.
void MainWindow::Impl::RebuildRows() {
  rows_.clear();
  if (archive_ == nullptr) {
    ListView_SetItemCountEx(list_, 0, 0);
    return;
  }

  const std::string& prefix = current_directory_;
  std::set<std::string> subdirectories;
  uint64_t total_size = 0;
  size_t file_count = 0;

  for (size_t i = 0; i < archive_->EntryCount(); ++i) {
    const Entry& entry = archive_->EntryAt(i);

    // Отбираем то, что лежит в текущем каталоге.
    if (!prefix.empty()) {
      if (entry.path.size() <= prefix.size() + 1) continue;
      if (entry.path.compare(0, prefix.size(), prefix) != 0) continue;
      if (entry.path[prefix.size()] != '/') continue;
    }

    const std::string tail =
        prefix.empty() ? entry.path : entry.path.substr(prefix.size() + 1);
    if (tail.empty()) continue;

    const size_t slash = tail.find('/');
    if (slash != std::string::npos) {
      // Это вложенный путь: показываем только первый уровень как каталог.
      subdirectories.insert(tail.substr(0, slash));
      continue;
    }

    if (entry.is_dir()) {
      subdirectories.insert(tail);
      continue;
    }

    Row row;
    row.name = win::Utf8ToWide(tail);
    row.entry_index = i;
    row.size = entry.size;
    row.packed = entry.packed_size;
    row.modified = entry.modified ? FormatTimestamp(*entry.modified) : L"—";
    row.method = win::Utf8ToWide(entry.method);
    row.encrypted = entry.encrypted;
    rows_.push_back(std::move(row));

    total_size += entry.size;
    ++file_count;
  }

  // Каталоги идут первыми — так принято и так удобнее.
  std::vector<Row> directories;
  directories.reserve(subdirectories.size());
  for (const std::string& name : subdirectories) {
    Row row;
    row.name = win::Utf8ToWide(name);
    row.is_directory = true;
    directories.push_back(std::move(row));
  }

  std::sort(rows_.begin(), rows_.end(), [](const Row& a, const Row& b) {
    return CompareStringOrdinal(a.name.c_str(), -1, b.name.c_str(), -1,
                                TRUE) == CSTR_LESS_THAN;
  });

  rows_.insert(rows_.begin(), directories.begin(), directories.end());

  ListView_SetItemCountEx(list_, static_cast<int>(rows_.size()),
                          LVSICF_NOSCROLL);
  InvalidateRect(list_, nullptr, TRUE);

  // Где мы находимся: имя архива и путь внутри него.
  std::wstring location;
  if (!archive_path_.empty()) {
    location = win::FileName(archive_path_);
    if (!prefix.empty()) location += L"\\" + win::Utf8ToWide(prefix);
  }
  SetWindowTextW(path_bar_, location.c_str());

  std::wstring status = L"Файлов: " + std::to_wstring(file_count);
  if (!subdirectories.empty()) {
    status += L", каталогов: " + std::to_wstring(subdirectories.size());
  }
  status += L", размер: " + FormatSize(total_size);
  if (!prefix.empty()) {
    status += L"      /" + win::Utf8ToWide(prefix);
  }
  UpdateStatus(status);
}

void MainWindow::Impl::NavigateTo(const std::string& directory) {
  current_directory_ =
      current_directory_.empty() ? directory
                                 : current_directory_ + "/" + directory;
  RebuildRows();
}

void MainWindow::Impl::NavigateUp() {
  if (current_directory_.empty()) return;
  const size_t slash = current_directory_.find_last_of('/');
  current_directory_ = slash == std::string::npos
                           ? std::string()
                           : current_directory_.substr(0, slash);
  RebuildRows();
}

// --------------------------------------------------------------------------
// Обработка событий списка
// --------------------------------------------------------------------------

void MainWindow::Impl::OnGetDisplayInfo(NMLVDISPINFOW* info) {
  const size_t index = static_cast<size_t>(info->item.iItem);
  if (index >= rows_.size()) return;

  const Row& row = rows_[index];
  if ((info->item.mask & LVIF_TEXT) == 0) return;

  // Текст отдаётся указателем на свою память: список его только читает.
  static std::wstring text;

  switch (info->item.iSubItem) {
    case kColumnName:
      text = row.is_directory ? L"[" + row.name + L"]" : row.name;
      if (row.encrypted) text += L"  🔒";
      break;
    case kColumnSize:
      text = row.is_directory ? L"" : FormatSize(row.size);
      break;
    case kColumnPacked:
      text = row.is_directory ? L"" : FormatSize(row.packed);
      break;
    case kColumnModified:
      text = row.is_directory ? L"" : row.modified;
      break;
    case kColumnMethod:
      text = row.is_directory ? L"" : row.method;
      break;
    default:
      text.clear();
      break;
  }
  info->item.pszText = const_cast<wchar_t*>(text.c_str());
}

void MainWindow::Impl::OnDoubleClick() {
  const int selected = ListView_GetNextItem(list_, -1, LVNI_SELECTED);
  if (selected < 0) return;

  const size_t index = static_cast<size_t>(selected);
  if (index >= rows_.size()) return;

  if (rows_[index].is_directory) {
    NavigateTo(win::WideToUtf8(rows_[index].name));
  }
}

void MainWindow::Impl::OnListNotify(LPNMHDR header) {
  if (header == nullptr || header->idFrom != IDC_FILE_LIST) return;

  switch (header->code) {
    case LVN_GETDISPINFOW:
      OnGetDisplayInfo(reinterpret_cast<NMLVDISPINFOW*>(header));
      break;
    case NM_DBLCLK:
      OnDoubleClick();
      break;
    default:
      break;
  }
}

// --------------------------------------------------------------------------
// Команды меню
// --------------------------------------------------------------------------

void MainWindow::Impl::ExtractSelected(bool ask_destination) {
  if (archive_ == nullptr) return;

  std::wstring destination = win::ParentDirectory(archive_path_);
  if (ask_destination &&
      !AskForDirectory(window_, L"Куда распаковать", &destination)) {
    return;
  }
  ExtractTo(destination);
}

// Распаковка в заданный каталог. Выделенное в списке — или весь архив,
// если не выделено ничего: так же работает и запуск из меню Проводника,
// где никакого списка нет.
void MainWindow::Impl::ExtractTo(const std::wstring& destination) {
  if (archive_ == nullptr) return;

  if (!win::CreateDirectories(destination)) {
    ShowError(L"Не удалось создать папку:\n" + destination);
    return;
  }

  // Что распаковывать: выделенное либо весь архив.
  std::vector<size_t> indices;
  int selected = -1;
  while ((selected = ListView_GetNextItem(list_, selected, LVNI_SELECTED)) >=
         0) {
    const size_t index = static_cast<size_t>(selected);
    if (index < rows_.size() && !rows_[index].is_directory) {
      indices.push_back(rows_[index].entry_index);
    }
  }

  win::ExtractToDiskOptions options;
  options.target_directory = destination;
  options.overwrite = win::OverwritePolicy::kRename;

  win::DiskSink sink(options);

  // Приёмник сообщает ход выполнения в объект, который читает окно.
  // Делать это напрямую нельзя: распаковка идёт в другом потоке.
  struct Bridge {
    ProgressReport* report;
  };
  Bridge bridge{nullptr};

  ArchiveReader* reader = archive_.get();
  const uint64_t total = reader->TotalUnpackedSize(indices);

  const Status status = RunWithProgress(
      window_, instance_, L"Распаковка",
      [&](ProgressReport* report) -> Status {
        bridge.report = report;
        report->SetTotal(total);

        sink.SetProgressReporter(
            [](void* raw, const Entry& entry, uint64_t done, uint64_t) {
              auto* bridge = static_cast<Bridge*>(raw);
              bridge->report->SetDone(done);
              if (!entry.path.empty()) {
                bridge->report->SetCurrentItem(entry.path);
              }
              return !bridge->report->IsCancelled();
            },
            &bridge);

        return reader->Extract(indices, &sink);
      });

  const win::ExtractReport& report = sink.report();
  ForgetPasswordIfRejected(status);

  if (status.code() == Error::kCancelled ||
      status.code() == Error::kPasswordRequired) {
    // Отказ от ввода пароля — это тоже отмена, а не ошибка: окно с красным
    // значком здесь только пугало бы.
    UpdateStatus(L"Распаковка отменена. Готово файлов: " +
                 std::to_wstring(report.files_written));
    return;
  }

  if (status.code() == Error::kWrongPassword) {
    ShowError(L"Пароль не подошёл. Попробуйте распаковать ещё раз "
              L"и введите пароль заново.");
    return;
  }

  if (!status.ok()) {
    ShowError(L"Распаковка прервана:\n" + win::Utf8ToWide(status.message()));
    return;
  }

  std::wstring message = L"Распаковано файлов: " +
                         std::to_wstring(report.files_written) +
                         L"\nОбъём: " + FormatSize(report.bytes_written) +
                         L"\n\nКуда: " + destination;
  if (!report.adjusted_paths.empty()) {
    message += L"\n\nИзменено имён: " +
               std::to_wstring(report.adjusted_paths.size()) +
               L" (небезопасные пути)";
  }
  if (interactive_) {
    MessageBoxW(window_, message.c_str(), kAppTitle,
                MB_OK | MB_ICONINFORMATION);
  }
}

// Папка для «Извлечь в «имя»»: рядом с архивом и с его именем без
// расширения. То же имя показывает и пункт меню Проводника.
static std::wstring ExtractionFolder(const std::wstring& archive) {
  std::wstring name = win::FileName(archive);
  const size_t dot = name.find_last_of(L'.');
  if (dot != std::wstring::npos && dot > 0) name = name.substr(0, dot);
  return win::JoinPath(win::ParentDirectory(archive), name);
}

// Выбран ли формат 7z: судим по расширению имени, как это делает и
// консольная программа, и сам 7-Zip.
// Сравнение окончания имени без учёта регистра: «архив.TAR.GZ» — тоже
// tar.gz.
static bool EndsWithIgnoringCase(const std::wstring& text,
                                 const std::wstring& suffix) {
  if (text.size() < suffix.size()) return false;
  const size_t offset = text.size() - suffix.size();
  for (size_t i = 0; i < suffix.size(); ++i) {
    wchar_t left = text[offset + i];
    wchar_t right = suffix[i];
    if (left >= L'A' && left <= L'Z') left = static_cast<wchar_t>(left + 32);
    if (right >= L'A' && right <= L'Z') right = static_cast<wchar_t>(right + 32);
    if (left != right) return false;
  }
  return true;
}

static bool EndsWith7z(const std::wstring& path) {
  if (path.size() < 3) return false;
  const wchar_t* tail = path.c_str() + path.size() - 3;
  return tail[0] == L'.' && tail[1] == L'7' &&
         (tail[2] == L'z' || tail[2] == L'Z');
}

// Собирает всё, что нужно положить в архив, и создаёт его.
void MainWindow::Impl::CreateArchive(const std::vector<std::wstring>& sources) {
  if (sources.empty()) return;

  CreateArchiveRequest request;
  if (!ShowCreateArchiveDialog(window_, instance_, sources, &request)) return;
  CreateArchiveWith(sources, request);
}

// Создание архива по готовому решению. Отдельно от диалога потому, что
// из меню Проводника «Добавить в «фото.zip»» диалога нет вовсе.
void MainWindow::Impl::CreateArchiveWith(
    const std::vector<std::wstring>& sources,
    const CreateArchiveRequest& request) {
  if (sources.empty()) return;

  auto output = win::CreateSeekableFileWriter(request.archive_path);
  if (!output.ok()) {
    ShowError(L"Не удалось создать файл архива:\n" +
              win::Utf8ToWide(output.status().message()));
    return;
  }

  // Формат — по расширению имени, которое выбрал человек.
  const bool make_seven = EndsWith7z(request.archive_path);
  const bool make_tgz =
      EndsWithIgnoringCase(request.archive_path, L".tar.gz") ||
      EndsWithIgnoringCase(request.archive_path, L".tgz");
  const bool make_tar =
      make_tgz || EndsWithIgnoringCase(request.archive_path, L".tar");

  // Шифрование есть только в zip. Создать незашифрованный архив в ответ
  // на введённый пароль недопустимо: человек считал бы данные
  // защищёнными.
  if ((make_seven || make_tar) && !request.password.empty()) {
    ShowError(make_tar
                  ? L"В формате tar шифрования нет вовсе.\n\n"
                    L"Для защищённого архива выберите имя с расширением .zip."
                  : L"Шифрование при создании архивов 7z пока не "
                    L"поддержано.\n\n"
                    L"Для защищённого архива выберите имя с расширением "
                    L".zip.");
    return;
  }

  // tar пишется строго вперёд, поэтому для tar.gz между ним и файлом
  // ставится сжимающий поток: без временного файла и без удержания
  // архива в памяти.
  std::unique_ptr<DeflatingWriter> gzip;
  Writer* sink = output.value().get();
  if (make_tgz) {
    DeflateOptions gzip_options;
    gzip_options.level = request.level;
    gzip_options.wrapper = DeflateWrapper::kGzip;
    gzip = std::make_unique<DeflatingWriter>(sink, gzip_options);
    sink = gzip.get();
  }

  ArchiveWriterPtr writer;
  if (make_tar) {
    auto created = tar::Create(sink, tar::WriteOptions());
    if (!created.ok()) {
      ShowError(L"Не удалось начать запись архива:\n" +
                win::Utf8ToWide(created.status().message()));
      return;
    }
    writer = std::move(created.value());
  } else if (make_seven) {
    sevenzip::WriteOptions options;
    options.level = request.level;
    auto created = sevenzip::SevenZipWriter::Create(output.value().get(),
                                                    options);
    if (!created.ok()) {
      ShowError(L"Не удалось начать запись архива:\n" +
                win::Utf8ToWide(created.status().message()));
      return;
    }
    writer = std::move(created.value());
  } else {
    zip::WriteOptions options;
    options.level = request.level;
    if (!request.password.empty()) {
      options.password = win::WideToUtf8(request.password);
      options.aes_strength = request.aes_bits == 128
                                 ? zip::AesStrength::kAes128
                                 : (request.aes_bits == 192
                                        ? zip::AesStrength::kAes192
                                        : zip::AesStrength::kAes256);
    }
    auto created = zip::ZipWriter::Create(output.value().get(), options);
    if (!created.ok()) {
      ShowError(L"Не удалось начать запись архива:\n" +
                win::Utf8ToWide(created.status().message()));
      return;
    }
    writer = std::move(created.value());
  }

  // Что именно добавляем: для каталога — всё его содержимое.
  struct Item {
    std::wstring disk_path;
    std::string archive_path;
    bool is_directory = false;
  };
  std::vector<Item> items;

  for (const std::wstring& source : sources) {
    auto info = win::QueryFileInfo(source);
    if (!info.ok()) continue;

    const std::wstring base = win::FileName(source);
    const std::wstring parent = win::ParentDirectory(
        win::ToAbsolutePath(source));

    // Путь внутри архива отсчитывается от родительского каталога, чтобы
    // при распаковке получилось то же дерево.
    const auto relative_of = [&parent](const std::wstring& full) {
      std::wstring relative = full;
      if (relative.size() > parent.size() &&
          relative.compare(0, parent.size(), parent) == 0) {
        relative = relative.substr(parent.size());
      }
      while (!relative.empty() &&
             (relative.front() == L'\\' || relative.front() == L'/')) {
        relative.erase(0, 1);
      }
      std::replace(relative.begin(), relative.end(), L'\\', L'/');
      return win::WideToUtf8(relative);
    };

    if (!info.value().is_directory) {
      items.push_back({source, win::WideToUtf8(base), false});
      continue;
    }

    items.push_back({source, win::WideToUtf8(base), true});
    auto tree = win::ListDirectoryRecursive(source);
    if (!tree.ok()) continue;
    for (const win::FileInfo& entry : tree.value()) {
      items.push_back({entry.full_path,
                       relative_of(win::ToAbsolutePath(entry.full_path)),
                       entry.is_directory});
    }
  }

  // Общий объём для показа хода выполнения: считается заранее, чтобы
  // полоса двигалась равномерно, а не рывками по числу файлов.
  uint64_t planned_bytes = 0;
  for (const Item& item : items) {
    if (item.is_directory) continue;
    auto info = win::QueryFileInfo(item.disk_path);
    if (info.ok()) planned_bytes += info.value().size;
  }

  size_t added = 0;
  uint64_t total_bytes = 0;
  std::wstring failure;
  bool cancelled = false;

  const Status run_status = RunWithProgress(
      window_, instance_, L"Создание архива",
      [&](ProgressReport* report) -> Status {
        report->SetTotal(planned_bytes);
        uint64_t done = 0;

        for (const Item& item : items) {
          if (report->IsCancelled()) {
            cancelled = true;
            return Fail(Error::kCancelled, "операция отменена");
          }

          report->SetCurrentItem(item.archive_path);

          EntryRequest entry;
          entry.path = item.archive_path;

          auto info = win::QueryFileInfo(item.disk_path);
          if (info.ok()) {
            if (info.value().has_modified) entry.modified = info.value().modified;
            entry.windows_attributes = info.value().attributes;
            // tar пишет размер в заголовок перед данными: узнать его
            // потом уже нельзя.
            if (!info.value().is_directory) entry.size = info.value().size;
          }

          Status status = Status::Ok();
          if (item.is_directory) {
            entry.kind = EntryKind::kDirectory;
            status = writer->AddDirectory(entry);
          } else {
            auto content = win::OpenFileReader(item.disk_path);
            if (!content.ok()) continue;   // файл мог исчезнуть или быть занят

            // Ход выполнения отсчитывается по мере чтения, а не по числу
            // готовых файлов: иначе на одном большом файле полоса стояла бы
            // на месте от начала до конца работы.
            class CountingReader : public Reader {
             public:
              CountingReader(Reader* source, ProgressReport* report,
                             uint64_t* done)
                  : source_(source), report_(report), done_(done) {}

              Result<size_t> Read(void* buffer, size_t size) override {
                if (report_->IsCancelled()) {
                  return Fail(Error::kCancelled, "операция отменена");
                }
                Result<size_t> got = source_->Read(buffer, size);
                if (got.ok()) {
                  *done_ += got.value();
                  report_->SetDone(*done_);
                }
                return got;
              }

             private:
              Reader* source_;
              ProgressReport* report_;
              uint64_t* done_;
            };

            const uint64_t size = info.ok() ? info.value().size : 0;
            total_bytes += size;

            CountingReader counting(content.value().get(), report, &done);
            status = writer->AddFile(entry, &counting);
          }

          if (!status.ok()) {
            failure = win::Utf8ToWide(status.message());
            return status;
          }
          ++added;
        }
        return Status::Ok();
      });

  (void)run_status;

  if (failure.empty() && !cancelled) {
    const Status status = writer->Finish();
    if (!status.ok()) failure = win::Utf8ToWide(status.message());
  }

  // Сжимающий поток закрывается после архива: в его концовке лежат
  // контрольная сумма и размер распакованных данных.
  if (failure.empty() && !cancelled && gzip != nullptr) {
    const Status status = gzip->Finish();
    if (!status.ok()) failure = win::Utf8ToWide(status.message());
  }

  // Порядок важен: писатель держит указатель на поток, поэтому сначала
  // освобождается он, затем сжатие, и только потом закрывается файл.
  writer.reset();
  gzip.reset();
  output.value().reset();

  if (cancelled) {
    // Недописанный архив оставлять нельзя: он выглядит как готовый,
    // но часть файлов в нём отсутствует.
    DeleteFileW(win::ToExtendedPath(request.archive_path).c_str());
    UpdateStatus(L"Создание архива отменено");
    return;
  }

  if (!failure.empty()) {
    ShowError(L"Не удалось создать архив:\n" + failure);
    return;
  }

  auto archive_info = win::QueryFileInfo(request.archive_path);
  std::wstring message = L"Архив создан.\n\nЭлементов: " +
                         std::to_wstring(added);
  if (archive_info.ok()) {
    message += L"\nРазмер: " + FormatSize(archive_info.value().size);
    if (total_bytes != 0 && archive_info.value().size < total_bytes) {
      const unsigned percent = static_cast<unsigned>(
          archive_info.value().size * 100 / total_bytes);
      message += L" (" + std::to_wstring(percent) + L"% от исходных " +
                 FormatSize(total_bytes) + L")";
    }
  }
  if (!request.password.empty()) {
    message += L"\nЗашифрован AES-" + std::to_wstring(request.aes_bits);
  }
  message += L"\n\n" + request.archive_path;

  // Запущенной из меню Проводника спрашивать некого: окна не видно, а
  // вопрос всё равно ждал бы ответа — программа просто повисла бы.
  if (!interactive_) {
    UpdateStatus(message);
    return;
  }

  if (MessageBoxW(window_, (message + L"\n\nОткрыть его?").c_str(), kAppTitle,
                  MB_YESNO | MB_ICONINFORMATION) == IDYES) {
    OpenArchive(request.archive_path);
  }
}

void MainWindow::Impl::CreateFromFolder() {
  std::wstring folder;
  if (!AskForDirectory(window_, L"Какую папку поместить в архив", &folder)) {
    return;
  }
  CreateArchive({folder});
}

void MainWindow::Impl::CreateFromFiles() {
  // Выбор нескольких файлов: система возвращает каталог и имена через
  // нулевые байты, поэтому буфер нужен с запасом.
  std::vector<wchar_t> buffer(64 * 1024, L'\0');

  OPENFILENAMEW dialog = {};
  dialog.lStructSize = sizeof(dialog);
  dialog.hwndOwner = window_;
  dialog.lpstrFilter = L"Все файлы\0*.*\0";
  dialog.lpstrFile = buffer.data();
  dialog.nMaxFile = static_cast<DWORD>(buffer.size());
  dialog.lpstrTitle = L"Какие файлы поместить в архив";
  dialog.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST |
                 OFN_ALLOWMULTISELECT | OFN_EXPLORER;

  if (!GetOpenFileNameW(&dialog)) return;

  std::vector<std::wstring> sources;

  // При выборе одного файла возвращается целый путь, при выборе нескольких —
  // каталог, затем имена, разделённые нулями.
  const std::wstring first = buffer.data();
  const wchar_t* next = buffer.data() + first.size() + 1;

  if (*next == L'\0') {
    sources.push_back(first);
  } else {
    while (*next != L'\0') {
      const std::wstring name = next;
      sources.push_back(win::JoinPath(first, name));
      next += name.size() + 1;
    }
  }

  CreateArchive(sources);
}

void MainWindow::Impl::TestArchive() {
  if (archive_ == nullptr) return;

  const Status status = archive_->Test({}, nullptr);
  ForgetPasswordIfRejected(status);

  if (status.ok()) {
    MessageBoxW(window_,
                (L"Проверено элементов: " +
                 std::to_wstring(archive_->EntryCount()) +
                 L"\nПовреждений не найдено.")
                    .c_str(),
                kAppTitle, MB_OK | MB_ICONINFORMATION);
    return;
  }

  if (status.code() == Error::kPasswordRequired) {
    UpdateStatus(L"Проверка отменена: пароль не введён");
    return;
  }

  if (status.code() == Error::kWrongPassword) {
    ShowError(L"Пароль не подошёл. Проверьте архив ещё раз "
              L"и введите пароль заново.");
    return;
  }

  ShowError(L"Архив повреждён:\n" + win::Utf8ToWide(status.message()));
}

// Пароль не подошёл или его не дали: забываем запомненный, иначе следующая
// попытка молча повторила бы тот же неверный пароль, и человек не понял бы,
// почему окно ввода больше не появляется.
void MainWindow::Impl::ForgetPasswordIfRejected(const Status& status) {
  if (password_ == nullptr) return;
  if (status.code() == Error::kWrongPassword ||
      status.code() == Error::kPasswordRequired) {
    password_->Forget();
  }
}

void MainWindow::Impl::OnCommand(int id) {
  switch (id) {
    case IDM_FILE_OPEN: {
      wchar_t path[MAX_PATH] = {};
      OPENFILENAMEW dialog = {};
      dialog.lStructSize = sizeof(dialog);
      dialog.hwndOwner = window_;
      dialog.lpstrFilter =
          L"Архивы\0*.zip;*.7z;*.rar;*.tar;*.iso;*.cab;*.jar;*.gz;*.tgz;"
          L"*.bz2;*.tbz2\0"
          L"Все файлы\0*.*\0";
      dialog.lpstrFile = path;
      dialog.nMaxFile = MAX_PATH;
      dialog.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST;
      if (GetOpenFileNameW(&dialog)) OpenArchive(path);
      break;
    }

    case IDM_FILE_CREATE_FOLDER:
      CreateFromFolder();
      break;

    case IDM_FILE_CREATE_FILES:
      CreateFromFiles();
      break;

    case IDM_FILE_CLOSE:
      CloseArchive();
      break;

    case IDM_FILE_EXIT:
      DestroyWindow(window_);
      break;

    case IDM_ACTION_EXTRACT:
      ExtractSelected(false);
      break;

    case IDM_ACTION_EXTRACT_TO:
      ExtractSelected(true);
      break;

    case IDM_ACTION_TEST:
      TestArchive();
      break;

    case IDM_VIEW_UP:
      NavigateUp();
      break;

    case IDM_VIEW_THEME_SYSTEM:
      SetTheme(ThemeChoice::kSystem);
      break;

    case IDM_VIEW_THEME_LIGHT:
      SetTheme(ThemeChoice::kLight);
      break;

    case IDM_VIEW_THEME_DARK:
      SetTheme(ThemeChoice::kDark);
      break;

    case IDM_TOOLS_ASSOC:
      ShowAssociationsDialog(window_, instance_);
      break;

    case IDM_HELP_ABOUT: {
      const std::wstring about =
          L"Zorcrate " + std::wstring(zorcrate::kZorcrateVersionWide) +
          L"\n\nПростой бесплатный архиватор.\n"
          L"Читает zip, 7z, rar, tar, iso, cab, gz и bz2;\n"
          L"создаёт zip, 7z, tar и tar.gz.";
      MessageBoxW(window_, about.c_str(), kAppTitle,
                  MB_OK | MB_ICONINFORMATION);
      break;
    }

    default:
      break;
  }
}

// --------------------------------------------------------------------------

// Действие, заданное при запуске: приходит из контекстного меню
// Проводника. Окно при этом не показано, и видно только ход работы.
void MainWindow::Impl::RunStartupAction(const StartupRequest& request) {
  switch (request.action) {
    case StartupAction::kOpen:
      return;

    case StartupAction::kCreate:
      CreateArchive(request.sources);
      return;

    case StartupAction::kCreateZip: {
      CreateArchiveRequest create;
      create.archive_path = SuggestArchiveName(request.sources);
      CreateArchiveWith(request.sources, create);
      return;
    }

    default:
      break;
  }

  if (request.archive.empty()) return;
  if (!OpenArchive(request.archive)) return;

  switch (request.action) {
    case StartupAction::kExtractAsk:
      ExtractSelected(true);
      break;
    case StartupAction::kExtractHere:
      ExtractTo(win::ParentDirectory(archive_path_));
      break;
    case StartupAction::kExtractTo:
      ExtractTo(ExtractionFolder(archive_path_));
      break;
    case StartupAction::kTest:
      TestArchive();
      break;
    default:
      break;
  }
}

bool MainWindow::Impl::Create(HINSTANCE instance, int show_command,
                              const StartupRequest& request) {
  instance_ = instance;

  INITCOMMONCONTROLSEX controls = {};
  controls.dwSize = sizeof(controls);
  controls.dwICC = ICC_LISTVIEW_CLASSES | ICC_BAR_CLASSES;
  InitCommonControlsEx(&controls);

  WNDCLASSEXW window_class = {};
  window_class.cbSize = sizeof(window_class);
  window_class.style = CS_HREDRAW | CS_VREDRAW;
  window_class.lpfnWndProc = WindowProc;
  window_class.hInstance = instance;
  window_class.hCursor = LoadCursorW(nullptr, IDC_ARROW);
  window_class.hbrBackground =
      reinterpret_cast<HBRUSH>(COLOR_WINDOW + 1);
  window_class.lpszClassName = kWindowClass;
  // Значок окна и панели задач. Задать его обязательно: значок в
  // ресурсах файла сам сюда не попадает — без этих двух строк окно
  // получает стандартный системный, тот самый безликий прямоугольник.
  // Крупный и мелкий загружаются порознь: система умеет уменьшить
  // крупный сама, но рисунок, выверенный под 16 точек, лежит в файле
  // готовым, и незачем портить его растягиванием.
  window_class.hIcon = static_cast<HICON>(LoadImageW(
      instance, MAKEINTRESOURCEW(IDI_ZORCRATE), IMAGE_ICON,
      GetSystemMetrics(SM_CXICON), GetSystemMetrics(SM_CYICON),
      LR_DEFAULTCOLOR));
  window_class.hIconSm = static_cast<HICON>(LoadImageW(
      instance, MAKEINTRESOURCEW(IDI_ZORCRATE), IMAGE_ICON,
      GetSystemMetrics(SM_CXSMICON), GetSystemMetrics(SM_CYSMICON),
      LR_DEFAULTCOLOR));
  if (window_class.hIcon == nullptr) {
    window_class.hIcon = LoadIconW(nullptr, IDI_APPLICATION);
  }

  if (RegisterClassExW(&window_class) == 0) return false;

  // Меню собирается кодом: отдельный файл ресурсов ради шести пунктов
  // усложнил бы сборку без пользы.
  HMENU menu = CreateMenu();

  HMENU file_menu = CreatePopupMenu();
  AppendMenuW(file_menu, MF_STRING, IDM_FILE_OPEN, L"&Открыть архив...\tCtrl+O");
  AppendMenuW(file_menu, MF_SEPARATOR, 0, nullptr);
  AppendMenuW(file_menu, MF_STRING, IDM_FILE_CREATE_FILES,
              L"Создать архив из &файлов...");
  AppendMenuW(file_menu, MF_STRING, IDM_FILE_CREATE_FOLDER,
              L"Создать архив из &папки...");
  AppendMenuW(file_menu, MF_SEPARATOR, 0, nullptr);
  AppendMenuW(file_menu, MF_STRING, IDM_FILE_CLOSE, L"&Закрыть архив");
  AppendMenuW(file_menu, MF_SEPARATOR, 0, nullptr);
  AppendMenuW(file_menu, MF_STRING, IDM_FILE_EXIT, L"В&ыход");
  AppendMenuW(menu, MF_POPUP, reinterpret_cast<UINT_PTR>(file_menu),
              L"&Файл");

  HMENU action_menu = CreatePopupMenu();
  AppendMenuW(action_menu, MF_STRING, IDM_ACTION_EXTRACT,
              L"&Распаковать рядом с архивом");
  AppendMenuW(action_menu, MF_STRING, IDM_ACTION_EXTRACT_TO,
              L"Распаковать &в...");
  AppendMenuW(action_menu, MF_SEPARATOR, 0, nullptr);
  AppendMenuW(action_menu, MF_STRING, IDM_ACTION_TEST,
              L"&Проверить целостность");
  AppendMenuW(menu, MF_POPUP, reinterpret_cast<UINT_PTR>(action_menu),
              L"&Действия");

  HMENU view_menu = CreatePopupMenu();
  AppendMenuW(view_menu, MF_STRING, IDM_VIEW_UP, L"На уровень &вверх\tBackspace");
  AppendMenuW(view_menu, MF_SEPARATOR, 0, nullptr);
  AppendMenuW(view_menu, MF_STRING, IDM_VIEW_THEME_SYSTEM,
              L"Оформление: как в &системе");
  AppendMenuW(view_menu, MF_STRING, IDM_VIEW_THEME_LIGHT,
              L"Оформление: с&ветлое");
  AppendMenuW(view_menu, MF_STRING, IDM_VIEW_THEME_DARK,
              L"Оформление: &тёмное");
  AppendMenuW(menu, MF_POPUP, reinterpret_cast<UINT_PTR>(view_menu),
              L"&Вид");

  HMENU tools_menu = CreatePopupMenu();
  AppendMenuW(tools_menu, MF_STRING, IDM_TOOLS_ASSOC,
              L"&Связать форматы с Zorcrate...");
  AppendMenuW(menu, MF_POPUP, reinterpret_cast<UINT_PTR>(tools_menu),
              L"С&ервис");

  HMENU help_menu = CreatePopupMenu();
  AppendMenuW(help_menu, MF_STRING, IDM_HELP_ABOUT, L"&О программе");
  AppendMenuW(menu, MF_POPUP, reinterpret_cast<UINT_PTR>(help_menu),
              L"&Справка");

  menu_ = menu;

  window_ = CreateWindowExW(
      WS_EX_ACCEPTFILES, kWindowClass, kAppTitle, WS_OVERLAPPEDWINDOW,
      CW_USEDEFAULT, CW_USEDEFAULT, 900, 600, nullptr, menu, instance, this);

  if (window_ == nullptr) return false;

  // Оформление применяется после создания окна: до него нет ни рамки,
  // которую красит DWM, ни элементов.
  theme_choice_ = LoadThemeChoice();
  ApplyTheme();

  // Размер при создании задан в точках базового масштаба: на каком
  // экране окажется окно, до его создания неизвестно. Теперь известно.
  if (dpi_ != kBaseDpi) {
    SetWindowPos(window_, nullptr, 0, 0, Scaled(900), Scaled(600),
                 SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
  }

  // Окно показывается только при обычном запуске. Для действий из меню
  // Проводника оно нужно лишь как хозяин окон хода работы: показывать
  // пустой список файлов, пока идёт распаковка, незачем.
  if (request.action != StartupAction::kOpen) {
    interactive_ = false;
    RunStartupAction(request);
    PostMessageW(window_, WM_CLOSE, 0, 0);
    return true;
  }

  ShowWindow(window_, show_command);
  UpdateWindow(window_);

  if (!request.archive.empty()) {
    // Переданный путь может быть и архивом, и тем, что нужно в архив
    // положить: так программа работает при перетаскивании на ярлык и при
    // открытии файла из Проводника.
    auto info = win::QueryFileInfo(request.archive);
    const bool is_directory = info.ok() && info.value().is_directory;

    if (is_directory || !OpenArchive(request.archive, false)) {
      CreateArchive({request.archive});
    }
  }
  return true;
}

int MainWindow::Impl::RunMessageLoop() {
  MSG message = {};
  while (GetMessageW(&message, nullptr, 0, 0) > 0) {
    // Backspace поднимает на уровень вверх, как в проводнике.
    if (message.message == WM_KEYDOWN && message.wParam == VK_BACK) {
      NavigateUp();
      continue;
    }
    TranslateMessage(&message);
    DispatchMessageW(&message);
  }
  return static_cast<int>(message.wParam);
}

// --------------------------------------------------------------------------

MainWindow::MainWindow() : impl_(std::make_unique<Impl>()) {}
MainWindow::~MainWindow() = default;

bool MainWindow::Create(HINSTANCE instance, int show_command,
                        const StartupRequest& request) {
  return impl_->Create(instance, show_command, request);
}

int MainWindow::RunMessageLoop() { return impl_->RunMessageLoop(); }

}  // namespace zorcrate::gui
