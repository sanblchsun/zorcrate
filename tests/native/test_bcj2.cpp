// Обвязка BCJ2: подкачка четырёх входных потоков и остановка на границе
// порции.
//
// Сам преобразователь взят из LZMA SDK, и проверять его нашими тестами
// незачем — сверка с 7-Zip на настоящих программах делается
// scripts/verify-7z.py. Здесь закреплено то, что написано нами: как
// потоки подкачиваются и что происходит, когда у запрашивающего кончилось
// место ровно в тот момент, когда распаковщику нужен новый вход.
//
// Поток без команд перехода годится для этого полностью: адреса тогда не
// нужны, и выход обязан совпасть со входом байт в байт. Собрать такой
// поток можно без упаковщика — чем эта проверка и ценна.

#include <cstddef>
#include <cstdint>
#include <vector>

#include "framework.h"
#include "zorcrate/codec/bcj2.h"
#include "zorcrate/io/stream.h"

namespace {

// Данные без признаков команд перехода: ни E8, ни E9, ни пары 0F 8x.
std::vector<uint8_t> PlainCode(size_t size) {
  std::vector<uint8_t> data(size);
  uint32_t state = 12345;
  for (size_t i = 0; i < size; ++i) {
    state = state * 1103515245u + 12345u;
    uint8_t value = static_cast<uint8_t>(state >> 16);
    // E8 и E9 — вызов и переход; 0F начинает двухбайтовые команды, среди
    // которых условные переходы 0F 8x.
    if (value == 0xE8 || value == 0xE9 || value == 0x0F) value = 0x90;
    data[i] = value;
  }
  return data;
}

// Начало потока признаков: первый байт обязан быть нулевым, дальше четыре
// байта начального значения арифметического кодировщика.
const uint8_t kControl[5] = {0, 0, 0, 0, 0};

zorcrate::Result<std::vector<uint8_t>> Unpack(const std::vector<uint8_t>& main,
                                         uint64_t output_size, size_t chunk) {
  zorcrate::MemoryReader main_stream(main);
  zorcrate::MemoryReader call_stream(nullptr, 0);
  zorcrate::MemoryReader jump_stream(nullptr, 0);
  zorcrate::MemoryReader control_stream(kControl, sizeof(kControl));

  auto decoder = zorcrate::Bcj2Decoder::Create(&main_stream, &call_stream,
                                          &jump_stream, &control_stream,
                                          output_size);
  if (!decoder.ok()) return decoder.status();

  std::vector<uint8_t> out;
  std::vector<uint8_t> buffer(chunk);
  while (true) {
    auto got = decoder.value()->Read(buffer.data(), buffer.size());
    if (!got.ok()) return got.status();
    if (got.value() == 0) break;
    out.insert(out.end(), buffer.begin(),
               buffer.begin() + static_cast<ptrdiff_t>(got.value()));
  }
  return out;
}

}  // namespace

ZORCRATE_TEST(Bcj2_поток_без_переходов_совпадает_со_входом) {
  // Размер взят больше окна подкачки (64 КБ), чтобы потоки подкачивались
  // не один раз, и не кратен размеру порции — иначе остановка всегда
  // приходилась бы на одно и то же место.
  const std::vector<uint8_t> main = PlainCode(200003);

  for (size_t chunk : {size_t{1}, size_t{3}, size_t{4096}, size_t{65536},
                       size_t{1 << 20}}) {
    auto result = Unpack(main, main.size(), chunk);
    ZORCRATE_EXPECT_OK(result.status());
    if (result.ok()) ZORCRATE_EXPECT_TRUE(result.value() == main);
  }
}

ZORCRATE_TEST(Bcj2_граница_порции_не_принимается_за_обрыв) {
  // Порция ровно в размер выхода: распаковщик сообщает о нужде в основном
  // потоке и тогда, когда выход уже заполнен, и принять это за обрыв
  // данных нельзя.
  const std::vector<uint8_t> main = PlainCode(70000);
  auto result = Unpack(main, main.size(), main.size());
  ZORCRATE_EXPECT_OK(result.status());
  if (result.ok()) ZORCRATE_EXPECT_TRUE(result.value() == main);
}

ZORCRATE_TEST(Bcj2_нехватка_данных_сообщается) {
  // Выход объявлен больше, чем дают входные потоки.
  const std::vector<uint8_t> main = PlainCode(1000);
  auto result = Unpack(main, main.size() + 100, 256);
  ZORCRATE_EXPECT_ERROR(result.status(), zorcrate::Error::kUnexpectedEnd);
}

ZORCRATE_TEST(Bcj2_требует_все_четыре_потока) {
  zorcrate::MemoryReader stream(kControl, sizeof(kControl));
  auto decoder = zorcrate::Bcj2Decoder::Create(&stream, &stream, nullptr, &stream,
                                          10);
  ZORCRATE_EXPECT_ERROR(decoder.status(), zorcrate::Error::kInvalidArgument);
}

ZORCRATE_TEST(Bcj2_отвергает_испорченное_начало_потока_признаков) {
  // Первый байт потока признаков обязан быть нулевым: иначе это не BCJ2.
  const uint8_t broken[5] = {7, 0, 0, 0, 0};
  const std::vector<uint8_t> main = PlainCode(100);
  zorcrate::MemoryReader main_stream(main);
  zorcrate::MemoryReader empty(nullptr, 0);
  zorcrate::MemoryReader control(broken, sizeof(broken));

  auto decoder = zorcrate::Bcj2Decoder::Create(&main_stream, &empty, &empty,
                                          &control, main.size());
  ZORCRATE_EXPECT_OK(decoder.status());
  if (!decoder.ok()) return;

  std::vector<uint8_t> buffer(main.size());
  auto got = decoder.value()->Read(buffer.data(), buffer.size());
  ZORCRATE_EXPECT_ERROR(got.status(), zorcrate::Error::kDataError);
}
