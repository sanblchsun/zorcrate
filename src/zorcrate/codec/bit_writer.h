// bit_writer.h — запись битовых полей, младшими битами вперёд.
//
// Порядок обратен чтению: значения укладываются в байт от младшего бита,
// а коды Хаффмана — наоборот, от старшего. Поэтому для кодов есть отдельная
// операция, которая обращает биты при записи.

#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

#include "../io/stream.h"
#include "../zorcrate_status.h"

namespace zorcrate {

class BitWriter {
 public:
  explicit BitWriter(Writer* output) : output_(output) {
    buffer_.reserve(kFlushThreshold + 64);
  }

  // Записывает count младших битов значения.
  Status WriteBits(uint32_t value, unsigned count);

  // Записывает код Хаффмана: биты идут от старшего, поэтому значение
  // обращается. Длина кода не превышает 15 битов.
  Status WriteCode(uint16_t code, unsigned length);

  // Дополняет нулями до границы байта. Нужно перед несжатым блоком и
  // в конце потока.
  Status AlignToByte();

  // Записывает байты подряд. Требует выравнивания по байту.
  Status WriteBytes(const void* data, size_t size);

  // Досылает остаток наружу.
  Status Finish();

  // Сколько байт уже отправлено или ждёт отправки.
  uint64_t bytes_written() const {
    return flushed_bytes_ + buffer_.size();
  }

 private:
  Status FlushIfNeeded();

  // Порог отправки: меньше — лишние вызовы приёмника, больше — лишняя
  // память без выигрыша.
  static constexpr size_t kFlushThreshold = 256 * 1024;

  Writer* output_;
  std::vector<uint8_t> buffer_;

  uint64_t bit_buffer_ = 0;
  unsigned bit_count_ = 0;
  uint64_t flushed_bytes_ = 0;
};

// Обращает порядок битов в значении. Нужно и при построении кодов.
inline uint16_t ReverseCodeBits(uint16_t value, unsigned bit_count) {
  uint16_t result = 0;
  for (unsigned i = 0; i < bit_count; ++i) {
    // Приведение к беззнаковому до сдвига: иначе uint16_t повышается до
    // int, и смешение знакового с беззнаковым даёт предупреждение.
    result = static_cast<uint16_t>((static_cast<unsigned>(result) << 1) |
                                   ((value >> i) & 1u));
  }
  return result;
}

}  // namespace zorcrate
