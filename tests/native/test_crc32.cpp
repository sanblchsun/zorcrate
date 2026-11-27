// CRC-32: проверяем по известным значениям из стандарта и на стыках,
// где реализация с обработкой по 8 байт переходит к побайтовой.

#include "framework.h"

#include <string>
#include <vector>

#include "zorcrate/codec/crc32.h"

ZORCRATE_TEST(Crc32_совпадает_с_известными_значениями) {
  // Контрольные значения для IEEE 802.3, они же у zlib и в zip.
  ZORCRATE_EXPECT_EQ(zorcrate::ComputeCrc32("", 0), uint32_t{0x00000000});
  ZORCRATE_EXPECT_EQ(zorcrate::ComputeCrc32("a", 1), uint32_t{0xE8B7BE43});
  ZORCRATE_EXPECT_EQ(zorcrate::ComputeCrc32("abc", 3), uint32_t{0x352441C2});
  ZORCRATE_EXPECT_EQ(zorcrate::ComputeCrc32("123456789", 9), uint32_t{0xCBF43926});
  const std::string alphabet = "abcdefghijklmnopqrstuvwxyz";
  ZORCRATE_EXPECT_EQ(zorcrate::ComputeCrc32(alphabet.data(), alphabet.size()),
                uint32_t{0x4C2750BD});
}

ZORCRATE_TEST(Crc32_по_частям_равен_целому) {
  std::vector<uint8_t> data(1000);
  for (size_t i = 0; i < data.size(); ++i) {
    data[i] = static_cast<uint8_t>((i * 7 + 3) & 0xFF);
  }

  const uint32_t whole = zorcrate::ComputeCrc32(data.data(), data.size());

  // Распаковка идёт порциями произвольного размера, поэтому накопление
  // обязано давать тот же результат при любой разбивке.
  for (const size_t chunk : {size_t{1}, size_t{3}, size_t{7}, size_t{8},
                             size_t{9}, size_t{64}, size_t{511}}) {
    zorcrate::Crc32 crc;
    for (size_t offset = 0; offset < data.size(); offset += chunk) {
      const size_t take = std::min(chunk, data.size() - offset);
      crc.Update(data.data() + offset, take);
    }
    ZORCRATE_EXPECT_EQ(crc.value(), whole);
  }
}

ZORCRATE_TEST(Crc32_на_длинах_вокруг_восьми_байт) {
  // Основной проход обрабатывает по 8 байт; стык с побайтовым хвостом —
  // самое вероятное место ошибки.
  std::vector<uint8_t> data(32);
  for (size_t i = 0; i < data.size(); ++i) {
    data[i] = static_cast<uint8_t>(i);
  }

  for (size_t length = 0; length <= data.size(); ++length) {
    zorcrate::Crc32 incremental;
    for (size_t i = 0; i < length; ++i) {
      incremental.Update(data.data() + i, 1);
    }
    ZORCRATE_EXPECT_EQ(zorcrate::ComputeCrc32(data.data(), length), incremental.value());
  }
}

ZORCRATE_TEST(Crc32_сбрасывается) {
  zorcrate::Crc32 crc;
  crc.Update("мусор", 10);
  crc.Reset();
  crc.Update("abc", 3);
  ZORCRATE_EXPECT_EQ(crc.value(), uint32_t{0x352441C2});
}
