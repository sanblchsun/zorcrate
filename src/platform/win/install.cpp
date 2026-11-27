#include "platform/win/install.h"

#include <objbase.h>
#include <shellapi.h>
#include <shlobj.h>

#include <algorithm>
#include <cstdint>

#include "platform/win/fs.h"
#include "platform/win/registry.h"

namespace zorcrate::win {
namespace {

// Там же, где и все остальные программы: этот раздел читают и «Программы
// и компоненты», и «Приложения и возможности», и winget.
const wchar_t kUninstallKey[] =
    L"Software\\Microsoft\\Windows\\CurrentVersion\\Uninstall\\Zorcrate";

// Имя списка поставленных файлов. Он и сам в этом списке не числится:
// удаляется отдельно, последним.
const wchar_t kListName[] = L"zorcrate-files.txt";

// Чем сносить, если список потерян. Повреждённая установка — не причина
// оставлять мусор, но и не причина удалять в каталоге всё подряд.
const wchar_t* const kCoreFiles[] = {
    L"zorcrate.exe", L"zorcrate-gui.exe", L"zorcrate-shell.dll", L"zorcrate-uninstall.exe",
};

HKEY RootOf(InstallScope scope) {
  return scope == InstallScope::kAllUsers ? HKEY_LOCAL_MACHINE
                                          : HKEY_CURRENT_USER;
}

std::wstring KnownFolder(const KNOWNFOLDERID& id, DWORD flags) {
  PWSTR raw = nullptr;
  const HRESULT result = SHGetKnownFolderPath(id, flags, nullptr, &raw);
  std::wstring path;
  if (SUCCEEDED(result) && raw != nullptr) path = raw;
  if (raw != nullptr) CoTaskMemFree(raw);
  return path;
}

std::wstring Environment(const wchar_t* name) {
  const DWORD size = GetEnvironmentVariableW(name, nullptr, 0);
  if (size == 0) return std::wstring();
  std::wstring value(size, L'\0');
  const DWORD written = GetEnvironmentVariableW(name, value.data(), size);
  value.resize(written);
  return value;
}

// Относительный путь, которому можно доверить удаление: внутри каталога
// программы и без выхода наружу. Список лежит там, куда может писать
// администратор, а на машинной установке его читает процесс с правами —
// значит, проверять нужно.
bool SafeRelative(const std::wstring& path) {
  if (path.empty()) return false;
  if (IsAbsolutePath(path)) return false;
  if (path.find(L':') != std::wstring::npos) return false;
  if (path.find(L"..") != std::wstring::npos) return false;
  if (path.front() == L'\\' || path.front() == L'/') return false;
  return true;
}

// Каталог временных файлов. С завершающей обратной косой — такой его
// отдаёт система, и JoinPath второй не добавит.
Result<std::wstring> TempDirectory() {
  std::wstring temp(MAX_PATH + 1, L'\0');
  const DWORD written = GetTempPathW(static_cast<DWORD>(temp.size()),
                                     temp.data());
  if (written == 0 || written > temp.size()) {
    return Fail(Error::kInternal, "не найден каталог временных файлов");
  }
  temp.resize(written);
  return temp;
}

// Что было поставлено: список рядом с программой, а если он потерян —
// основные файлы.
std::vector<std::wstring> InstalledNames(const std::wstring& directory) {
  auto listed = ReadInstalledList(directory);
  if (listed.ok()) return listed.value();

  std::vector<std::wstring> files;
  for (const wchar_t* name : kCoreFiles) files.push_back(name);
  return files;
}

// Занят ли файл так, что записать в него нельзя.
//
// Занятость — это именно отказ по совместному доступу: загруженный в
// чужой процесс образ система даёт читать, но не писать. Отказ по
// правам означает совсем другое, и уносить такой файл некуда и незачем.
bool FileIsBusy(const std::wstring& path) {
  HANDLE handle = CreateFileW(
      ToExtendedPath(path).c_str(), GENERIC_WRITE,
      FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
      OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
  if (handle != INVALID_HANDLE_VALUE) {
    CloseHandle(handle);
    return false;
  }
  const DWORD error = GetLastError();
  return error == ERROR_SHARING_VIOLATION || error == ERROR_USER_MAPPED_FILE;
}

// Убирает занятый файл с дороги, см. BusyFile в install.h.
//
// Имя остаётся узнаваемым: человек, заглянувший в каталог временных
// файлов, должен понять, откуда там взялась библиотека и что её можно
// стереть руками.
Result<BusyFile> TakeAwayBusyFile(const std::wstring& path) {
  auto temp = TempDirectory();
  if (!temp.ok()) return temp.status();

  const std::wstring name = L"zorcrate-old-" + FileName(path);
  for (int attempt = 1; attempt <= 100; ++attempt) {
    std::wstring target = JoinPath(temp.value(), name);
    if (attempt > 1) target += L"." + std::to_wstring(attempt);

    // На этом имени мог остаться файл от прошлого обновления. Если его
    // уже отпустили, он уйдёт совсем; если нет — займём соседнее имя.
    if (PathExists(target) &&
        !DeleteFileW(ToExtendedPath(target).c_str())) {
      continue;
    }
    // Непременно без MOVEFILE_COPY_ALLOWED: на другой том система
    // копирует и удаляет исходный, а удалить занятый файл нельзя —
    // вместо переноса получилась бы вторая копия.
    if (!MoveFileExW(ToExtendedPath(path).c_str(),
                     ToExtendedPath(target).c_str(), 0)) {
      if (GetLastError() == ERROR_ALREADY_EXISTS) continue;
      break;
    }

    BusyFile busy;
    busy.path = path;
    busy.moved_to = target;
    // Пока файл переносили, державший его процесс мог его отпустить:
    // тогда дело закончено здесь же и рассказывать не о чем.
    busy.gone = DeleteFileW(ToExtendedPath(target).c_str()) != 0;
    busy.at_reboot = busy.gone ? false : DeleteOnReboot(target);
    return busy;
  }
  return Fail(Error::kIoWrite,
              "занятый файл не убран с дороги: " + WideToUtf8(path));
}

// Оболочка COM на время одной операции.
//
// Создавать ярлык больше нечем: формат .lnk нигде не описан, и записывает
// его только сама оболочка через IShellLink.
class ComScope {
 public:
  ComScope() {
    const HRESULT result =
        CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    // RPC_E_CHANGED_MODE означает, что COM уже запущен в другом режиме:
    // работать можно, а завершать его за чужой код нельзя.
    owns_ = SUCCEEDED(result);
  }
  ~ComScope() {
    if (owns_) CoUninitialize();
  }

  ComScope(const ComScope&) = delete;
  ComScope& operator=(const ComScope&) = delete;

 private:
  bool owns_ = false;
};

uint64_t DirectorySize(const std::wstring& directory) {
  auto listing = ListDirectoryRecursive(directory);
  if (!listing.ok()) return 0;
  uint64_t total = 0;
  for (const FileInfo& item : listing.value()) {
    if (!item.is_directory) total += item.size;
  }
  return total;
}

}  // namespace

std::wstring ExecutablePath() {
  std::wstring buffer(MAX_PATH, L'\0');
  for (;;) {
    const DWORD written =
        GetModuleFileNameW(nullptr, buffer.data(),
                           static_cast<DWORD>(buffer.size()));
    if (written == 0) return std::wstring();
    if (written < buffer.size()) {
      buffer.resize(written);
      return buffer;
    }
    buffer.resize(buffer.size() * 2);
  }
}

std::wstring DefaultDirectory(InstallScope scope) {
  if (scope == InstallScope::kAllUsers) {
    std::wstring base = KnownFolder(FOLDERID_ProgramFiles, 0);
    if (base.empty()) base = Environment(L"ProgramFiles");
    if (base.empty()) base = L"C:\\Program Files";
    return JoinPath(base, L"Zorcrate");
  }

  // Programs внутри AppData\Local может ещё не существовать: это обычное
  // место для установки без прав, но пустым оно и остаётся, пока туда
  // ничего не поставили.
  std::wstring base = KnownFolder(FOLDERID_UserProgramFiles, KF_FLAG_CREATE);
  if (base.empty()) {
    const std::wstring local = Environment(L"LOCALAPPDATA");
    if (!local.empty()) base = JoinPath(local, L"Programs");
  }
  if (base.empty()) base = L"C:\\Zorcrate";
  return JoinPath(base, L"Zorcrate");
}

bool FindInstallation(Installation* out) {
  const InstallScope order[] = {InstallScope::kAllUsers,
                                InstallScope::kCurrentUser};
  for (InstallScope scope : order) {
    std::wstring directory;
    if (!RegGetString(RootOf(scope), kUninstallKey, L"InstallLocation",
                      &directory) ||
        directory.empty()) {
      continue;
    }
    if (out != nullptr) {
      out->scope = scope;
      out->directory = directory;
      out->version.clear();
      ZORCRATE_UNUSED_OK(RegGetString(RootOf(scope), kUninstallKey,
                                 L"DisplayVersion", &out->version));
    }
    return true;
  }
  return false;
}

// --------------------------------------------------------------------------
// Список поставленных файлов
// --------------------------------------------------------------------------

Status WriteInstalledList(const std::wstring& directory,
                          const std::vector<std::wstring>& relative_paths) {
  std::string text;
  for (const std::wstring& path : relative_paths) {
    if (!SafeRelative(path)) continue;
    text += WideToUtf8(path);
    text += '\n';
  }

  auto writer = CreateFileWriter(JoinPath(directory, kListName));
  if (!writer.ok()) return writer.status();
  return writer.value()->Write(text.data(), text.size());
}

Result<std::vector<std::wstring>> ReadInstalledList(
    const std::wstring& directory) {
  const std::wstring path = JoinPath(directory, kListName);
  auto info = QueryFileInfo(path);
  if (!info.ok()) return info.status();
  if (info.value().size > 1024 * 1024) {
    return Fail(Error::kBadFormat, "список поставленных файлов неправдоподобно велик");
  }

  auto reader = OpenFileReader(path);
  if (!reader.ok()) return reader.status();

  std::string text(static_cast<size_t>(info.value().size), '\0');
  ZORCRATE_RETURN_IF_ERROR(reader.value()->ReadExact(text.data(), text.size()));

  std::vector<std::wstring> paths;
  size_t start = 0;
  while (start < text.size()) {
    size_t end = text.find('\n', start);
    if (end == std::string::npos) end = text.size();
    std::string line = text.substr(start, end - start);
    while (!line.empty() && (line.back() == '\r' || line.back() == '\n')) {
      line.pop_back();
    }
    if (!line.empty()) paths.push_back(Utf8ToWide(line));
    start = end + 1;
  }
  return paths;
}

// --------------------------------------------------------------------------
// Запись для «Программ и компонентов»
// --------------------------------------------------------------------------

Status RegisterInstallation(const InstallOptions& options,
                            const std::wstring& version) {
  const HKEY root = RootOf(options.scope);
  const std::wstring key = kUninstallKey;
  const std::wstring gui = JoinPath(options.directory, L"zorcrate-gui.exe");
  const std::wstring uninstall =
      JoinPath(options.directory, L"zorcrate-uninstall.exe");

  ZORCRATE_RETURN_IF_ERROR(RegSetString(root, key, L"DisplayName", L"Zorcrate"));
  ZORCRATE_RETURN_IF_ERROR(RegSetString(root, key, L"DisplayVersion", version));
  ZORCRATE_RETURN_IF_ERROR(RegSetString(root, key, L"Publisher", L"Zorcrate"));
  ZORCRATE_RETURN_IF_ERROR(RegSetString(root, key, L"DisplayIcon", gui + L",0"));
  ZORCRATE_RETURN_IF_ERROR(
      RegSetString(root, key, L"InstallLocation", options.directory));
  ZORCRATE_RETURN_IF_ERROR(
      RegSetString(root, key, L"UninstallString", L"\"" + uninstall + L"\""));
  ZORCRATE_RETURN_IF_ERROR(RegSetString(root, key, L"QuietUninstallString",
                                   L"\"" + uninstall + L"\" /silent"));

  // Чинить и изменять установку нечем: обновление — это повторная
  // установка поверх. Без этих двух значений система предложила бы
  // кнопки, которые ничего не делают.
  ZORCRATE_RETURN_IF_ERROR(RegSetDword(root, key, L"NoModify", 1));
  ZORCRATE_RETURN_IF_ERROR(RegSetDword(root, key, L"NoRepair", 1));

  // Размер показывается в списке программ. В килобайтах — так задано
  // системой, и других единиц она не понимает.
  const uint64_t kilobytes = (DirectorySize(options.directory) + 1023) / 1024;
  ZORCRATE_RETURN_IF_ERROR(RegSetDword(root, key, L"EstimatedSize",
                                  static_cast<DWORD>(kilobytes)));

  // Дата установки в том виде, в каком её читает система: ГГГГММДД.
  SYSTEMTIME now = {};
  GetLocalTime(&now);
  std::wstring date = std::to_wstring(now.wYear);
  for (unsigned part : {now.wMonth, now.wDay}) {
    if (part < 10) date += L'0';
    date += std::to_wstring(part);
  }
  ZORCRATE_RETURN_IF_ERROR(RegSetString(root, key, L"InstallDate", date));

  return Status::Ok();
}

Status UnregisterInstallation(InstallScope scope) {
  const LSTATUS code = RegDeleteTreeW(RootOf(scope), kUninstallKey);
  if (code != ERROR_SUCCESS && code != ERROR_FILE_NOT_FOUND) {
    return Fail(Error::kInternal,
                "не удалена запись о программе: ошибка " +
                    std::to_string(code));
  }
  return Status::Ok();
}

// --------------------------------------------------------------------------
// Ярлык в меню «Пуск»
// --------------------------------------------------------------------------

Result<std::wstring> StartMenuShortcutPath(InstallScope scope) {
  const std::wstring folder =
      scope == InstallScope::kAllUsers
          ? KnownFolder(FOLDERID_CommonPrograms, 0)
          : KnownFolder(FOLDERID_Programs, KF_FLAG_CREATE);
  if (folder.empty()) {
    return Fail(Error::kInternal, "не найдена папка меню «Пуск»");
  }
  return JoinPath(folder, L"Zorcrate.lnk");
}

Status CreateStartMenuShortcut(const InstallOptions& options) {
  auto path = StartMenuShortcutPath(options.scope);
  if (!path.ok()) return path.status();

  const std::wstring target = JoinPath(options.directory, L"zorcrate-gui.exe");
  if (!PathExists(target)) {
    return Fail(Error::kIoOpen, "нет " + WideToUtf8(target) +
                                    ": на него должен указывать ярлык");
  }

  ComScope com;
  IShellLinkW* link = nullptr;
  HRESULT result = CoCreateInstance(CLSID_ShellLink, nullptr,
                                    CLSCTX_INPROC_SERVER, IID_IShellLinkW,
                                    reinterpret_cast<void**>(&link));
  if (FAILED(result) || link == nullptr) {
    return Fail(Error::kInternal, "не создан ярлык: оболочка отказала");
  }

  ZORCRATE_UNUSED_OK(link->SetPath(target.c_str()));
  ZORCRATE_UNUSED_OK(link->SetWorkingDirectory(options.directory.c_str()));
  ZORCRATE_UNUSED_OK(link->SetDescription(L"Простой бесплатный архиватор"));
  ZORCRATE_UNUSED_OK(link->SetIconLocation(target.c_str(), 0));

  IPersistFile* file = nullptr;
  result = link->QueryInterface(IID_IPersistFile,
                                reinterpret_cast<void**>(&file));
  if (SUCCEEDED(result) && file != nullptr) {
    result = file->Save(path.value().c_str(), TRUE);
    file->Release();
  }
  link->Release();

  if (FAILED(result)) {
    return Fail(Error::kIoWrite,
                "не записан ярлык " + WideToUtf8(path.value()));
  }
  return Status::Ok();
}

Status RemoveStartMenuShortcut(InstallScope scope) {
  auto path = StartMenuShortcutPath(scope);
  if (!path.ok()) return path.status();
  if (!PathExists(path.value())) return Status::Ok();
  if (!DeleteFileW(ToExtendedPath(path.value()).c_str())) {
    return Fail(Error::kIoWrite,
                "не удалён ярлык " + WideToUtf8(path.value()));
  }
  return Status::Ok();
}

// --------------------------------------------------------------------------
// Занятые файлы
// --------------------------------------------------------------------------

Status MoveBusyFilesAside(const std::wstring& directory,
                          std::vector<BusyFile>* moved) {
  std::vector<BusyFile> local;
  if (moved == nullptr) moved = &local;

  // Первая неудача запоминается, но остальные файлы всё равно
  // просматриваются: установщику важно знать обо всех занятых, а не о
  // первом из них.
  Status trouble = Status::Ok();
  for (const std::wstring& relative : InstalledNames(directory)) {
    if (!SafeRelative(relative)) continue;
    const std::wstring full = JoinPath(directory, relative);
    if (!PathExists(full) || !FileIsBusy(full)) continue;

    auto busy = TakeAwayBusyFile(full);
    if (!busy.ok()) {
      if (trouble.ok()) trouble = busy.status();
      continue;
    }
    moved->push_back(busy.value());
  }
  return trouble;
}

// --------------------------------------------------------------------------
// Снос файлов
// --------------------------------------------------------------------------

Status DeleteInstalledFiles(const std::wstring& directory,
                            RemovalReport* report) {
  RemovalReport local;
  if (report == nullptr) report = &local;

  std::vector<std::wstring> files;
  auto listed = ReadInstalledList(directory);
  if (listed.ok()) {
    files = listed.value();
  } else {
    for (const wchar_t* name : kCoreFiles) files.push_back(name);
  }
  files.push_back(kListName);

  // Сначала файлы, потом каталоги — и каталоги от глубоких к близким,
  // иначе непустой каталог не удалится.
  std::vector<std::wstring> directories;
  for (const std::wstring& relative : files) {
    if (!SafeRelative(relative)) continue;
    const std::wstring full = JoinPath(directory, relative);

    const std::wstring parent = ParentDirectory(full);
    if (parent.size() > directory.size()) directories.push_back(parent);

    if (!PathExists(full)) continue;
    if (DeleteFileW(ToExtendedPath(full).c_str())) {
      ++report->deleted;
      continue;
    }
    // Занят — почти наверняка zorcrate-shell.dll внутри Проводника. Файл
    // уезжает с дороги, чтобы каталог программы исчез сегодня, а не
    // после перезагрузки: человек просил удалить Zorcrate, а не оставить от
    // него каталог с библиотекой внутри.
    auto moved = TakeAwayBusyFile(full);
    if (moved.ok()) {
      if (moved.value().gone) {
        ++report->deleted;
      } else {
        report->busy.push_back(moved.value());
      }
      continue;
    }
    // Унести не вышло — остаётся прежний способ: пометить на месте.
    BusyFile busy;
    busy.path = full;
    busy.at_reboot = DeleteOnReboot(full);
    report->busy.push_back(busy);
  }

  std::sort(directories.begin(), directories.end(),
            [](const std::wstring& a, const std::wstring& b) {
              return a.size() > b.size();
            });
  directories.erase(std::unique(directories.begin(), directories.end()),
                    directories.end());
  for (const std::wstring& path : directories) {
    ZORCRATE_UNUSED_OK(RemoveDirectoryW(ToExtendedPath(path).c_str()));
  }

  // Каталог программы удаляется только если в нём ничего не осталось: там
  // мог оказаться архив, положенный туда человеком.
  if (!RemoveDirectoryW(ToExtendedPath(directory).c_str())) {
    auto rest = ListDirectory(directory);
    if (rest.ok()) {
      for (const FileInfo& item : rest.value()) {
        // Занятые уже учтены выше. Называть их «не нашими файлами» —
        // прямая неправда, а человек по такому списку решает, что
        // удалить руками.
        const bool counted =
            std::any_of(report->busy.begin(), report->busy.end(),
                        [&item](const BusyFile& busy) {
                          return CompareStringOrdinal(
                                     busy.path.c_str(), -1,
                                     item.full_path.c_str(), -1,
                                     TRUE) == CSTR_EQUAL;
                        });
        if (!counted) report->kept.push_back(item.full_path);
      }
    }
  }
  return Status::Ok();
}

// --------------------------------------------------------------------------
// Права и перезапуск
// --------------------------------------------------------------------------

bool Elevated() {
  HANDLE token = nullptr;
  if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token)) {
    return false;
  }
  TOKEN_ELEVATION elevation = {};
  DWORD size = sizeof(elevation);
  const bool known = GetTokenInformation(token, TokenElevation, &elevation,
                                         sizeof(elevation), &size) != 0;
  CloseHandle(token);
  return known && elevation.TokenIsElevated != 0;
}

Result<DWORD> RunElevated(const std::wstring& exe,
                          const std::wstring& arguments, HWND parent) {
  SHELLEXECUTEINFOW info = {};
  info.cbSize = sizeof(info);
  info.fMask = SEE_MASK_NOCLOSEPROCESS;
  info.hwnd = parent;
  // Единственный способ попросить права у системы: согласие спрашивает
  // она сама, своим окном, и подделать это окно нельзя.
  info.lpVerb = L"runas";
  info.lpFile = exe.c_str();
  info.lpParameters = arguments.c_str();
  info.nShow = SW_SHOWNORMAL;

  if (!ShellExecuteExW(&info)) {
    if (GetLastError() == ERROR_CANCELLED) {
      return Fail(Error::kCancelled, "в правах администратора отказано");
    }
    return Fail(Error::kInternal, "не удалось запросить права администратора");
  }
  if (info.hProcess == nullptr) {
    return Fail(Error::kInternal, "программа с правами не запустилась");
  }

  WaitForSingleObject(info.hProcess, INFINITE);
  DWORD code = 0;
  ZORCRATE_UNUSED_OK(GetExitCodeProcess(info.hProcess, &code));
  CloseHandle(info.hProcess);
  return code;
}

Status RelaunchFromTemp(const std::wstring& arguments) {
  const std::wstring self = ExecutablePath();
  if (self.empty()) {
    return Fail(Error::kInternal, "не удалось узнать путь к программе");
  }

  auto temp = TempDirectory();
  if (!temp.ok()) return temp.status();

  // Имя постоянное, а не случайное: прошлая копия, если она почему-то
  // осталась, перезапишется, а не добавится к ней.
  const std::wstring copy =
      JoinPath(temp.value(), L"zorcrate-uninstall-stage.exe");
  if (!CopyFileW(self.c_str(), copy.c_str(), FALSE)) {
    return Fail(Error::kIoWrite,
                "не удалось скопировать программу в " + WideToUtf8(copy));
  }

  std::wstring command = L"\"" + copy + L"\" " + arguments;
  STARTUPINFOW startup = {};
  startup.cb = sizeof(startup);
  PROCESS_INFORMATION process = {};
  if (!CreateProcessW(copy.c_str(), command.data(), nullptr, nullptr, FALSE, 0,
                      nullptr, temp.value().c_str(), &startup, &process)) {
    ZORCRATE_UNUSED_OK(DeleteFileW(copy.c_str()));
    return Fail(Error::kInternal, "не запустилась копия из временного каталога");
  }
  CloseHandle(process.hThread);
  CloseHandle(process.hProcess);
  return Status::Ok();
}

void DeleteSelfLater() {
  const std::wstring self = ExecutablePath();
  if (self.empty()) return;

  // Удалить себя на ходу нельзя: пока процесс жив, файл занят. Поэтому
  // удаление поручается оболочке команд — она подождёт пару секунд и
  // сотрёт файл. Окна у неё нет, человек ничего не увидит.
  std::wstring command = L"cmd.exe /c ping -n 3 127.0.0.1 >nul & del /f /q \"" +
                         self + L"\"";
  STARTUPINFOW startup = {};
  startup.cb = sizeof(startup);
  startup.dwFlags = STARTF_USESHOWWINDOW;
  startup.wShowWindow = SW_HIDE;
  PROCESS_INFORMATION process = {};
  if (CreateProcessW(nullptr, command.data(), nullptr, nullptr, FALSE,
                     CREATE_NO_WINDOW, nullptr, nullptr, &startup, &process)) {
    CloseHandle(process.hThread);
    CloseHandle(process.hProcess);
  }
}

bool DeleteOnReboot(const std::wstring& path) {
  return MoveFileExW(path.c_str(), nullptr, MOVEFILE_DELAY_UNTIL_REBOOT) != 0;
}

}  // namespace zorcrate::win
