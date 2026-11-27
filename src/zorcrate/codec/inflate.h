// inflate.h — распаковка deflate (RFC 1951), а также оболочек zlib
// (RFC 1950) и gzip (RFC 1952).
//
// Распаковка потоковая: данные читаются и отдаются порциями, в памяти
// держится только окно в 32 КБ. Это обязательное свойство для архиватора —
// иначе файл на несколько гигабайт пришлось бы разворачивать целиком
// в оперативной памяти.
//
// Формат используется в zip (метод 8), gzip, в cab под названием MSZIP и
// в 7z, поэтому реализация нужна прежде всех остальных кодеков.

#pragma once

#include <cstdint>
#include <memory>

#include "../io/stream.h"
#include "../zorcrate_status.h"
#include "deflate_format.h"

namespace zorcrate {

struct InflateOptions {
  DeflateWrapper wrapper = DeflateWrapper::kRaw;

  // Ожидаемый размер распакованных данных, если он известен из архива.
  // Служит предохранителем: распаковка прекращается при его превышении,
  // не дожидаясь конца потока.
  uint64_t output_limit = UINT64_MAX;

  // Проверять контрольную сумму оболочки (Adler-32 у zlib, CRC-32 у gzip).
  bool verify_checksum = true;

  // Deflate64 — он же enhanced deflate. От обычного отличается тремя
  // мелочами: окно 64 КБ вместо 32, два дополнительных кода расстояния и
  // последний код длины означает не 258 байт, а число в следующих
  // шестнадцати битах, то есть совпадение до 65538 байт.
  //
  // Применяется в 7z (метод 04 01 09) и zip (метод 9). Встречается редко:
  // создают его немногие программы, а читать умеют почти все.
  //
  // Это не надстройка: один и тот же поток в двух режимах даёт разное,
  // потому что код длины 285 означает в них не одно и то же. Поэтому режим
  // обязан задаваться форматом-контейнером, а не угадываться.
  bool deflate64 = false;

  // Начальный словарь: данные, на которые поток может ссылаться назад, но
  // которые в него самого не входят и наружу не выдаются.
  //
  // Нужен для MSZIP в cab: там каждый блок — отдельный поток deflate, но
  // окно продолжает предыдущий блок, и без словаря ссылки через границу
  // блока выглядели бы как повреждение данных.
  const uint8_t* dictionary = nullptr;
  size_t dictionary_size = 0;
};

struct InflateStats {
  uint64_t bytes_in = 0;   // сколько байт сжатых данных прочитано
  uint64_t bytes_out = 0;  // сколько байт записано

  // Сколько битов последнего прочитанного байта осталось неиспользованными.
  // Нужно в zip: за сжатым потоком сразу идут другие структуры архива, и
  // границу надо знать точно.
  unsigned trailing_bits = 0;
};

// Распаковывает поток из input в output.
Result<InflateStats> Inflate(Reader* input, Writer* output,
                             const InflateOptions& options);

// Вытягивающее чтение: распаковка идёт по запросу, порциями.
//
// Нужно формату 7z. Там элементы папки лежат одним потоком, и читатель
// архива забирает из него ровно столько, сколько занимает очередной файл;
// отдать всё сразу нельзя — папка бывает на несколько гигабайт.
//
// Оболочки zlib и gzip здесь не поддержаны: в 7z поток всегда без
// оболочки, а проверять контрольную сумму в конце может только тот, кто
// дочитал поток до конца, — для вытягивающего чтения это не гарантировано.
class InflateReader : public Reader {
 public:
  static Result<std::unique_ptr<InflateReader>> Create(
      Reader* source, const InflateOptions& options);

  ~InflateReader() override;

  InflateReader(const InflateReader&) = delete;
  InflateReader& operator=(const InflateReader&) = delete;

  Result<size_t> Read(void* buffer, size_t size) override;

 private:
  struct State;
  explicit InflateReader(std::unique_ptr<State> state);

  std::unique_ptr<State> state_;
};

}  // namespace zorcrate
