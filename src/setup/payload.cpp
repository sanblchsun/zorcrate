#include "setup/payload.h"

#include <windows.h>

#include "platform/win/disk_sink.h"
#include "platform/win/fs.h"
#include "zorcrate/archive/path.h"
#include "zorcrate/format/zip/zip_reader.h"
#include "zorcrate/io/stream.h"

namespace zorcrate::setup {
namespace {

struct Blob {
  const uint8_t* data = nullptr;
  size_t size = 0;
};

// Груз — ресурс RCDATA номер 1, см. zorcrate-setup.rc.in.
Result<Blob> FindPayload() {
  HRSRC found = FindResourceW(nullptr, MAKEINTRESOURCEW(1), RT_RCDATA);
  if (found == nullptr) {
    return Fail(Error::kInternal,
                "в установщике нет поставляемых файлов: он собран без груза");
  }
  const DWORD size = SizeofResource(nullptr, found);
  HGLOBAL loaded = LoadResource(nullptr, found);
  if (loaded == nullptr || size == 0) {
    return Fail(Error::kIoRead, "не удалось прочитать груз установщика");
  }
  const void* data = LockResource(loaded);
  if (data == nullptr) {
    return Fail(Error::kIoRead, "не удалось получить груз установщика");
  }
  // Освобождать нечего: ресурс — часть образа программы в памяти, и
  // FreeResource на Win32 не делает ничего уже двадцать лет.
  return Blob{static_cast<const uint8_t*>(data), size};
}

// Относительный путь в том виде, в каком он лёг на диск: тот же
// обезвреженный путь, что получит DiskSink, но с разделителем Windows.
std::wstring DiskRelative(const std::string& archive_path) {
  const SanitizedPath safe = SanitizeArchivePath(archive_path);
  if (!safe.ok()) return std::wstring();
  std::wstring relative = zorcrate::win::Utf8ToWide(safe.value);
  for (wchar_t& symbol : relative) {
    if (symbol == L'/') symbol = L'\\';
  }
  return relative;
}

struct ProgressBridge {
  ProgressFn function = nullptr;
  void* context = nullptr;
  std::wstring name;
};

bool ReportProgress(void* context, const Entry& entry, uint64_t done,
                    uint64_t total) {
  auto* bridge = static_cast<ProgressBridge*>(context);
  if (bridge == nullptr || bridge->function == nullptr) return true;
  bridge->name = zorcrate::win::Utf8ToWide(entry.path);
  return bridge->function(bridge->context, bridge->name, done, total);
}

}  // namespace

bool HasPayload() { return FindPayload().ok(); }

Result<uint64_t> PayloadSize() {
  auto blob = FindPayload();
  if (!blob.ok()) return blob.status();

  MemoryReader source(blob.value().data, blob.value().size);
  auto archive = zorcrate::zip::Open(&source, OpenOptions());
  if (!archive.ok()) return archive.status();

  uint64_t total = 0;
  for (size_t i = 0; i < archive.value()->EntryCount(); ++i) {
    total += archive.value()->EntryAt(i).size;
  }
  return total;
}

Result<std::vector<std::wstring>> ExtractPayload(const std::wstring& directory,
                                                 ProgressFn progress,
                                                 void* context) {
  auto blob = FindPayload();
  if (!blob.ok()) return blob.status();

  MemoryReader source(blob.value().data, blob.value().size);
  auto archive = zorcrate::zip::Open(&source, OpenOptions());
  if (!archive.ok()) return archive.status();

  zorcrate::win::ExtractToDiskOptions options;
  options.target_directory = directory;
  // Установка поверх прежней — обычное дело: это и есть обновление.
  options.overwrite = zorcrate::win::OverwritePolicy::kOverwrite;
  options.restore_timestamps = true;
  options.restore_attributes = false;

  zorcrate::win::DiskSink sink(options);
  ProgressBridge bridge{progress, context, std::wstring()};
  sink.SetProgressReporter(&ReportProgress, &bridge);

  ZORCRATE_RETURN_IF_ERROR(archive.value()->Extract({}, &sink));

  // О неудавшихся файлах распаковка сообщает не отказом, а списком: для
  // обычного архива это верно — десять испорченных файлов из тысячи не
  // причина бросать остальные. Для установки не годится вовсе:
  // поставленный выпуск наполовину хуже честного отказа. Так и
  // пропадала zorcrate-shell.dll, занятая Проводником, — установщик
  // сообщал об успехе, а библиотека оставалась от прежнего выпуска.
  if (!sink.report().errors.empty()) {
    return Fail(Error::kIoWrite,
                "при установке не записан файл: " + sink.report().errors[0]);
  }

  std::vector<std::wstring> written;
  for (size_t i = 0; i < archive.value()->EntryCount(); ++i) {
    const Entry& entry = archive.value()->EntryAt(i);
    if (entry.is_dir()) continue;
    const std::wstring relative = DiskRelative(entry.path);
    if (!relative.empty()) written.push_back(relative);
  }
  return written;
}

}  // namespace zorcrate::setup
