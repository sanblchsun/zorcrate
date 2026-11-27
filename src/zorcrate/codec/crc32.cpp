#include "crc32.h"

#include <array>

namespace zorcrate {
namespace {

// Таблица на 8 срезов: обрабатывает по 8 байт за итерацию вместо одного.
// Для архиватора это не преждевременная оптимизация — CRC считается для
// каждого байта каждого распакованного файла.
using Table = std::array<std::array<uint32_t, 256>, 8>;

Table BuildTable() {
  constexpr uint32_t kPolynomial = 0xEDB88320u;
  Table table{};

  for (uint32_t i = 0; i < 256; ++i) {
    uint32_t value = i;
    for (int bit = 0; bit < 8; ++bit) {
      value = (value & 1) ? ((value >> 1) ^ kPolynomial) : (value >> 1);
    }
    table[0][i] = value;
  }

  for (uint32_t i = 0; i < 256; ++i) {
    for (size_t slice = 1; slice < 8; ++slice) {
      const uint32_t previous = table[slice - 1][i];
      table[slice][i] = (previous >> 8) ^ table[0][previous & 0xFF];
    }
  }
  return table;
}

const Table& GetTable() {
  static const Table table = BuildTable();
  return table;
}

}  // namespace

void Crc32::Update(const void* data, size_t size) {
  const Table& table = GetTable();
  const auto* p = static_cast<const uint8_t*>(data);
  uint32_t crc = state_;

  // Основной проход: по 8 байт.
  while (size >= 8) {
    crc ^= static_cast<uint32_t>(p[0]) | (static_cast<uint32_t>(p[1]) << 8) |
           (static_cast<uint32_t>(p[2]) << 16) |
           (static_cast<uint32_t>(p[3]) << 24);

    crc = table[7][crc & 0xFF] ^
          table[6][(crc >> 8) & 0xFF] ^
          table[5][(crc >> 16) & 0xFF] ^
          table[4][crc >> 24] ^
          table[3][p[4]] ^
          table[2][p[5]] ^
          table[1][p[6]] ^
          table[0][p[7]];

    p += 8;
    size -= 8;
  }

  while (size-- > 0) {
    crc = (crc >> 8) ^ table[0][(crc ^ *p++) & 0xFF];
  }

  state_ = crc;
}

uint32_t Crc32UpdateByte(uint32_t crc, uint8_t value) {
  return (crc >> 8) ^ GetTable()[0][(crc ^ value) & 0xFF];
}

uint32_t ComputeCrc32(const void* data, size_t size) {
  Crc32 crc;
  crc.Update(data, size);
  return crc.value();
}

}  // namespace zorcrate
