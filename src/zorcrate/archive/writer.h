// writer.h — интерфейс создания архива, одинаковый для всех форматов.
//
// Элементы добавляются по одному, а чем это обернётся внутри — дело
// формата. В ZIP каждый файл сжимается сам по себе и сразу уходит в
// поток. В 7z файлы объединяются в сплошной блок: добавление только
// накапливает данные, а сжатие происходит, когда блок набран, или при
// Finish. Поэтому интерфейс ничего не обещает о том, когда данные
// действительно попадут в файл, — только о том, что к концу Finish они
// там будут.

#pragma once

#include <cstdint>
#include <memory>
#include <optional>
#include <string>

#include "../io/stream.h"
#include "../zorcrate_status.h"
#include "entry.h"

namespace zorcrate {

// Описание добавляемого элемента.
struct EntryRequest {
  // Путь внутри архива: UTF-8, разделитель '/'. Обратные слэши и ведущие
  // слэши приводятся к допустимому виду автоматически.
  std::string path;

  EntryKind kind = EntryKind::kFile;

  // Размер содержимого, если он известен заранее.
  //
  // Нужен форматам, которые пишут его в заголовок перед самими данными
  // и не могут вернуться назад: так устроен tar. ZIP и 7z поле
  // не смотрят — они узнаю́т размер по ходу записи.
  std::optional<uint64_t> size;

  std::optional<Timestamp> modified;
  std::optional<uint32_t> unix_mode;
  std::optional<uint32_t> windows_attributes;

  // Комментарий к элементу. Есть только в ZIP; прочие форматы его
  // молча не записывают, потому что места для него у них нет.
  std::string comment;

  // Уровень сжатия для этого элемента; если не задан, берётся общий.
  // Для уже сжатых файлов разумно ставить 0: сжимать их повторно
  // бессмысленно, а время тратится.
  std::optional<int> level;
};

class ArchiveWriter {
 public:
  virtual ~ArchiveWriter() = default;

  // Добавляет файл, читая содержимое из потока до его конца.
  virtual Status AddFile(const EntryRequest& request, Reader* content) = 0;

  // Добавляет каталог.
  virtual Status AddDirectory(const EntryRequest& request) = 0;

  // Добавляет символическую ссылку: цель хранится как содержимое.
  virtual Status AddSymlink(const EntryRequest& request,
                            const std::string& target) = 0;

  // Записывает оглавление. Без этого вызова архив не является архивом.
  virtual Status Finish() = 0;

  virtual size_t entry_count() const = 0;
};

using ArchiveWriterPtr = std::unique_ptr<ArchiveWriter>;

}  // namespace zorcrate
