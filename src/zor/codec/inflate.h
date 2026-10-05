// inflate.h — распаковка deflate (RFC 1951), а также оболочек zlib
// (RFC 1950) и gzip (RFC 1952).
//
// Распаковка потоковая: данные читаются и отдаются порциями, в памяти
// держится только окно в 32 КБ. Это обязательное свойство для архиватора —
// иначе файл на несколько гигабайт пришлось бы разворачивать целиком
// в оперативной памяти.
//
// Формат используется в zip (метод 8), gzip, а также в cab под названием
// MSZIP, поэтому реализация нужна прежде всех остальных кодеков.

#pragma once

#include <cstdint>

#include "../io/stream.h"
#include "../zor_status.h"
#include "deflate_format.h"

namespace zor {

struct InflateOptions {
  DeflateWrapper wrapper = DeflateWrapper::kRaw;

  // Ожидаемый размер распакованных данных, если он известен из архива.
  // Служит предохранителем: распаковка прекращается при его превышении,
  // не дожидаясь конца потока.
  uint64_t output_limit = UINT64_MAX;

  // Проверять контрольную сумму оболочки (Adler-32 у zlib, CRC-32 у gzip).
  bool verify_checksum = true;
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

}  // namespace zor
