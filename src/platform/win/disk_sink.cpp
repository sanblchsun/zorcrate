#include "disk_sink.h"

#include <windows.h>

#include "fs.h"
#include "zorcrate/archive/path.h"

namespace zorcrate::win {
namespace {

// Преобразует метку времени в формат Windows.
FILETIME ToFileTime(const Timestamp& stamp) {
  // Разница между эпохами 1601 и 1970 годов в сотнях наносекунд.
  constexpr int64_t kEpochDifference = 116444736000000000ll;

  const int64_t ticks = kEpochDifference + stamp.unix_seconds * 10000000ll +
                        static_cast<int64_t>(stamp.nanoseconds) / 100;

  FILETIME result;
  result.dwLowDateTime = static_cast<DWORD>(ticks & 0xFFFFFFFF);
  result.dwHighDateTime = static_cast<DWORD>(ticks >> 32);
  return result;
}

// Подбирает свободное имя вида "файл (2).txt".
std::wstring MakeUniquePath(const std::wstring& path) {
  const size_t dot = path.find_last_of(L'.');
  const size_t slash = path.find_last_of(L"\\/");
  // Точка должна относиться к имени файла, а не к каталогу выше.
  const bool has_extension = dot != std::wstring::npos &&
                             (slash == std::wstring::npos || dot > slash);

  const std::wstring stem = has_extension ? path.substr(0, dot) : path;
  const std::wstring extension = has_extension ? path.substr(dot) : L"";

  for (int number = 2; number < 10000; ++number) {
    const std::wstring candidate =
        stem + L" (" + std::to_wstring(number) + L")" + extension;
    if (!PathExists(candidate)) return candidate;
  }
  return path;
}

}  // namespace

// --------------------------------------------------------------------------

class DiskSink::Impl {
 public:
  // Поток текущего файла; живёт между BeginEntry и EndEntry.
  WriterPtr writer;
  std::wstring current_path;
  bool skip_current = false;
  // Элемент, который обрабатывается сейчас: нужен, чтобы сообщать его имя
  // вместе с ходом выполнения.
  Entry current_entry;
};

DiskSink::DiskSink(const ExtractToDiskOptions& options)
    : impl_(std::make_unique<Impl>()), options_(options) {}

DiskSink::~DiskSink() = default;

Result<Writer*> DiskSink::BeginEntry(size_t index, const Entry& entry) {
  (void)index;
  impl_->writer.reset();
  impl_->current_path.clear();
  impl_->skip_current = false;
  impl_->current_entry = entry;

  // Единственное место, где путь из архива превращается в путь на диске.
  const SanitizedPath safe = SanitizeArchivePath(entry.path);
  if (!safe.ok()) {
    report_.errors.push_back("пропущен элемент с непригодным именем \"" +
                             entry.path + "\"");
    ++report_.skipped;
    return nullptr;
  }
  if (safe.was_modified()) {
    report_.adjusted_paths.push_back(entry.path + " -> " + safe.value +
                                     " (" + DescribePathIssues(safe.issues) +
                                     ")");
  }

  std::string relative = safe.value;
  if (options_.flatten) {
    // Только имя файла, без каталогов.
    const size_t slash = relative.find_last_of('/');
    if (slash != std::string::npos) relative = relative.substr(slash + 1);
    if (relative.empty()) {
      ++report_.skipped;
      return nullptr;
    }
  }

  std::wstring full_path =
      ResolveOutputPath(options_.target_directory, relative);

  if (entry.is_dir()) {
    if (!CreateDirectories(full_path)) {
      report_.errors.push_back("не удалось создать каталог \"" + safe.value +
                               "\"");
      return nullptr;
    }
    ++report_.directories_created;
    return nullptr;   // у каталога нет содержимого
  }

  if (!entry.has_content()) {
    // Ссылки и особые файлы: содержимого нет, воссоздание ссылок требует
    // отдельных прав и пока не делается.
    ++report_.skipped;
    return nullptr;
  }

  // Каталоги для файла могли не быть объявлены в архиве отдельными записями.
  const std::wstring parent = ParentDirectory(full_path);
  if (!parent.empty() && !IsDirectory(parent)) {
    if (!CreateDirectories(parent)) {
      report_.errors.push_back("не удалось создать каталог для \"" +
                               safe.value + "\"");
      return nullptr;
    }
  }

  if (PathExists(full_path)) {
    OverwritePolicy decision = options_.overwrite;
    if (decision == OverwritePolicy::kAsk) {
      decision = asker_ != nullptr
                     ? asker_(asker_context_, full_path, entry)
                     // Без обработчика вопроса молча перезаписывать нельзя.
                     : OverwritePolicy::kSkip;
    }

    switch (decision) {
      case OverwritePolicy::kSkip:
      case OverwritePolicy::kAsk:
        ++report_.skipped;
        return nullptr;
      case OverwritePolicy::kFail:
        return Fail(Error::kIoWrite,
                    "файл \"" + safe.value + "\" уже существует");
      case OverwritePolicy::kRename:
        full_path = MakeUniquePath(full_path);
        break;
      case OverwritePolicy::kOverwrite:
        // Файл только для чтения иначе не перезаписать.
        SetFileAttributesW(ToExtendedPath(full_path).c_str(),
                           FILE_ATTRIBUTE_NORMAL);
        break;
    }
  }

  Result<WriterPtr> writer = CreateFileWriter(full_path);
  if (!writer.ok()) {
    report_.errors.push_back(writer.status().message());
    return nullptr;
  }

  impl_->writer = std::move(writer.value());
  impl_->current_path = full_path;
  return impl_->writer.get();
}

Status DiskSink::EndEntry(size_t index, const Entry& entry,
                          const Status& result) {
  (void)index;

  if (impl_->writer == nullptr) return Status::Ok();

  // Поток закрывается здесь: атрибуты и время ставятся уже закрытому файлу.
  ZORCRATE_UNUSED_OK(impl_->writer->Flush());
  impl_->writer.reset();

  if (!result.ok()) {
    // Частично записанный файл удаляем: оставлять обрезанные данные под
    // правильным именем опаснее, чем не оставлять ничего.
    DeleteFileW(ToExtendedPath(impl_->current_path).c_str());
    report_.errors.push_back(entry.path + ": " + result.message());
    return Status::Ok();
  }

  ++report_.files_written;
  report_.bytes_written += entry.size;

  if (options_.restore_timestamps && entry.modified) {
    HANDLE handle = CreateFileW(
        ToExtendedPath(impl_->current_path).c_str(), FILE_WRITE_ATTRIBUTES,
        FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING,
        FILE_ATTRIBUTE_NORMAL, nullptr);
    if (handle != INVALID_HANDLE_VALUE) {
      const FILETIME modified = ToFileTime(*entry.modified);
      const FILETIME created =
          entry.created ? ToFileTime(*entry.created) : modified;
      const FILETIME accessed =
          entry.accessed ? ToFileTime(*entry.accessed) : modified;
      SetFileTime(handle, &created, &accessed, &modified);
      CloseHandle(handle);
    }
  }

  if (options_.restore_attributes && entry.windows_attributes) {
    // Из архива берём только безобидные признаки: прочие биты могли
    // прийти из другой системы и означать не то.
    constexpr DWORD kAllowed = FILE_ATTRIBUTE_READONLY |
                               FILE_ATTRIBUTE_HIDDEN |
                               FILE_ATTRIBUTE_SYSTEM |
                               FILE_ATTRIBUTE_ARCHIVE;
    const DWORD attributes = *entry.windows_attributes & kAllowed;
    if (attributes != 0) {
      SetFileAttributesW(ToExtendedPath(impl_->current_path).c_str(),
                         attributes);
    }
  } else if (options_.restore_attributes && entry.unix_mode) {
    // Отсутствие права на запись переносим в признак «только для чтения»:
    // это ближайшее соответствие между системами.
    constexpr uint32_t kWriteBits = 0222;
    if ((*entry.unix_mode & kWriteBits) == 0) {
      SetFileAttributesW(ToExtendedPath(impl_->current_path).c_str(),
                         FILE_ATTRIBUTE_READONLY);
    }
  }

  return Status::Ok();
}

bool DiskSink::ReportProgress(uint64_t done, uint64_t total) {
  if (reporter_ == nullptr) return true;
  // Передаём обрабатываемый элемент: без его имени показывать ход работы
  // почти бессмысленно — непонятно, на чём программа задержалась.
  return reporter_(reporter_context_, impl_->current_entry, done, total);
}

}  // namespace zorcrate::win
