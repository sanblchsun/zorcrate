#include "shell/commands.h"

#include <shellapi.h>
#include <shlobj.h>
#include <shlwapi.h>

#include <atomic>
#include <new>
#include <string>
#include <vector>

namespace zorcrate::shell {
namespace {

std::atomic<long> g_objects{0};
HMODULE g_module = nullptr;


// Расширения архивов, которые Zorcrate открывает.
//
// Список повторяет таблицу из platform/win/assoc.h. Включить её сюда
// нельзя: за ней тянется ядро, а эта библиотека живёт внутри Проводника
// и должна оставаться маленькой. Расхождение ловится проверкой — меню
// запрашивается для каждого расширения из той таблицы.
const wchar_t* const kArchiveExtensions[] = {
    L".zip", L".7z",  L".rar", L".tar", L".iso",  L".cab",
    L".gz",  L".tgz", L".bz2", L".tbz2", L".tbz", L".taz"};

enum class Kind {
  kRoot,
  kOpen,
  kExtractHere,
  kExtractTo,
  kExtractAsk,
  kTest,
  kAddDialog,
  kAddZip,
};

// Порядок в меню.
const Kind kSubCommands[] = {
    Kind::kOpen,  Kind::kExtractHere, Kind::kExtractTo, Kind::kExtractAsk,
    Kind::kTest,  Kind::kAddDialog,   Kind::kAddZip,
};

constexpr size_t kSubCommandCount =
    sizeof(kSubCommands) / sizeof(kSubCommands[0]);

// --------------------------------------------------------------------------
// Пути и строки
// --------------------------------------------------------------------------

std::wstring ToLower(std::wstring text) {
  for (wchar_t& symbol : text) {
    if (symbol >= L'A' && symbol <= L'Z') {
      symbol = static_cast<wchar_t>(symbol - L'A' + L'a');
    }
  }
  return text;
}

std::wstring FileNameOf(const std::wstring& path) {
  const size_t slash = path.find_last_of(L"\\/");
  return slash == std::wstring::npos ? path : path.substr(slash + 1);
}

std::wstring ParentOf(const std::wstring& path) {
  const size_t slash = path.find_last_of(L"\\/");
  return slash == std::wstring::npos ? std::wstring() : path.substr(0, slash);
}

// Имя без последнего расширения. У точки в начале имени расширения нет:
// «.gitignore» — это имя целиком.
std::wstring StemOf(const std::wstring& name) {
  const size_t dot = name.find_last_of(L'.');
  if (dot == std::wstring::npos || dot == 0) return name;
  return name.substr(0, dot);
}

bool IsDirectory(const std::wstring& path) {
  const DWORD attributes = GetFileAttributesW(path.c_str());
  return attributes != INVALID_FILE_ATTRIBUTES &&
         (attributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
}

bool IsArchive(const std::wstring& path) {
  if (IsDirectory(path)) return false;
  const std::wstring name = ToLower(FileNameOf(path));
  for (const wchar_t* extension : kArchiveExtensions) {
    const size_t length = wcslen(extension);
    if (name.size() > length &&
        name.compare(name.size() - length, length, extension) == 0) {
      return true;
    }
  }
  return false;
}

std::wstring Quote(const std::wstring& text) { return L"\"" + text + L"\""; }

std::wstring ModuleDirectory() {
  std::wstring buffer(MAX_PATH, L'\0');
  for (;;) {
    const DWORD written = GetModuleFileNameW(g_module, buffer.data(),
                                             static_cast<DWORD>(buffer.size()));
    if (written == 0) return std::wstring();
    if (written < buffer.size()) {
      buffer.resize(written);
      break;
    }
    buffer.resize(buffer.size() * 2);
  }
  return ParentOf(buffer);
}

// Программа ищется рядом с библиотекой: их всегда кладут вместе, а путь,
// записанный при установке, разошёлся бы с правдой после переноса.
std::wstring GuiPath() {
  const std::wstring directory = ModuleDirectory();
  if (directory.empty()) return std::wstring();
  return directory + L"\\zorcrate-gui.exe";
}

// --------------------------------------------------------------------------
// Выделение
// --------------------------------------------------------------------------

struct Selection {
  std::vector<std::wstring> paths;
  bool single_archive = false;
};

Selection Examine(IShellItemArray* items) {
  Selection selection;
  if (items == nullptr) return selection;

  DWORD count = 0;
  if (FAILED(items->GetCount(&count))) return selection;

  for (DWORD i = 0; i < count; ++i) {
    IShellItem* item = nullptr;
    if (FAILED(items->GetItemAt(i, &item)) || item == nullptr) continue;

    PWSTR path = nullptr;
    // Берутся только настоящие файлы на диске: из библиотек, архивов и
    // прочих виртуальных папок пути не получить, и такие элементы
    // пропускаются.
    if (SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, &path)) &&
        path != nullptr) {
      selection.paths.push_back(path);
      CoTaskMemFree(path);
    }
    item->Release();
  }

  selection.single_archive =
      selection.paths.size() == 1 && IsArchive(selection.paths[0]);
  return selection;
}

// Имя архива, которое будет предложено: для одного элемента — его имя,
// для нескольких — имя папки, в которой они лежат.
std::wstring SuggestedArchiveName(const Selection& selection) {
  if (selection.paths.empty()) return L"архив.zip";

  if (selection.paths.size() == 1) {
    const std::wstring name = FileNameOf(selection.paths[0]);
    if (IsDirectory(selection.paths[0])) return name + L".zip";
    return StemOf(name) + L".zip";
  }

  std::wstring parent = FileNameOf(ParentOf(selection.paths[0]));
  // В корне диска папки нет, и «C:.zip» никуда не годится.
  if (parent.empty() || parent.back() == L':') parent = L"архив";
  return parent + L".zip";
}

// --------------------------------------------------------------------------
// Запуск
// --------------------------------------------------------------------------

// Список путей во временном файле.
//
// Командная строка Windows вмещает 32767 знаков, и выделение из тысячи
// файлов её переполняет. Молча потерять часть выделенного нельзя, поэтому
// длинный список уходит файлом, а zorcrate-gui читает его и удаляет.
std::wstring WriteListFile(const std::vector<std::wstring>& paths) {
  wchar_t directory[MAX_PATH] = {};
  if (GetTempPathW(MAX_PATH, directory) == 0) return std::wstring();

  wchar_t path[MAX_PATH] = {};
  if (GetTempFileNameW(directory, L"zorcrate", 0, path) == 0) return std::wstring();

  HANDLE file = CreateFileW(path, GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                            FILE_ATTRIBUTE_TEMPORARY, nullptr);
  if (file == INVALID_HANDLE_VALUE) return std::wstring();

  std::wstring text(1, static_cast<wchar_t>(0xFEFF));   // метка порядка байт
  for (const std::wstring& item : paths) {
    text += item;
    text += L"\r\n";
  }

  DWORD written = 0;
  const DWORD bytes = static_cast<DWORD>(text.size() * sizeof(wchar_t));
  const bool ok =
      WriteFile(file, text.data(), bytes, &written, nullptr) && written == bytes;
  CloseHandle(file);
  if (!ok) {
    DeleteFileW(path);
    return std::wstring();
  }
  return path;
}

HRESULT Launch(const std::wstring& arguments) {
  const std::wstring gui = GuiPath();
  if (gui.empty()) return E_FAIL;

  std::wstring line = Quote(gui);
  if (!arguments.empty()) line += L" " + arguments;

  STARTUPINFOW startup = {};
  startup.cb = sizeof(startup);
  PROCESS_INFORMATION process = {};

  // CreateProcessW правит переданную строку, поэтому она копируется в
  // изменяемый буфер.
  std::vector<wchar_t> buffer(line.begin(), line.end());
  buffer.push_back(L'\0');

  if (!CreateProcessW(gui.c_str(), buffer.data(), nullptr, nullptr, FALSE, 0,
                      nullptr, nullptr, &startup, &process)) {
    return HRESULT_FROM_WIN32(GetLastError());
  }
  CloseHandle(process.hThread);
  CloseHandle(process.hProcess);
  return S_OK;
}

std::wstring PathArguments(const std::vector<std::wstring>& paths) {
  std::wstring line;
  for (const std::wstring& path : paths) {
    if (!line.empty()) line += L" ";
    line += Quote(path);
  }
  return line;
}

// Длина, после которой список уходит файлом. С запасом от предела в
// 32767: к путям добавятся имя программы и название действия.
constexpr size_t kCommandLineLimit = 30000;

HRESULT LaunchWithPaths(const std::wstring& verb, const Selection& selection) {
  const std::wstring paths = PathArguments(selection.paths);
  if (paths.size() <= kCommandLineLimit) {
    return Launch(verb + L" " + paths);
  }

  const std::wstring list = WriteListFile(selection.paths);
  if (list.empty()) return E_FAIL;
  return Launch(verb + L" --list " + Quote(list));
}

// Значок рядом с пунктом «Zorcrate» в меню. Меню принимает не значок, а
// растр, и перерисовать одно в другое приходится вручную — прозрачность
// иначе потеряется и вокруг буквы появится чёрная рамка.
//
// Растр создаётся один раз на весь процесс и не освобождается: меню
// обращается к нему, пока открыто, а Проводник строит его заново на
// каждый щелчок. Следить за временем жизни ради двух килобайт незачем.
HBITMAP MenuIcon() {
  static HBITMAP bitmap = nullptr;
  static bool tried = false;
  if (tried) return bitmap;
  tried = true;

  const std::wstring gui = GuiPath();
  if (gui.empty()) return nullptr;

  HICON large = nullptr;
  HICON small = nullptr;
  if (ExtractIconExW(gui.c_str(), -1, &large, &small, 1) == 0) return nullptr;
  if (large != nullptr) DestroyIcon(large);
  if (small == nullptr) return nullptr;

  const int side = GetSystemMetrics(SM_CXSMICON);
  BITMAPINFO info = {};
  info.bmiHeader.biSize = sizeof(info.bmiHeader);
  info.bmiHeader.biWidth = side;
  info.bmiHeader.biHeight = -side;   // сверху вниз
  info.bmiHeader.biPlanes = 1;
  info.bmiHeader.biBitCount = 32;
  info.bmiHeader.biCompression = BI_RGB;

  HDC screen = GetDC(nullptr);
  HDC memory = CreateCompatibleDC(screen);
  void* bits = nullptr;
  bitmap = CreateDIBSection(memory, &info, DIB_RGB_COLORS, &bits, nullptr, 0);
  if (bitmap != nullptr) {
    HGDIOBJ previous = SelectObject(memory, bitmap);
    DrawIconEx(memory, 0, 0, small, side, side, 0, nullptr, DI_NORMAL);
    SelectObject(memory, previous);
  }
  DeleteDC(memory);
  ReleaseDC(nullptr, screen);
  DestroyIcon(small);
  return bitmap;
}

// --------------------------------------------------------------------------
// Команда
// --------------------------------------------------------------------------

std::wstring TitleOf(Kind kind, const Selection& selection) {
  switch (kind) {
    case Kind::kRoot:
      return L"Zorcrate";
    case Kind::kOpen:
      return L"Открыть в Zorcrate";
    case Kind::kExtractHere:
      return L"Извлечь сюда";
    case Kind::kExtractTo:
      return selection.paths.empty()
                 ? std::wstring(L"Извлечь в папку с именем архива")
                 : L"Извлечь в «" +
                       StemOf(FileNameOf(selection.paths[0])) + L"»";
    case Kind::kExtractAsk:
      return L"Извлечь в папку...";
    case Kind::kTest:
      return L"Проверить целостность";
    case Kind::kAddDialog:
      return L"Добавить в архив...";
    case Kind::kAddZip:
      return L"Добавить в «" + SuggestedArchiveName(selection) + L"»";
  }
  return L"Zorcrate";
}

EXPCMDSTATE StateOf(Kind kind, const Selection& selection) {
  switch (kind) {
    case Kind::kRoot:
      return selection.paths.empty() ? ECS_HIDDEN : ECS_ENABLED;
    case Kind::kAddDialog:
    case Kind::kAddZip:
      // Архив внутрь архива класть не запрещено: так собирают наборы.
      return selection.paths.empty() ? ECS_HIDDEN : ECS_ENABLED;
    default:
      // Распаковывать и проверять есть смысл ровно у одного архива.
      // Несколько разом пока не поддерживаются, и показывать команду,
      // которая сделает не то, хуже, чем не показывать её вовсе.
      return selection.single_archive ? ECS_ENABLED : ECS_HIDDEN;
  }
}

HRESULT InvokeOf(Kind kind, const Selection& selection) {
  switch (kind) {
    case Kind::kRoot:
      return S_OK;   // у корня своего действия нет
    case Kind::kOpen:
      return Launch(Quote(selection.paths[0]));
    case Kind::kExtractHere:
      return Launch(L"--extract-here " + Quote(selection.paths[0]));
    case Kind::kExtractTo:
      return Launch(L"--extract-to " + Quote(selection.paths[0]));
    case Kind::kExtractAsk:
      return Launch(L"--extract " + Quote(selection.paths[0]));
    case Kind::kTest:
      return Launch(L"--test " + Quote(selection.paths[0]));
    case Kind::kAddDialog:
      return LaunchWithPaths(L"--add", selection);
    case Kind::kAddZip:
      return LaunchWithPaths(L"--add-zip", selection);
  }
  return E_NOTIMPL;
}

class Enumerator;

// Один объект на два способа показать те же команды.
//
// IExplorerCommand — то, чем пользуется новое меню Windows 11. Старое
// меню, которое и сегодня показывают Windows 10 и «Показать
// дополнительные параметры» в Windows 11, его не спрашивает: запись
// ExplorerCommandHandler под разделом файла оно просто не читает —
// проверено, объект при этом создаётся, а пункта в меню нет. Поэтому
// здесь же сделан IContextMenu, и он не повторяет логику, а переводит
// те же команды на язык обычного меню.
class Command final : public IExplorerCommand,
                      public IContextMenu,
                      public IShellExtInit {
 public:
  explicit Command(Kind kind) : kind_(kind) { AddLiveObject(); }

  IFACEMETHODIMP QueryInterface(REFIID id, void** out) override {
    if (out == nullptr) return E_POINTER;
    if (id == IID_IUnknown || id == IID_IExplorerCommand) {
      *out = static_cast<IExplorerCommand*>(this);
      AddRef();
      return S_OK;
    }
    if (id == IID_IContextMenu) {
      *out = static_cast<IContextMenu*>(this);
      AddRef();
      return S_OK;
    }
    if (id == IID_IShellExtInit) {
      *out = static_cast<IShellExtInit*>(this);
      AddRef();
      return S_OK;
    }
    *out = nullptr;
    return E_NOINTERFACE;
  }

  IFACEMETHODIMP_(ULONG) AddRef() override {
    return static_cast<ULONG>(++references_);
  }

  IFACEMETHODIMP_(ULONG) Release() override {
    const long left = --references_;
    if (left == 0) delete this;
    return static_cast<ULONG>(left);
  }

  IFACEMETHODIMP GetTitle(IShellItemArray* items, LPWSTR* name) override {
    if (name == nullptr) return E_POINTER;
    return SHStrDupW(TitleOf(kind_, Examine(items)).c_str(), name);
  }

  IFACEMETHODIMP GetIcon(IShellItemArray*, LPWSTR* resource) override {
    if (resource == nullptr) return E_POINTER;
    // Значок только у корневой команды: по нему Zorcrate и узнаётся в меню.
    // У вложенных его нет — ряд разномастных картинок читается хуже,
    // чем ровный список подписей.
    if (kind_ != Kind::kRoot) return E_NOTIMPL;
    const std::wstring gui = GuiPath();
    if (gui.empty()) return E_NOTIMPL;
    return SHStrDupW((gui + L",-1").c_str(), resource);
  }

  IFACEMETHODIMP GetToolTip(IShellItemArray*, LPWSTR*) override {
    return E_NOTIMPL;
  }

  IFACEMETHODIMP GetCanonicalName(GUID* id) override {
    if (id == nullptr) return E_POINTER;
    *id = GUID_NULL;
    return S_OK;
  }

  IFACEMETHODIMP GetState(IShellItemArray* items, BOOL,
                          EXPCMDSTATE* state) override {
    if (state == nullptr) return E_POINTER;
    *state = StateOf(kind_, Examine(items));
    return S_OK;
  }

  IFACEMETHODIMP Invoke(IShellItemArray* items, IBindCtx*) override {
    const Selection selection = Examine(items);
    if (selection.paths.empty()) return S_OK;
    return InvokeOf(kind_, selection);
  }

  IFACEMETHODIMP GetFlags(EXPCMDFLAGS* flags) override {
    if (flags == nullptr) return E_POINTER;
    *flags = kind_ == Kind::kRoot ? ECF_HASSUBCOMMANDS : ECF_DEFAULT;
    return S_OK;
  }

  IFACEMETHODIMP EnumSubCommands(IEnumExplorerCommand** commands) override;

  // ------------------------------------------------------------------
  // IShellExtInit: выделение приходит сюда до построения меню
  // ------------------------------------------------------------------
  IFACEMETHODIMP Initialize(PCIDLIST_ABSOLUTE, IDataObject* data,
                            HKEY) override {
    selection_ = Selection();
    if (data == nullptr) return E_INVALIDARG;

    FORMATETC format = {CF_HDROP, nullptr, DVASPECT_CONTENT, -1,
                        TYMED_HGLOBAL};
    STGMEDIUM medium = {};
    if (FAILED(data->GetData(&format, &medium))) return E_INVALIDARG;

    auto drop = static_cast<HDROP>(GlobalLock(medium.hGlobal));
    if (drop != nullptr) {
      const UINT count = DragQueryFileW(drop, 0xFFFFFFFF, nullptr, 0);
      for (UINT i = 0; i < count; ++i) {
        const UINT length = DragQueryFileW(drop, i, nullptr, 0);
        std::wstring path(static_cast<size_t>(length) + 1, L'\0');
        DragQueryFileW(drop, i, path.data(), length + 1);
        path.resize(length);
        selection_.paths.push_back(path);
      }
      GlobalUnlock(medium.hGlobal);
    }
    ReleaseStgMedium(&medium);

    selection_.single_archive =
        selection_.paths.size() == 1 && IsArchive(selection_.paths[0]);
    return S_OK;
  }

  // ------------------------------------------------------------------
  // IContextMenu: тот же набор команд для старого меню
  // ------------------------------------------------------------------
  IFACEMETHODIMP QueryContextMenu(HMENU menu, UINT index, UINT first,
                                  UINT last, UINT flags) override {
    // Проводник спрашивает только действие по умолчанию — двойной
    // щелчок. Своего у нас нет.
    if ((flags & CMF_DEFAULTONLY) != 0) {
      return MAKE_HRESULT(SEVERITY_SUCCESS, 0, 0);
    }

    chosen_.clear();
    HMENU submenu = CreatePopupMenu();
    if (submenu == nullptr) return MAKE_HRESULT(SEVERITY_SUCCESS, 0, 0);

    UINT id = first;
    for (Kind kind : kSubCommands) {
      if (StateOf(kind, selection_) != ECS_ENABLED) continue;
      if (id > last) break;
      AppendMenuW(submenu, MF_STRING, id, TitleOf(kind, selection_).c_str());
      chosen_.push_back(kind);
      ++id;
    }

    if (chosen_.empty()) {
      DestroyMenu(submenu);
      return MAKE_HRESULT(SEVERITY_SUCCESS, 0, 0);
    }

    MENUITEMINFOW item = {};
    item.cbSize = sizeof(item);
    item.fMask = MIIM_SUBMENU | MIIM_STRING;
    item.hSubMenu = submenu;
    item.dwTypeData = const_cast<wchar_t*>(L"Zorcrate");

    HBITMAP icon = MenuIcon();
    if (icon != nullptr) {
      item.fMask |= MIIM_BITMAP;
      item.hbmpItem = icon;
    }

    if (!InsertMenuItemW(menu, index, TRUE, &item)) {
      DestroyMenu(submenu);
      chosen_.clear();
      return MAKE_HRESULT(SEVERITY_SUCCESS, 0, 0);
    }

    // Возвращается число занятых номеров: вложенное меню своего не
    // занимает, а его пункты — по одному.
    return MAKE_HRESULT(SEVERITY_SUCCESS, 0,
                        static_cast<USHORT>(chosen_.size()));
  }

  IFACEMETHODIMP InvokeCommand(CMINVOKECOMMANDINFO* info) override {
    if (info == nullptr) return E_INVALIDARG;
    // Вызов по имени действия не поддерживается: имён у наших команд
    // нет, только номера.
    if (HIWORD(info->lpVerb) != 0) return E_INVALIDARG;

    const size_t offset = LOWORD(info->lpVerb);
    if (offset >= chosen_.size()) return E_INVALIDARG;
    if (selection_.paths.empty()) return S_OK;
    return InvokeOf(chosen_[offset], selection_);
  }

  IFACEMETHODIMP GetCommandString(UINT_PTR, UINT, UINT*, CHAR*,
                                  UINT) override {
    return E_NOTIMPL;
  }

 private:
  ~Command() { ReleaseLiveObject(); }

  Kind kind_;
  Selection selection_;          // для IContextMenu
  std::vector<Kind> chosen_;     // что попало в меню, по порядку номеров
  std::atomic<long> references_{1};
};

class Enumerator final : public IEnumExplorerCommand {
 public:
  Enumerator() { AddLiveObject(); }

  IFACEMETHODIMP QueryInterface(REFIID id, void** out) override {
    if (out == nullptr) return E_POINTER;
    if (id == IID_IUnknown || id == IID_IEnumExplorerCommand) {
      *out = static_cast<IEnumExplorerCommand*>(this);
      AddRef();
      return S_OK;
    }
    *out = nullptr;
    return E_NOINTERFACE;
  }

  IFACEMETHODIMP_(ULONG) AddRef() override {
    return static_cast<ULONG>(++references_);
  }

  IFACEMETHODIMP_(ULONG) Release() override {
    const long left = --references_;
    if (left == 0) delete this;
    return static_cast<ULONG>(left);
  }

  IFACEMETHODIMP Next(ULONG count, IExplorerCommand** out,
                      ULONG* fetched) override {
    ULONG given = 0;
    for (; given < count && position_ < kSubCommandCount; ++given) {
      auto* command = new (std::nothrow) Command(kSubCommands[position_]);
      if (command == nullptr) break;
      out[given] = command;
      ++position_;
    }
    if (fetched != nullptr) *fetched = given;
    return given == count ? S_OK : S_FALSE;
  }

  IFACEMETHODIMP Skip(ULONG count) override {
    position_ += count;
    if (position_ > kSubCommandCount) position_ = kSubCommandCount;
    return S_OK;
  }

  IFACEMETHODIMP Reset() override {
    position_ = 0;
    return S_OK;
  }

  IFACEMETHODIMP Clone(IEnumExplorerCommand**) override { return E_NOTIMPL; }

 private:
  ~Enumerator() { ReleaseLiveObject(); }

  size_t position_ = 0;
  std::atomic<long> references_{1};
};

IFACEMETHODIMP Command::EnumSubCommands(IEnumExplorerCommand** commands) {
  if (commands == nullptr) return E_POINTER;
  *commands = nullptr;
  if (kind_ != Kind::kRoot) return E_NOTIMPL;

  auto* enumerator = new (std::nothrow) Enumerator();
  if (enumerator == nullptr) return E_OUTOFMEMORY;
  *commands = enumerator;
  return S_OK;
}

}  // namespace

IExplorerCommand* CreateRootCommand() {
  return new (std::nothrow) Command(Kind::kRoot);
}

long LiveObjectCount() { return g_objects.load(); }
void AddLiveObject() { ++g_objects; }
void ReleaseLiveObject() { --g_objects; }
void SetModule(HMODULE module) { g_module = module; }

}  // namespace zorcrate::shell
