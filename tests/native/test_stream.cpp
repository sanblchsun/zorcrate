// Потоки: от их аккуратности зависит разбор любого формата.

#include "framework.h"

#include <cstring>
#include <string>
#include <vector>

#include "zorcrate/io/stream.h"

namespace {

std::vector<uint8_t> MakeBytes(size_t count) {
  std::vector<uint8_t> data(count);
  for (size_t i = 0; i < count; ++i) {
    data[i] = static_cast<uint8_t>(i & 0xFF);
  }
  return data;
}

}  // namespace

ZORCRATE_TEST(MemoryReader_читает_последовательно) {
  const auto data = MakeBytes(300);
  zorcrate::MemoryReader reader(data);

  uint8_t buf[100] = {};
  auto got = reader.Read(buf, sizeof(buf));
  ZORCRATE_EXPECT_TRUE(got.ok());
  ZORCRATE_EXPECT_EQ(got.value(), size_t{100});
  ZORCRATE_EXPECT_EQ(reader.Position(), uint64_t{100});
  ZORCRATE_EXPECT_EQ(buf[0], uint8_t{0});
  ZORCRATE_EXPECT_EQ(buf[99], uint8_t{99});
}

ZORCRATE_TEST(MemoryReader_на_конце_отдаёт_ноль) {
  const auto data = MakeBytes(10);
  zorcrate::MemoryReader reader(data);

  uint8_t buf[32] = {};
  auto first = reader.Read(buf, sizeof(buf));
  ZORCRATE_EXPECT_EQ(first.value(), size_t{10});   // частичное чтение — норма

  auto second = reader.Read(buf, sizeof(buf));
  ZORCRATE_EXPECT_TRUE(second.ok());
  ZORCRATE_EXPECT_EQ(second.value(), size_t{0});   // признак конца данных
}

ZORCRATE_TEST(ReadExact_на_нехватке_данных_сообщает_об_обрыве) {
  const auto data = MakeBytes(10);
  zorcrate::MemoryReader reader(data);

  uint8_t buf[32] = {};
  // Для заголовка нехватка данных всегда означает повреждение.
  ZORCRATE_EXPECT_ERROR(reader.ReadExact(buf, sizeof(buf)),
                   zorcrate::Error::kUnexpectedEnd);
}

ZORCRATE_TEST(Seek_на_конец_допустим_а_за_конец_нет) {
  const auto data = MakeBytes(10);
  zorcrate::MemoryReader reader(data);

  ZORCRATE_EXPECT_OK(reader.Seek(10));   // так проверяют, что данные кончились
  ZORCRATE_EXPECT_ERROR(reader.Seek(11), zorcrate::Error::kIoSeek);
}

ZORCRATE_TEST(ReadExactAt_читает_по_смещению) {
  const auto data = MakeBytes(300);
  zorcrate::MemoryReader reader(data);

  uint8_t buf[4] = {};
  ZORCRATE_EXPECT_OK(reader.ReadExactAt(256, buf, sizeof(buf)));
  ZORCRATE_EXPECT_EQ(buf[0], uint8_t{0});    // 256 & 0xFF
  ZORCRATE_EXPECT_EQ(buf[1], uint8_t{1});
}

ZORCRATE_TEST(Skip_за_конец_данных_отвергается) {
  const auto data = MakeBytes(10);
  zorcrate::MemoryReader reader(data);
  // Повреждённый архив с огромным полем длины не должен увести разбор
  // в пустоту.
  ZORCRATE_EXPECT_ERROR(reader.Skip(1000), zorcrate::Error::kUnexpectedEnd);
}

ZORCRATE_TEST(LimitedReader_не_выпускает_за_границу_элемента) {
  const auto data = MakeBytes(100);
  zorcrate::MemoryReader source(data);
  zorcrate::LimitedReader limited(&source, 30);

  uint8_t buf[100] = {};
  auto got = limited.Read(buf, sizeof(buf));
  ZORCRATE_EXPECT_EQ(got.value(), size_t{30});   // отдал ровно своё окно
  ZORCRATE_EXPECT_EQ(limited.remaining(), uint64_t{0});

  auto after = limited.Read(buf, sizeof(buf));
  ZORCRATE_EXPECT_EQ(after.value(), size_t{0});  // дальше — конец
}

ZORCRATE_TEST(MemoryWriter_накапливает_данные) {
  zorcrate::MemoryWriter writer;
  ZORCRATE_EXPECT_OK(writer.Write("abc", 3));
  ZORCRATE_EXPECT_OK(writer.Write("de", 2));
  ZORCRATE_EXPECT_EQ(writer.data().size(), size_t{5});
  ZORCRATE_EXPECT_EQ(std::string(writer.data().begin(), writer.data().end()),
                std::string("abcde"));
}

ZORCRATE_TEST(NullWriter_только_считает) {
  zorcrate::NullWriter writer;
  ZORCRATE_EXPECT_OK(writer.Write("12345", 5));
  ZORCRATE_EXPECT_OK(writer.Write("67", 2));
  ZORCRATE_EXPECT_EQ(writer.written(), uint64_t{7});
}

ZORCRATE_TEST(Чтение_чисел_не_зависит_от_порядка_байт_машины) {
  const uint8_t bytes[8] = {0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08};

  ZORCRATE_EXPECT_EQ(zorcrate::ReadLe16(bytes), uint16_t{0x0201});
  ZORCRATE_EXPECT_EQ(zorcrate::ReadLe32(bytes), uint32_t{0x04030201});
  ZORCRATE_EXPECT_EQ(zorcrate::ReadLe64(bytes), uint64_t{0x0807060504030201ull});

  ZORCRATE_EXPECT_EQ(zorcrate::ReadBe16(bytes), uint16_t{0x0102});
  ZORCRATE_EXPECT_EQ(zorcrate::ReadBe32(bytes), uint32_t{0x01020304});
  ZORCRATE_EXPECT_EQ(zorcrate::ReadBe64(bytes), uint64_t{0x0102030405060708ull});
}

ZORCRATE_TEST(Запись_чисел_обратима) {
  uint8_t buf[8] = {};

  zorcrate::WriteLe16(buf, 0xABCD);
  ZORCRATE_EXPECT_EQ(zorcrate::ReadLe16(buf), uint16_t{0xABCD});

  zorcrate::WriteLe32(buf, 0xDEADBEEF);
  ZORCRATE_EXPECT_EQ(zorcrate::ReadLe32(buf), uint32_t{0xDEADBEEF});

  // Размеры в zip64 и 7z — 64-битные, усечение здесь означало бы порчу
  // архивов больше 4 ГБ.
  zorcrate::WriteLe64(buf, 0x0123456789ABCDEFull);
  ZORCRATE_EXPECT_EQ(zorcrate::ReadLe64(buf), uint64_t{0x0123456789ABCDEFull});
}
