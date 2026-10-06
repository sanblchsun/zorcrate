#include "fs.h"

#include <windows.h>

#include <algorithm>

namespace zor::win {
namespace {

constexpr wchar_t kExtendedPrefix[] = L"\\\\?\\";
constexpr wchar_t kExtendedUncPrefix[] = L"\\\\?\\UNC\\";

bool IsSlash(wchar_t c) { return c == L'\\' || c == L'/'; }

bool HasExtendedPrefix(const std::wstring& path) {
  return path.size() >= 4 && path.compare(0, 4, kExtendedPrefix) == 0;
}

// Имена устройств DOS заняты на любом уровне вложенности: файл "aux.txt"
// создать нельзя, потому что Windows видит в нём устройство AUX.
bool IsReservedDeviceName(const std::wstring& component) {
  // Проверяется часть до первой точки: "con.txt" так же запрещён, как "con".
  std::wstring stem = component.substr(0, component.find(L'.'));
  std::transform(stem.begin(), stem.end(), stem.begin(),
                 [](wchar_t c) { return static_cast<wchar_t>(std::towupper(c)); });

  static const wchar_t* const kNames[] = {
      L"CON", L"PRN", L"AUX", L"NUL",
      L"COM1", L"COM2", L"COM3", L"COM4", L"COM5",
      L"COM6", L"COM7", L"COM8", L"COM9",
      L"LPT1", L"LPT2", L"LPT3", L"LPT4", L"LPT5",
      L"LPT6", L"LPT7", L"LPT8", L"LPT9",
      // Добавлены в более новых версиях Windows.
      L"CONIN$", L"CONOUT$",
  };

  for (const wchar_t* name : kNames) {
    if (stem == name) return true;
  }
  return false;
}

bool IsInvalidNameChar(wchar_t c) {
  // ':' обрабатывается отдельно (альтернативные потоки NTFS),
  // слэши отдельно (разделители).
  if (c < 0x20) return true;  // управляющие символы
  switch (c) {
    case L'<':
    case L'>':
    case L'"':
    case L'|':
    case L'?':
    case L'*':
      return true;
    default:
      return false;
  }
}

}  // namespace

// --------------------------------------------------------------------------
// Пути файловой системы
// --------------------------------------------------------------------------

bool IsAbsolutePath(const std::wstring& path) {
  if (path.size() >= 2 && path[1] == L':') return true;      // C:\...
  if (path.size() >= 2 && IsSlash(path[0]) && IsSlash(path[1])) {
    return true;                                              // \\server\share
  }
  return false;
}

std::wstring ToAbsolutePath(const std::wstring& path) {
  if (path.empty()) return path;
  if (IsAbsolutePath(path)) return path;

  const DWORD needed = GetFullPathNameW(path.c_str(), 0, nullptr, nullptr);
  if (needed == 0) return path;

  std::wstring buf(needed, L'\0');
  const DWORD written =
      GetFullPathNameW(path.c_str(), needed, buf.data(), nullptr);
  if (written == 0 || written >= needed) return path;

  buf.resize(written);
  return buf;
}

std::wstring ToExtendedPath(const std::wstring& path) {
  if (path.empty() || HasExtendedPrefix(path)) return path;

  const std::wstring absolute = ToAbsolutePath(path);
  if (!IsAbsolutePath(absolute)) return absolute;

  // Префикс отключает нормализацию, поэтому прямые слэши нужно заменить
  // самим: с \\?\ путь "C:/a/b" перестал бы работать.
  std::wstring normalized = absolute;
  std::replace(normalized.begin(), normalized.end(), L'/', L'\\');

  // Сетевой путь \\server\share превращается в \\?\UNC\server\share.
  if (normalized.size() >= 2 && normalized[0] == L'\\' &&
      normalized[1] == L'\\') {
    return kExtendedUncPrefix + normalized.substr(2);
  }
  return kExtendedPrefix + normalized;
}

std::wstring JoinPath(const std::wstring& base, const std::wstring& tail) {
  if (base.empty()) return tail;
  if (tail.empty()) return base;
  if (IsSlash(base.back())) return base + tail;
  return base + L"\\" + tail;
}

std::wstring ParentDirectory(const std::wstring& path) {
  const size_t slash = path.find_last_of(L"\\/");
  if (slash == std::wstring::npos) return std::wstring();
  // Корень диска сохраняем вместе со слэшем: "C:\" — это каталог, "C:" — нет.
  if (slash == 2 && path.size() > 2 && path[1] == L':') {
    return path.substr(0, 3);
  }
  return path.substr(0, slash);
}

std::wstring FileName(const std::wstring& path) {
  const size_t slash = path.find_last_of(L"\\/");
  if (slash == std::wstring::npos) return path;
  return path.substr(slash + 1);
}

bool PathExists(const std::wstring& path) {
  if (path.empty()) return false;
  return GetFileAttributesW(ToExtendedPath(path).c_str()) !=
         INVALID_FILE_ATTRIBUTES;
}

bool IsDirectory(const std::wstring& path) {
  if (path.empty()) return false;
  const DWORD attrs = GetFileAttributesW(ToExtendedPath(path).c_str());
  return attrs != INVALID_FILE_ATTRIBUTES &&
         (attrs & FILE_ATTRIBUTE_DIRECTORY) != 0;
}

bool CreateDirectories(const std::wstring& path) {
  if (path.empty()) return false;
  if (IsDirectory(path)) return true;

  const std::wstring absolute = ToAbsolutePath(path);

  // Идём от корня и создаём недостающие звенья. Рекурсия не нужна, а при
  // глубоком дереве ещё и нежелательна.
  size_t pos = 0;
  // Пропускаем корень: "C:\" или "\\server\share\".
  if (absolute.size() >= 2 && absolute[1] == L':') {
    pos = 3;
  } else if (absolute.size() >= 2 && IsSlash(absolute[0]) &&
             IsSlash(absolute[1])) {
    pos = absolute.find_first_of(L"\\/", 2);
    if (pos != std::wstring::npos) {
      pos = absolute.find_first_of(L"\\/", pos + 1);
    }
    if (pos == std::wstring::npos) return false;
    ++pos;
  }

  while (pos <= absolute.size()) {
    const size_t slash = absolute.find_first_of(L"\\/", pos);
    const std::wstring prefix =
        absolute.substr(0, slash == std::wstring::npos ? absolute.size() : slash);

    if (!prefix.empty() && !IsDirectory(prefix)) {
      if (!CreateDirectoryW(ToExtendedPath(prefix).c_str(), nullptr)) {
        const DWORD err = GetLastError();
        // Каталог мог появиться из другого потока — это не ошибка.
        if (err != ERROR_ALREADY_EXISTS) return false;
      }
    }

    if (slash == std::wstring::npos) break;
    pos = slash + 1;
  }

  return IsDirectory(absolute);
}

// --------------------------------------------------------------------------
// Кодировки
// --------------------------------------------------------------------------

std::wstring Utf8ToWide(const std::string& text) {
  if (text.empty()) return std::wstring();
  const int needed = MultiByteToWideChar(CP_UTF8, 0, text.data(),
                                         static_cast<int>(text.size()),
                                         nullptr, 0);
  if (needed <= 0) return std::wstring();
  std::wstring out(static_cast<size_t>(needed), L'\0');
  MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()),
                      out.data(), needed);
  return out;
}

std::string WideToUtf8(const std::wstring& text) {
  if (text.empty()) return std::string();
  const int needed = WideCharToMultiByte(CP_UTF8, 0, text.data(),
                                         static_cast<int>(text.size()),
                                         nullptr, 0, nullptr, nullptr);
  if (needed <= 0) return std::string();
  std::string out(static_cast<size_t>(needed), '\0');
  WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()),
                      out.data(), needed, nullptr, nullptr);
  return out;
}

std::wstring ResolveOutputPath(const std::wstring& target_dir,
                               const std::string& sanitized_relative) {
  std::wstring tail = Utf8ToWide(sanitized_relative);
  // Ядро отдаёт путь с '/', файловой системе Windows нужен '\'.
  std::replace(tail.begin(), tail.end(), L'/', L'\\');
  return JoinPath(target_dir, tail);
}

// --------------------------------------------------------------------------
// Файловые потоки
// --------------------------------------------------------------------------

namespace {

// Обёртка над дескриптором: закрывает его в деструкторе.
class FileHandle {
 public:
  explicit FileHandle(HANDLE handle) : handle_(handle) {}
  ~FileHandle() {
    if (handle_ != INVALID_HANDLE_VALUE) CloseHandle(handle_);
  }

  FileHandle(const FileHandle&) = delete;
  FileHandle& operator=(const FileHandle&) = delete;

  HANDLE get() const { return handle_; }

 private:
  HANDLE handle_;
};

std::string LastErrorText(const char* action) {
  return std::string(action) + ", код Windows " +
         std::to_string(GetLastError());
}

class WinFileReader : public SeekableReader {
 public:
  WinFileReader(HANDLE handle, uint64_t size)
      : handle_(handle), size_(size) {}

  Result<size_t> Read(void* buffer, size_t size) override {
    if (size == 0) return size_t{0};
    // ReadFile принимает DWORD, большой запрос читаем частями.
    const DWORD chunk = static_cast<DWORD>(
        std::min<size_t>(size, 32u * 1024u * 1024u));
    DWORD got = 0;
    if (!ReadFile(handle_.get(), buffer, chunk, &got, nullptr)) {
      return Fail(Error::kIoRead, LastErrorText("чтение файла"));
    }
    position_ += got;
    return static_cast<size_t>(got);
  }

  Status Seek(uint64_t position) override {
    LARGE_INTEGER target;
    target.QuadPart = static_cast<LONGLONG>(position);
    LARGE_INTEGER result;
    if (!SetFilePointerEx(handle_.get(), target, &result, FILE_BEGIN)) {
      return Fail(Error::kIoSeek, LastErrorText("перемещение по файлу"));
    }
    position_ = static_cast<uint64_t>(result.QuadPart);
    return Status::Ok();
  }

  uint64_t Position() const override { return position_; }
  uint64_t Size() const override { return size_; }

 private:
  FileHandle handle_;
  uint64_t size_;
  uint64_t position_ = 0;
};

class WinFileWriter : public SeekableWriter {
 public:
  explicit WinFileWriter(HANDLE handle) : handle_(handle) {}

  Status Write(const void* buffer, size_t size) override {
    const auto* in = static_cast<const uint8_t*>(buffer);
    size_t done = 0;
    while (done < size) {
      const DWORD chunk = static_cast<DWORD>(
          std::min<size_t>(size - done, 32u * 1024u * 1024u));
      DWORD written = 0;
      if (!WriteFile(handle_.get(), in + done, chunk, &written, nullptr)) {
        return Fail(Error::kIoWrite, LastErrorText("запись файла"));
      }
      if (written == 0) {
        return Fail(Error::kIoWrite, "запись файла не продвигается");
      }
      done += written;
    }
    position_ += size;
    return Status::Ok();
  }

  Status Seek(uint64_t position) override {
    LARGE_INTEGER target;
    target.QuadPart = static_cast<LONGLONG>(position);
    LARGE_INTEGER result;
    if (!SetFilePointerEx(handle_.get(), target, &result, FILE_BEGIN)) {
      return Fail(Error::kIoSeek, LastErrorText("перемещение по файлу"));
    }
    position_ = static_cast<uint64_t>(result.QuadPart);
    return Status::Ok();
  }

  uint64_t Position() const override { return position_; }

  Status Flush() override {
    // Принудительный сброс на диск здесь не делается намеренно: он замедляет
    // распаковку в разы, а при сбое архив всё равно можно распаковать заново.
    return Status::Ok();
  }

 private:
  FileHandle handle_;
  uint64_t position_ = 0;
};

}  // namespace

Result<SeekableReaderPtr> OpenFileReader(const std::wstring& path) {
  const std::wstring full = ToExtendedPath(path);
  // FILE_SHARE_READ: архив можно открыть, даже если его читает кто-то ещё.
  // FILE_FLAG_SEQUENTIAL_SCAN говорит системе, что файл читается подряд:
  // она начинает упреждающее чтение и не держит прочитанное в кэше дольше
  // нужного. Без этого указания диск работает заметно хуже на больших
  // файлах — именно он становится узким местом, а не сжатие.
  HANDLE handle = CreateFileW(full.c_str(), GENERIC_READ,
                              FILE_SHARE_READ | FILE_SHARE_DELETE, nullptr,
                              OPEN_EXISTING,
                              FILE_ATTRIBUTE_NORMAL | FILE_FLAG_SEQUENTIAL_SCAN,
                              nullptr);
  if (handle == INVALID_HANDLE_VALUE) {
    return Fail(Error::kIoOpen,
                WideToUtf8(path) + ": " + LastErrorText("открытие"));
  }

  LARGE_INTEGER size;
  if (!GetFileSizeEx(handle, &size)) {
    CloseHandle(handle);
    return Fail(Error::kIoOpen,
                WideToUtf8(path) + ": " + LastErrorText("определение размера"));
  }

  return SeekableReaderPtr(
      new WinFileReader(handle, static_cast<uint64_t>(size.QuadPart)));
}

Result<WriterPtr> CreateFileWriter(const std::wstring& path) {
  const std::wstring full = ToExtendedPath(path);
  HANDLE handle = CreateFileW(full.c_str(), GENERIC_WRITE, 0, nullptr,
                              CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
  if (handle == INVALID_HANDLE_VALUE) {
    return Fail(Error::kIoOpen,
                WideToUtf8(path) + ": " + LastErrorText("создание"));
  }
  return WriterPtr(new WinFileWriter(handle));
}

Result<SeekableWriterPtr> CreateSeekableFileWriter(const std::wstring& path) {
  const std::wstring full = ToExtendedPath(path);
  // Архив пишется подряд, не считая коротких возвратов к заголовкам.
  HANDLE handle = CreateFileW(
      full.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
      FILE_ATTRIBUTE_NORMAL | FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
  if (handle == INVALID_HANDLE_VALUE) {
    return Fail(Error::kIoOpen,
                WideToUtf8(path) + ": " + LastErrorText("создание"));
  }
  return SeekableWriterPtr(new WinFileWriter(handle));
}

// --------------------------------------------------------------------------
// Сведения о файлах и обход каталогов
// --------------------------------------------------------------------------

namespace {

Timestamp FromFileTime(const FILETIME& time) {
  // Разница между эпохами 1601 и 1970 годов в сотнях наносекунд.
  constexpr uint64_t kEpochDifference = 116444736000000000ull;

  const uint64_t ticks = (static_cast<uint64_t>(time.dwHighDateTime) << 32) |
                         time.dwLowDateTime;

  Timestamp stamp;
  stamp.precision = Timestamp::Precision::kNanosecond;
  if (ticks >= kEpochDifference) {
    const uint64_t since = ticks - kEpochDifference;
    stamp.unix_seconds = static_cast<int64_t>(since / 10000000ull);
    stamp.nanoseconds = static_cast<uint32_t>((since % 10000000ull) * 100ull);
  } else {
    const uint64_t before = kEpochDifference - ticks;
    stamp.unix_seconds = -static_cast<int64_t>((before + 9999999ull) /
                                               10000000ull);
  }
  return stamp;
}

FileInfo FromFindData(const std::wstring& directory,
                      const WIN32_FIND_DATAW& data) {
  FileInfo info;
  info.name = data.cFileName;
  info.full_path = JoinPath(directory, info.name);
  info.attributes = data.dwFileAttributes;
  info.is_directory = (data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
  info.is_reparse_point =
      (data.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0;
  info.size = (static_cast<uint64_t>(data.nFileSizeHigh) << 32) |
              data.nFileSizeLow;
  info.modified = FromFileTime(data.ftLastWriteTime);
  info.has_modified = true;
  return info;
}

}  // namespace

Result<FileInfo> QueryFileInfo(const std::wstring& path) {
  WIN32_FILE_ATTRIBUTE_DATA data = {};
  if (!GetFileAttributesExW(ToExtendedPath(path).c_str(),
                            GetFileExInfoStandard, &data)) {
    return Fail(Error::kIoOpen,
                WideToUtf8(path) + ": " + LastErrorText("чтение сведений"));
  }

  FileInfo info;
  info.full_path = path;
  info.name = FileName(path);
  info.attributes = data.dwFileAttributes;
  info.is_directory = (data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
  info.is_reparse_point =
      (data.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0;
  info.size = (static_cast<uint64_t>(data.nFileSizeHigh) << 32) |
              data.nFileSizeLow;
  info.modified = FromFileTime(data.ftLastWriteTime);
  info.has_modified = true;
  return info;
}

Result<std::vector<FileInfo>> ListDirectory(const std::wstring& path) {
  std::vector<FileInfo> result;

  const std::wstring pattern = JoinPath(ToExtendedPath(path), L"*");
  WIN32_FIND_DATAW data = {};
  HANDLE handle = FindFirstFileW(pattern.c_str(), &data);
  if (handle == INVALID_HANDLE_VALUE) {
    const DWORD error = GetLastError();
    // Пустой каталог — не ошибка.
    if (error == ERROR_FILE_NOT_FOUND) return result;
    return Fail(Error::kIoOpen,
                WideToUtf8(path) + ": " + LastErrorText("обход каталога"));
  }

  do {
    const std::wstring name = data.cFileName;
    if (name == L"." || name == L"..") continue;
    result.push_back(FromFindData(path, data));
  } while (FindNextFileW(handle, &data));

  FindClose(handle);

  // Устойчивый порядок: сначала по имени, без учёта регистра.
  std::sort(result.begin(), result.end(),
            [](const FileInfo& left, const FileInfo& right) {
              return CompareStringOrdinal(left.name.c_str(), -1,
                                          right.name.c_str(), -1, TRUE) ==
                     CSTR_LESS_THAN;
            });
  return result;
}

Result<std::vector<FileInfo>> ListDirectoryRecursive(
    const std::wstring& path) {
  std::vector<FileInfo> result;

  // Обход явным списком, а не рекурсией: глубокое дерево иначе исчерпало бы
  // стек, а предел вложенности в файловой системе велик.
  std::vector<std::wstring> pending;
  pending.push_back(path);

  while (!pending.empty()) {
    const std::wstring current = pending.back();
    pending.pop_back();

    Result<std::vector<FileInfo>> level = ListDirectory(current);
    if (!level.ok()) return level.status();

    for (FileInfo& info : level.value()) {
      const bool descend = info.is_directory && !info.is_reparse_point;
      if (descend) pending.push_back(info.full_path);
      result.push_back(std::move(info));
    }
  }
  return result;
}

}  // namespace zor::win
