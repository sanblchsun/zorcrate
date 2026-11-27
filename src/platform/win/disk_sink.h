// disk_sink.h — запись распакованных файлов на диск.
//
// Здесь сходятся две обязанности, которые нельзя разделить: собственно
// запись и защита от опасных путей. Любое имя из архива проходит через
// SanitizeArchivePath, и результат присоединяется к целевому каталогу —
// выйти за его пределы невозможно.
//
// Отдельно решается, что делать с уже существующими файлами: молча
// перезаписывать чужие данные недопустимо, поэтому поведение задаётся явно.

#pragma once

#include <memory>
#include <string>
#include <vector>

#include "zorcrate/archive/reader.h"

namespace zorcrate::win {

// Как поступать с файлом, который уже есть на диске.
enum class OverwritePolicy {
  kAsk,        // спросить (обработчик задаётся отдельно)
  kOverwrite,  // перезаписать
  kSkip,       // пропустить
  kFail,       // прекратить с ошибкой
  kRename,     // распаковать под новым именем "имя (2).txt"
};

struct ExtractToDiskOptions {
  // Каталог, в который распаковывается архив. Создаётся при необходимости.
  std::wstring target_directory;

  OverwritePolicy overwrite = OverwritePolicy::kAsk;

  // Не создавать подкаталоги: все файлы попадают прямо в целевой каталог.
  bool flatten = false;

  // Восстанавливать время изменения файлов.
  bool restore_timestamps = true;

  // Восстанавливать атрибуты Windows: скрытый, только для чтения.
  bool restore_attributes = true;
};

// Что произошло с элементом — для итогового отчёта.
struct ExtractReport {
  size_t files_written = 0;
  size_t directories_created = 0;
  size_t skipped = 0;
  uint64_t bytes_written = 0;

  // Имена, которые пришлось изменить из-за опасного или недопустимого вида.
  // Их стоит показать: такие архивы либо повреждены, либо собраны со злым
  // умыслом.
  std::vector<std::string> adjusted_paths;

  std::vector<std::string> errors;
};

// Приёмник, пишущий содержимое архива на диск.
class DiskSink : public ExtractSink {
 public:
  // Обработчик вопроса о перезаписи. Возвращает выбранное действие.
  using OverwriteAsker =
      OverwritePolicy (*)(void* context, const std::wstring& existing_path,
                          const Entry& entry);

  // Обработчик хода выполнения: false прерывает операцию.
  using ProgressReporter = bool (*)(void* context, const Entry& entry,
                                    uint64_t done, uint64_t total);

  explicit DiskSink(const ExtractToDiskOptions& options);
  ~DiskSink() override;

  void SetOverwriteAsker(OverwriteAsker asker, void* context) {
    asker_ = asker;
    asker_context_ = context;
  }

  void SetProgressReporter(ProgressReporter reporter, void* context) {
    reporter_ = reporter;
    reporter_context_ = context;
  }

  Result<Writer*> BeginEntry(size_t index, const Entry& entry) override;
  Status EndEntry(size_t index, const Entry& entry,
                  const Status& result) override;
  bool ReportProgress(uint64_t done, uint64_t total) override;

  const ExtractReport& report() const { return report_; }

 private:
  class Impl;
  std::unique_ptr<Impl> impl_;

  ExtractToDiskOptions options_;
  ExtractReport report_;
  OverwriteAsker asker_ = nullptr;
  void* asker_context_ = nullptr;
  ProgressReporter reporter_ = nullptr;
  void* reporter_context_ = nullptr;
};

}  // namespace zorcrate::win
