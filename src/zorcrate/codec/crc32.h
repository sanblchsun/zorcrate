// crc32.h — CRC-32 по стандарту IEEE 802.3.
//
// Применяется в zip, gzip и 7z для проверки целостности. Полином 0xEDB88320
// (отражённый 0x04C11DB7), начальное и конечное значение — инверсия.

#pragma once

#include <cstddef>
#include <cstdint>

namespace zorcrate {

class Crc32 {
 public:
  void Update(const void* data, size_t size);

  uint32_t value() const { return ~state_; }

  void Reset() { state_ = 0xFFFFFFFFu; }

 private:
  uint32_t state_ = 0xFFFFFFFFu;
};

// Разовое вычисление.
uint32_t ComputeCrc32(const void* data, size_t size);

// Обновление значения одним байтом, без начальной и конечной инверсии.
//
// Нужно устаревшему шифрованию zip: оно использует преобразование CRC как
// часть генератора ключевого потока, причём именно в таком «сыром» виде.
uint32_t Crc32UpdateByte(uint32_t crc, uint8_t value);

}  // namespace zorcrate
