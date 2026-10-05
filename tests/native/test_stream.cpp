// Потоки: от их аккуратности зависит разбор любого формата.

#include "framework.h"

#include <cstring>
#include <string>
#include <vector>

#include "zor/io/stream.h"

namespace {

std::vector<uint8_t> MakeBytes(size_t count) {
  std::vector<uint8_t> data(count);
  for (size_t i = 0; i < count; ++i) {
    data[i] = static_cast<uint8_t>(i & 0xFF);
  }
  return data;
}

}  // namespace

ZOR_TEST(MemoryReader_читает_последовательно) {
  const auto data = MakeBytes(300);
  zor::MemoryReader reader(data);

  uint8_t buf[100] = {};
  auto got = reader.Read(buf, sizeof(buf));
  ZOR_EXPECT_TRUE(got.ok());
  ZOR_EXPECT_EQ(got.value(), size_t{100});
  ZOR_EXPECT_EQ(reader.Position(), uint64_t{100});
  ZOR_EXPECT_EQ(buf[0], uint8_t{0});
  ZOR_EXPECT_EQ(buf[99], uint8_t{99});
}

ZOR_TEST(MemoryReader_на_конце_отдаёт_ноль) {
  const auto data = MakeBytes(10);
  zor::MemoryReader reader(data);

  uint8_t buf[32] = {};
  auto first = reader.Read(buf, sizeof(buf));
  ZOR_EXPECT_EQ(first.value(), size_t{10});   // частичное чтение — норма

  auto second = reader.Read(buf, sizeof(buf));
  ZOR_EXPECT_TRUE(second.ok());
  ZOR_EXPECT_EQ(second.value(), size_t{0});   // признак конца данных
}

ZOR_TEST(ReadExact_на_нехватке_данных_сообщает_об_обрыве) {
  const auto data = MakeBytes(10);
  zor::MemoryReader reader(data);

  uint8_t buf[32] = {};
  // Для заголовка нехватка данных всегда означает повреждение.
  ZOR_EXPECT_ERROR(reader.ReadExact(buf, sizeof(buf)),
                   zor::Error::kUnexpectedEnd);
}

ZOR_TEST(Seek_на_конец_допустим_а_за_конец_нет) {
  const auto data = MakeBytes(10);
  zor::MemoryReader reader(data);

  ZOR_EXPECT_OK(reader.Seek(10));   // так проверяют, что данные кончились
  ZOR_EXPECT_ERROR(reader.Seek(11), zor::Error::kIoSeek);
}

ZOR_TEST(ReadExactAt_читает_по_смещению) {
  const auto data = MakeBytes(300);
  zor::MemoryReader reader(data);

  uint8_t buf[4] = {};
  ZOR_EXPECT_OK(reader.ReadExactAt(256, buf, sizeof(buf)));
  ZOR_EXPECT_EQ(buf[0], uint8_t{0});    // 256 & 0xFF
  ZOR_EXPECT_EQ(buf[1], uint8_t{1});
}

ZOR_TEST(Skip_за_конец_данных_отвергается) {
  const auto data = MakeBytes(10);
  zor::MemoryReader reader(data);
  // Повреждённый архив с огромным полем длины не должен увести разбор
  // в пустоту.
  ZOR_EXPECT_ERROR(reader.Skip(1000), zor::Error::kUnexpectedEnd);
}

ZOR_TEST(LimitedReader_не_выпускает_за_границу_элемента) {
  const auto data = MakeBytes(100);
  zor::MemoryReader source(data);
  zor::LimitedReader limited(&source, 30);

  uint8_t buf[100] = {};
  auto got = limited.Read(buf, sizeof(buf));
  ZOR_EXPECT_EQ(got.value(), size_t{30});   // отдал ровно своё окно
  ZOR_EXPECT_EQ(limited.remaining(), uint64_t{0});

  auto after = limited.Read(buf, sizeof(buf));
  ZOR_EXPECT_EQ(after.value(), size_t{0});  // дальше — конец
}

ZOR_TEST(MemoryWriter_накапливает_данные) {
  zor::MemoryWriter writer;
  ZOR_EXPECT_OK(writer.Write("abc", 3));
  ZOR_EXPECT_OK(writer.Write("de", 2));
  ZOR_EXPECT_EQ(writer.data().size(), size_t{5});
  ZOR_EXPECT_EQ(std::string(writer.data().begin(), writer.data().end()),
                std::string("abcde"));
}

ZOR_TEST(NullWriter_только_считает) {
  zor::NullWriter writer;
  ZOR_EXPECT_OK(writer.Write("12345", 5));
  ZOR_EXPECT_OK(writer.Write("67", 2));
  ZOR_EXPECT_EQ(writer.written(), uint64_t{7});
}

ZOR_TEST(Чтение_чисел_не_зависит_от_порядка_байт_машины) {
  const uint8_t bytes[8] = {0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08};

  ZOR_EXPECT_EQ(zor::ReadLe16(bytes), uint16_t{0x0201});
  ZOR_EXPECT_EQ(zor::ReadLe32(bytes), uint32_t{0x04030201});
  ZOR_EXPECT_EQ(zor::ReadLe64(bytes), uint64_t{0x0807060504030201ull});

  ZOR_EXPECT_EQ(zor::ReadBe16(bytes), uint16_t{0x0102});
  ZOR_EXPECT_EQ(zor::ReadBe32(bytes), uint32_t{0x01020304});
  ZOR_EXPECT_EQ(zor::ReadBe64(bytes), uint64_t{0x0102030405060708ull});
}

ZOR_TEST(Запись_чисел_обратима) {
  uint8_t buf[8] = {};

  zor::WriteLe16(buf, 0xABCD);
  ZOR_EXPECT_EQ(zor::ReadLe16(buf), uint16_t{0xABCD});

  zor::WriteLe32(buf, 0xDEADBEEF);
  ZOR_EXPECT_EQ(zor::ReadLe32(buf), uint32_t{0xDEADBEEF});

  // Размеры в zip64 и 7z — 64-битные, усечение здесь означало бы порчу
  // архивов больше 4 ГБ.
  zor::WriteLe64(buf, 0x0123456789ABCDEFull);
  ZOR_EXPECT_EQ(zor::ReadLe64(buf), uint64_t{0x0123456789ABCDEFull});
}
