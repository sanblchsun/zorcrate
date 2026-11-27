// deflate.h — сжатие в формате deflate (RFC 1951).
//
// Сжатие потоковое: данные подаются порциями, в памяти держится окно
// в 32 КБ плюс буфер текущего блока. Для архиватора это обязательно — иначе
// нельзя заархивировать файл, не помещающийся в оперативную память.
//
// Устройство в двух словах. Данные разбираются на литералы и ссылки на
// повторы («такие же 7 байт были 300 байт назад»). Повторы ищутся по
// хеш-таблице трёхбайтовых последовательностей. Накопленные символы
// выводятся блоком, для которого строятся свои коды Хаффмана — так частым
// символам достаются короткие коды.

#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <vector>

#include "../io/stream.h"
#include "../zorcrate_status.h"
#include "bit_writer.h"
#include "deflate_format.h"
#include "huffman_encoder.h"

namespace zorcrate {

// Уровень сжатия: 0 — без сжатия, 1 — быстро, 9 — максимально плотно.
// Значения совпадают по смыслу с принятыми в других архиваторах.
struct DeflateOptions {
  int level = 6;
  DeflateWrapper wrapper = DeflateWrapper::kRaw;
};

class Deflater {
 public:
  Deflater(Writer* output, const DeflateOptions& options);
  ~Deflater();

  Deflater(const Deflater&) = delete;
  Deflater& operator=(const Deflater&) = delete;

  // Подаёт очередную порцию данных.
  Status Write(const void* data, size_t size);

  // Завершает поток: выводит остаток и, при необходимости, контрольную
  // сумму оболочки.
  Status Finish();

  uint64_t bytes_in() const;
  uint64_t bytes_out() const;

 private:
  class Impl;
  std::unique_ptr<Impl> impl_;
};

// Сжимает поток целиком. Удобно, когда данные уже есть в виде потока.
Status Deflate(Reader* input, Writer* output, const DeflateOptions& options);

// Поток записи, сжимающий всё, что в него пишут.
//
// Нужен там, где формат пишется строго вперёд и может быть обёрнут
// сжатием: так получается tar.gz — tar пишется прямо в сжимающий поток,
// без временного файла и без удержания архива в памяти.
class DeflatingWriter : public Writer {
 public:
  DeflatingWriter(Writer* output, const DeflateOptions& options)
      : deflater_(output, options) {}

  Status Write(const void* data, size_t size) override {
    return deflater_.Write(data, size);
  }

  // Дописывает остаток и оболочку. Обязателен: без него поток неполон,
  // а у gzip не будет ни контрольной суммы, ни размера.
  Status Finish() { return deflater_.Finish(); }

 private:
  Deflater deflater_;
};

}  // namespace zorcrate
