// sevenzip_writer.h — создание архивов 7z.
//
// Главное отличие от ZIP — сплошные блоки. Файлы не сжимаются по одному:
// они складываются в один поток и сжимаются вместе, отчего похожие файлы
// сжимаются в разы лучше. Плата за это — чтобы достать десятый файл,
// распаковщику придётся пройти девять предыдущих.
//
// Поэтому добавление элемента только накапливает данные в памяти. Когда
// накопится столько, сколько задано в настройках, блок сжимается и уходит
// в файл. Файл, который сам больше блока, сжимается отдельным потоком, не
// попадая в память целиком.
//
// Оглавление пишется в конце и само сжимается: в нём лежат все имена, и
// у архива из сотни тысяч файлов это разница между мегабайтами и сотней
// килобайт.
//
// Пока не поддержано: шифрование, многотомные архивы, фильтры и методы
// кроме LZMA2 и копирования.

#pragma once

#include <cstdint>
#include <memory>
#include <string>

#include "zorcrate/archive/writer.h"
#include "zorcrate/io/stream.h"
#include "zorcrate/zorcrate_status.h"

namespace zorcrate::sevenzip {

using EntryRequest = ::zorcrate::EntryRequest;

struct WriteOptions {
  // Уровень сжатия: 0 — без сжатия (метод копирования), 1 — быстро,
  // 9 — плотно.
  int level = 6;

  // Размер словаря. Ноль означает «по уровню».
  uint64_t dictionary_size = 0;

  // Сколько данных собирать в один сплошной блок.
  //
  // Больше блок — лучше сжатие и дороже доступ к одному файлу. Значение
  // по умолчанию выбрано так, чтобы расход памяти при сжатии оставался
  // предсказуемым: блок держится в памяти целиком.
  uint64_t solid_block_size = 64ull << 20;

  // Сжимать оглавление. Выключать осмысленно только при отладке: так
  // имена файлов видно в архиве глазами.
  bool compress_header = true;
};

class SevenZipWriter : public ArchiveWriter {
 public:
  // Поток должен допускать возврат назад: подпись архива содержит
  // смещение оглавления, а оно известно только в конце.
  static Result<std::unique_ptr<SevenZipWriter>> Create(
      SeekableWriter* output, const WriteOptions& options);

  ~SevenZipWriter() override;

  SevenZipWriter(const SevenZipWriter&) = delete;
  SevenZipWriter& operator=(const SevenZipWriter&) = delete;

  Status AddFile(const EntryRequest& request, Reader* content) override;
  Status AddDirectory(const EntryRequest& request) override;
  Status AddSymlink(const EntryRequest& request,
                    const std::string& target) override;
  Status Finish() override;

  size_t entry_count() const override;

 private:
  class Impl;
  std::unique_ptr<Impl> impl_;

  explicit SevenZipWriter(std::unique_ptr<Impl> impl);
};

}  // namespace zorcrate::sevenzip
