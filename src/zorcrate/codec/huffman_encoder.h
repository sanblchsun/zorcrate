// huffman_encoder.h — построение кодов Хаффмана для deflate.
//
// Две особенности, из-за которых учебный алгоритм Хаффмана напрямую не
// подходит.
//
// 1. Формат ограничивает длину кода 15 битами, а алгоритм при сильно
//    неравномерных частотах может дать и 30. Такие длины приходится
//    укорачивать, перераспределяя их между символами: сжатие от этого
//    немного ухудшается, зато результат остаётся читаемым.
//
// 2. Набор кодов должен быть полным, иначе распаковщик отвергнет блок.
//    Когда используется один символ или ни одного, код приходится
//    достраивать искусственно.

#pragma once

#include <array>
#include <cstddef>
#include <cstdint>

#include "../zorcrate_status.h"

namespace zorcrate {

class HuffmanEncoder {
 public:
  static constexpr size_t kMaxSymbols = 288;
  static constexpr unsigned kMaxCodeLength = 15;

  // Строит коды по частотам символов. Символы с нулевой частотой получают
  // длину 0 и в поток не попадают.
  Status Build(const uint32_t* frequencies, size_t symbol_count,
               unsigned max_length = kMaxCodeLength);

  // Строит коды по заданным длинам, без подбора.
  //
  // Нужно для фиксированной таблицы deflate: её длины заданы стандартом
  // (8, 9, 7, 8 битов для разных диапазонов символов), и получить их
  // построением по частотам нельзя — вышла бы другая таблица, которую
  // распаковщик истолкует иначе.
  Status BuildFromLengths(const uint8_t* lengths, size_t symbol_count);

  uint16_t code(size_t symbol) const { return codes_[symbol]; }
  uint8_t length(size_t symbol) const { return lengths_[symbol]; }

  const uint8_t* lengths() const { return lengths_.data(); }
  size_t symbol_count() const { return symbol_count_; }

  // Сколько битов занял бы поток с такими частотами. По этой оценке
  // выбирается тип блока, без пробной записи.
  uint64_t EstimateBits(const uint32_t* frequencies) const;

 private:
  std::array<uint16_t, kMaxSymbols> codes_{};
  std::array<uint8_t, kMaxSymbols> lengths_{};
  size_t symbol_count_ = 0;
};

}  // namespace zorcrate
