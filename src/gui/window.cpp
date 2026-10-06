#include "window.h"

#include <commctrl.h>
#include <commdlg.h>
#include <shellapi.h>
#include <shlobj.h>

#include <algorithm>
#include <map>
#include <set>

#include "platform/win/disk_sink.h"
#include "platform/win/fs.h"
#include "resource.h"
#include "zor/archive/dos_time.h"
#include "zor/format/tar/tar_reader.h"
#include "zor/format/zip/zip_reader.h"

namespace zor::gui {
namespace {

constexpr wchar_t kWindowClass[] = L"ZorMainWindow";
constexpr wchar_t kAppTitle[] = L"Zor";

// Столбцы списка файлов.
enum Column {
  kColumnName = 0,
  kColumnSize,
  kColumnPacked,
  kColumnModified,
  kColumnMethod,
  kColumnCount,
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
              const std::wstring& archive_path);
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

  void CreateChildren();
  void LayoutChildren();
  void OnCommand(int id);
  void OnListNotify(LPNMHDR header);
  void OnGetDisplayInfo(NMLVDISPINFOW* info);
  void OnDoubleClick();

  bool OpenArchive(const std::wstring& path);
  void CloseArchive();
  void RebuildRows();
  void NavigateTo(const std::string& directory);
  void NavigateUp();
  void ExtractSelected(bool ask_destination);
  void TestArchive();
  void UpdateStatus(const std::wstring& text);
  void ShowError(const std::wstring& text);

  HINSTANCE instance_ = nullptr;
  HWND window_ = nullptr;
  HWND list_ = nullptr;
  HWND status_ = nullptr;

  std::wstring archive_path_;
  SeekableReaderPtr source_;
  ArchiveReaderPtr archive_;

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

    case WM_NOTIFY:
      OnListNotify(reinterpret_cast<LPNMHDR>(lparam));
      return 0;

    case WM_DROPFILES: {
      // Перетаскивание архива в окно открывает его.
      auto drop = reinterpret_cast<HDROP>(wparam);
      wchar_t path[MAX_PATH] = {};
      if (DragQueryFileW(drop, 0, path, MAX_PATH) != 0) {
        OpenArchive(path);
      }
      DragFinish(drop);
      return 0;
    }

    case WM_DESTROY:
      PostQuitMessage(0);
      return 0;

    default:
      break;
  }
  return DefWindowProcW(window_, message, wparam, lparam);
}

void MainWindow::Impl::CreateChildren() {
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

  const struct {
    const wchar_t* title;
    int width;
    int format;
  } columns[kColumnCount] = {
      {L"Имя", 320, LVCFMT_LEFT},
      {L"Размер", 100, LVCFMT_RIGHT},
      {L"Сжат", 100, LVCFMT_RIGHT},
      {L"Изменён", 130, LVCFMT_LEFT},
      {L"Метод", 140, LVCFMT_LEFT},
  };

  for (int i = 0; i < kColumnCount; ++i) {
    LVCOLUMNW column = {};
    column.mask = LVCF_TEXT | LVCF_WIDTH | LVCF_FMT;
    column.pszText = const_cast<wchar_t*>(columns[i].title);
    column.cx = columns[i].width;
    column.fmt = columns[i].format;
    ListView_InsertColumn(list_, i, &column);
  }

  status_ = CreateWindowExW(0, STATUSCLASSNAMEW, L"",
                            WS_CHILD | WS_VISIBLE | SBARS_SIZEGRIP, 0, 0, 0, 0,
                            window_, reinterpret_cast<HMENU>(IDC_STATUS_BAR),
                            instance_, nullptr);

  DragAcceptFiles(window_, TRUE);
  UpdateStatus(L"Откройте архив: Файл → Открыть или перетащите его в окно");
}

void MainWindow::Impl::LayoutChildren() {
  RECT client = {};
  GetClientRect(window_, &client);

  // Строка состояния сама выбирает высоту; список занимает остальное.
  SendMessageW(status_, WM_SIZE, 0, 0);
  RECT status_rect = {};
  GetWindowRect(status_, &status_rect);
  const int status_height = status_rect.bottom - status_rect.top;

  MoveWindow(list_, 0, 0, client.right, client.bottom - status_height, TRUE);
}

void MainWindow::Impl::UpdateStatus(const std::wstring& text) {
  SendMessageW(status_, SB_SETTEXTW, 0,
               reinterpret_cast<LPARAM>(text.c_str()));
}

void MainWindow::Impl::ShowError(const std::wstring& text) {
  MessageBoxW(window_, text.c_str(), kAppTitle, MB_OK | MB_ICONWARNING);
}

// --------------------------------------------------------------------------
// Работа с архивом
// --------------------------------------------------------------------------

bool MainWindow::Impl::OpenArchive(const std::wstring& path) {
  CloseArchive();

  auto source = win::OpenFileReader(path);
  if (!source.ok()) {
    ShowError(L"Не удалось открыть файл:\n" +
              win::Utf8ToWide(source.status().message()));
    return false;
  }

  // Формат определяется по содержимому: расширение может не соответствовать.
  uint8_t probe[1024] = {};
  size_t probe_size = 0;
  {
    auto got = source.value()->Read(probe, sizeof(probe));
    if (got.ok()) probe_size = got.value();
    ZOR_UNUSED_OK(source.value()->Seek(0));
  }

  OpenOptions options;
  Result<ArchiveReaderPtr> opened =
      Fail(Error::kNotArchive, "формат не определён");

  if (zip::LooksLikeZip(probe, probe_size)) {
    opened = zip::Open(source.value().get(), options);
  } else if (tar::LooksLikeTar(probe, probe_size)) {
    opened = tar::Open(source.value().get(), options);
  } else {
    opened = zip::Open(source.value().get(), options);
  }

  if (!opened.ok()) {
    ShowError(L"Не удалось прочитать архив:\n" +
              win::Utf8ToWide(opened.status().message()));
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
  archive_path_.clear();
  current_directory_.clear();
  rows_.clear();
  ListView_SetItemCountEx(list_, 0, 0);
  SetWindowTextW(window_, kAppTitle);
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
  const Status status = archive_->Extract(indices, &sink);

  const win::ExtractReport& report = sink.report();
  if (!status.ok()) {
    ShowError(L"Распаковка прервана:\n" + win::Utf8ToWide(status.message()));
    return;
  }

  std::wstring message = L"Распаковано файлов: " +
                         std::to_wstring(report.files_written) +
                         L"\nОбъём: " + FormatSize(report.bytes_written) +
                         L"\n\nКуда: " + destination;
  if (!report.adjusted_paths.empty()) {
    // Изменённые имена показываем обязательно: это признак либо
    // повреждения, либо умышленно опасного архива.
    message += L"\n\nИзменено имён: " +
               std::to_wstring(report.adjusted_paths.size()) +
               L" (небезопасные пути)";
  }
  MessageBoxW(window_, message.c_str(), kAppTitle, MB_OK | MB_ICONINFORMATION);
}

void MainWindow::Impl::TestArchive() {
  if (archive_ == nullptr) return;

  const Status status = archive_->Test({}, nullptr);
  if (status.ok()) {
    MessageBoxW(window_,
                (L"Проверено элементов: " +
                 std::to_wstring(archive_->EntryCount()) +
                 L"\nПовреждений не найдено.")
                    .c_str(),
                kAppTitle, MB_OK | MB_ICONINFORMATION);
  } else {
    ShowError(L"Архив повреждён:\n" + win::Utf8ToWide(status.message()));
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
          L"Архивы\0*.zip;*.tar;*.jar\0Все файлы\0*.*\0";
      dialog.lpstrFile = path;
      dialog.nMaxFile = MAX_PATH;
      dialog.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST;
      if (GetOpenFileNameW(&dialog)) OpenArchive(path);
      break;
    }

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

    case IDM_HELP_ABOUT:
      MessageBoxW(window_,
                  L"Zor 0.2.0\n\n"
                  L"Простой бесплатный архиватор.\n"
                  L"Открывает zip и tar, создаёт zip с шифрованием.",
                  kAppTitle, MB_OK | MB_ICONINFORMATION);
      break;

    default:
      break;
  }
}

// --------------------------------------------------------------------------

bool MainWindow::Impl::Create(HINSTANCE instance, int show_command,
                              const std::wstring& archive_path) {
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
  window_class.hIcon = LoadIconW(nullptr, IDI_APPLICATION);

  if (RegisterClassExW(&window_class) == 0) return false;

  // Меню собирается кодом: отдельный файл ресурсов ради шести пунктов
  // усложнил бы сборку без пользы.
  HMENU menu = CreateMenu();

  HMENU file_menu = CreatePopupMenu();
  AppendMenuW(file_menu, MF_STRING, IDM_FILE_OPEN, L"&Открыть...\tCtrl+O");
  AppendMenuW(file_menu, MF_STRING, IDM_FILE_CLOSE, L"&Закрыть");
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
  AppendMenuW(menu, MF_POPUP, reinterpret_cast<UINT_PTR>(view_menu),
              L"&Вид");

  HMENU help_menu = CreatePopupMenu();
  AppendMenuW(help_menu, MF_STRING, IDM_HELP_ABOUT, L"&О программе");
  AppendMenuW(menu, MF_POPUP, reinterpret_cast<UINT_PTR>(help_menu),
              L"&Справка");

  window_ = CreateWindowExW(
      WS_EX_ACCEPTFILES, kWindowClass, kAppTitle, WS_OVERLAPPEDWINDOW,
      CW_USEDEFAULT, CW_USEDEFAULT, 900, 600, nullptr, menu, instance, this);

  if (window_ == nullptr) return false;

  ShowWindow(window_, show_command);
  UpdateWindow(window_);

  if (!archive_path.empty()) OpenArchive(archive_path);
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
                        const std::wstring& archive_path) {
  return impl_->Create(instance, show_command, archive_path);
}

int MainWindow::RunMessageLoop() { return impl_->RunMessageLoop(); }

}  // namespace zor::gui
