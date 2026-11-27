// zip_writer.h — создание архивов ZIP.
//
// Поддержано: методы Store и Deflate, надстройка ZIP64 по необходимости,
// имена в UTF-8, время с точностью до секунды, права POSIX и атрибуты
// Windows, комментарии.
//
// Локальный заголовок записывается дважды: сначала с нулевыми размерами,
// а после сжатия данных переписывается настоящими значениями. Иначе
// пришлось бы либо держать весь файл в памяти до записи, либо выносить
// размеры в описатель за данными — а описатель понимают не все программы.

#pragma once

#include <memory>
#include <optional>
#include <string>

#include "zorcrate/archive/entry.h"
#include "zorcrate/archive/writer.h"
#include "zorcrate/io/stream.h"
#include "zorcrate/zorcrate_status.h"
#include "zip_crypto.h"

namespace zorcrate::zip {

// Описание элемента теперь общее для всех форматов: один и тот же запрос
// годится и для zip, и для 7z.
using EntryRequest = ::zorcrate::EntryRequest;

struct WriteOptions {
  // Уровень сжатия: 0 — без сжатия, 1 — быстро, 9 — плотно.
  int level = 6;

  // Записывать структуры ZIP64 всегда, а не только когда величины не
  // вмещаются. Нужно, когда размер данных заранее неизвестен.
  bool force_zip64 = false;

  // Не тратить время на сжатие того, что уже сжато: видео, фотографий,
  // музыки, готовых архивов. Такие файлы сохраняются как есть.
  //
  // Выигрыш в размере от повторного сжатия измеряется процентами, а время
  // работы оно увеличивает заметно — особенно когда упирается в диск.
  bool skip_compressed = true;

  std::string comment;

  // Пароль. Пустой означает архив без шифрования.
  //
  // Шифруется только содержимое файлов: имена, размеры и структура архива
  // остаются открытыми — так устроен сам формат, и обойти это нельзя.
  std::string password;

  // Стойкость шифрования. Применяется только при заданном пароле.
  //
  // Устаревший способ PKWARE намеренно не поддерживается при записи: он
  // вскрывается за минуты, и создавать новые такие архивы незачем.
  AesStrength aes_strength = AesStrength::kAes256;
};

class ZipWriter : public ArchiveWriter {
 public:
  // Поток должен допускать возврат назад: заголовки переписываются.
  static Result<std::unique_ptr<ZipWriter>> Create(SeekableWriter* output,
                                                   const WriteOptions& options);

  ~ZipWriter() override;

  ZipWriter(const ZipWriter&) = delete;
  ZipWriter& operator=(const ZipWriter&) = delete;

  // Добавляет файл, читая содержимое из потока до его конца.
  Status AddFile(const EntryRequest& request, Reader* content) override;

  // Добавляет файл с содержимым в памяти.
  Status AddFile(const EntryRequest& request, const void* data, size_t size);

  // Добавляет каталог. В ZIP это запись нулевой длины с именем,
  // завершающимся слэшем.
  Status AddDirectory(const EntryRequest& request) override;

  // Добавляет символическую ссылку: её цель хранится как содержимое файла,
  // а признак — в правах POSIX.
  Status AddSymlink(const EntryRequest& request,
                    const std::string& target) override;

  // Записывает оглавление и запись конца архива. Без этого вызова архив
  // не является архивом.
  Status Finish() override;

  size_t entry_count() const override;

 private:
  class Impl;
  std::unique_ptr<Impl> impl_;

  explicit ZipWriter(std::unique_ptr<Impl> impl);
};

}  // namespace zorcrate::zip
