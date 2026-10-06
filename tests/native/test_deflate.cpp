// Сжатие deflate: круговая проверка своим распаковщиком и свойства,
// которые должны соблюдаться на любых данных.
//
// Соответствие формату проверяется распаковкой через zlib — это делает
// scripts/verify-deflate.py, потому что собственный распаковщик мог бы
// повторять ту же ошибку, что и упаковщик.

#include "framework.h"

#include <string>
#include <vector>

#include "zor/codec/deflate.h"
#include "zor/codec/inflate.h"
#include "zor/io/stream.h"

namespace {

// Сжимает и сразу распаковывает, возвращая результат.
std::string RoundTrip(const std::string& payload, int level,
                      zor::DeflateWrapper wrapper, size_t* packed_size,
                      zor::Status* status) {
  zor::MemoryWriter packed;
  {
    zor::DeflateOptions options;
    options.level = level;
    options.wrapper = wrapper;

    zor::Deflater deflater(&packed, options);
    *status = deflater.Write(payload.data(), payload.size());
    if (!status->ok()) return std::string();
    *status = deflater.Finish();
    if (!status->ok()) return std::string();
  }

  const auto packed_bytes = packed.TakeData();
  if (packed_size != nullptr) *packed_size = packed_bytes.size();

  zor::MemoryReader source(packed_bytes);
  zor::MemoryWriter restored;
  zor::InflateOptions options;
  options.wrapper = wrapper;

  auto result = zor::Inflate(&source, &restored, options);
  *status = result.status();
  if (!result.ok()) return std::string();

  const auto bytes = restored.TakeData();
  return std::string(bytes.begin(), bytes.end());
}

std::string Pseudorandom(size_t size, uint32_t seed) {
  std::string out(size, '\0');
  uint32_t state = seed;
  for (char& c : out) {
    state = state * 1103515245u + 12345u;
    c = static_cast<char>((state >> 16) & 0xFF);
  }
  return out;
}

}  // namespace

ZOR_TEST(Deflate_круговая_проверка_всех_оболочек) {
  const std::string payload = "Архиватор сохраняет данные без искажений.";

  for (const zor::DeflateWrapper wrapper :
       {zor::DeflateWrapper::kRaw, zor::DeflateWrapper::kZlib,
        zor::DeflateWrapper::kGzip}) {
    zor::Status status;
    const std::string restored =
        RoundTrip(payload, 6, wrapper, nullptr, &status);
    ZOR_EXPECT_OK(status);
    ZOR_EXPECT_EQ(restored, payload);
  }
}

ZOR_TEST(Deflate_круговая_проверка_всех_уровней) {
  const std::string payload =
      "повторяющийся текст для сжатия " + std::string(5000, 'x');

  for (int level = 0; level <= 9; ++level) {
    zor::Status status;
    const std::string restored =
        RoundTrip(payload, level, zor::DeflateWrapper::kRaw, nullptr, &status);
    ZOR_EXPECT_OK(status);
    ZOR_EXPECT_EQ(restored, payload);
  }
}

ZOR_TEST(Deflate_пустые_данные) {
  zor::Status status;
  size_t packed_size = 0;
  const std::string restored =
      RoundTrip("", 6, zor::DeflateWrapper::kRaw, &packed_size, &status);
  ZOR_EXPECT_OK(status);
  ZOR_EXPECT_EQ(restored, std::string(""));
  // Даже пустой поток обязан содержать завершающий блок.
  ZOR_EXPECT_TRUE(packed_size > 0);
}

ZOR_TEST(Deflate_размеры_вокруг_границ) {
  // Границы буферов, окна в 32 КБ и максимальной длины совпадения.
  for (const size_t size : {size_t{1}, size_t{2}, size_t{3}, size_t{257},
                            size_t{258}, size_t{259}, size_t{32767},
                            size_t{32768}, size_t{32769}, size_t{65535},
                            size_t{65536}, size_t{65537}}) {
    const std::string payload = Pseudorandom(size, static_cast<uint32_t>(size));
    zor::Status status;
    const std::string restored =
        RoundTrip(payload, 6, zor::DeflateWrapper::kRaw, nullptr, &status);
    ZOR_EXPECT_OK(status);
    ZOR_EXPECT_TRUE(restored == payload);
  }
}

ZOR_TEST(Deflate_данные_больше_окна) {
  // Несколько сдвигов окна: при них переносится состояние поиска, и ошибка
  // здесь даёт расхождение в середине потока.
  std::string payload;
  for (int i = 0; i < 40; ++i) {
    payload += Pseudorandom(5000, static_cast<uint32_t>(i));
    payload += std::string(3000, static_cast<char>('A' + i % 26));
  }

  zor::Status status;
  const std::string restored =
      RoundTrip(payload, 6, zor::DeflateWrapper::kRaw, nullptr, &status);
  ZOR_EXPECT_OK(status);
  ZOR_EXPECT_TRUE(restored == payload);
}

ZOR_TEST(Deflate_сильно_сжимаемые_данные) {
  const std::string payload(500000, 'Z');

  zor::Status status;
  size_t packed_size = 0;
  const std::string restored =
      RoundTrip(payload, 6, zor::DeflateWrapper::kRaw, &packed_size, &status);
  ZOR_EXPECT_OK(status);
  ZOR_EXPECT_TRUE(restored == payload);
  // Полмиллиона одинаковых байт обязаны сжаться в сотни байт.
  ZOR_EXPECT_TRUE(packed_size < 2000);
}

ZOR_TEST(Deflate_несжимаемые_данные_не_раздувает) {
  const std::string payload = Pseudorandom(200000, 42);

  zor::Status status;
  size_t packed_size = 0;
  const std::string restored =
      RoundTrip(payload, 9, zor::DeflateWrapper::kRaw, &packed_size, &status);
  ZOR_EXPECT_OK(status);
  ZOR_EXPECT_TRUE(restored == payload);
  // Упаковщик обязан перейти на блоки без сжатия; накладные расходы
  // не больше процента.
  ZOR_EXPECT_TRUE(packed_size < payload.size() + payload.size() / 100 + 100);
}

ZOR_TEST(Deflate_повторение_с_дистанцией_один) {
  // Длинные совпадения с перекрытием: самый частый случай у образов диска.
  const std::string payload(100000, '\0');

  zor::Status status;
  const std::string restored =
      RoundTrip(payload, 6, zor::DeflateWrapper::kRaw, nullptr, &status);
  ZOR_EXPECT_OK(status);
  ZOR_EXPECT_TRUE(restored == payload);
}

ZOR_TEST(Deflate_подача_мелкими_порциями) {
  // Данные подаются по одному байту: сжатие потоковое, и результат не должен
  // зависеть от размера порций.
  const std::string payload = "мелкими порциями " + std::string(3000, 'q');

  zor::MemoryWriter packed;
  {
    zor::DeflateOptions options;
    options.level = 6;
    zor::Deflater deflater(&packed, options);
    for (const char c : payload) {
      ZOR_EXPECT_OK(deflater.Write(&c, 1));
    }
    ZOR_EXPECT_OK(deflater.Finish());
  }

  const auto bytes = packed.TakeData();
  zor::MemoryReader source(bytes);
  zor::MemoryWriter restored;
  auto result = zor::Inflate(&source, &restored, zor::InflateOptions());
  ZOR_EXPECT_TRUE(result.ok());
  if (result.ok()) {
    const auto out = restored.TakeData();
    ZOR_EXPECT_EQ(std::string(out.begin(), out.end()), payload);
  }
}

ZOR_TEST(Deflate_уровень_выше_сжимает_не_хуже) {
  // Данные со средней избыточностью: на них уровни должны различаться.
  std::string payload;
  for (int i = 0; i < 200; ++i) {
    payload += "строка номер " + std::to_string(i % 40) + " с текстом\n";
    payload += Pseudorandom(60, static_cast<uint32_t>(i));
  }

  size_t previous = SIZE_MAX;
  for (const int level : {1, 6, 9}) {
    zor::Status status;
    size_t packed_size = 0;
    const std::string restored =
        RoundTrip(payload, level, zor::DeflateWrapper::kRaw, &packed_size,
                  &status);
    ZOR_EXPECT_OK(status);
    ZOR_EXPECT_TRUE(restored == payload);
    // Более высокий уровень не должен давать результат хуже.
    ZOR_EXPECT_TRUE(packed_size <= previous);
    previous = packed_size;
  }
}

ZOR_TEST(Deflate_крупные_данные_со_сменой_типа_блоков) {
  // Чередование сжимаемых и несжимаемых участков на объёме, многократно
  // превышающем окно: упаковщик постоянно меняет тип блока и сдвигает
  // окно. Именно на таких данных обнаруживалась запись блока без сжатия
  // из области за пределами окна — начало блока хранилось отдельно и
  // рассинхронизировалось со сдвигом.
  std::string payload;
  payload.reserve(8 * 1024 * 1024);

  uint32_t state = 777;
  while (payload.size() < 8u * 1024 * 1024) {
    payload.append(40000, 'B');             // сжимается почти полностью
    for (int i = 0; i < 40000; ++i) {       // не сжимается вовсе
      state = state * 1103515245u + 12345u;
      payload.push_back(static_cast<char>((state >> 16) & 0xFF));
    }
  }

  for (const int level : {1, 6}) {
    zor::Status status;
    const std::string restored =
        RoundTrip(payload, level, zor::DeflateWrapper::kRaw, nullptr, &status);
    ZOR_EXPECT_OK(status);
    ZOR_EXPECT_TRUE(restored == payload);
  }
}

ZOR_TEST(Deflate_контрольная_сумма_оболочки_верна) {
  // Если бы сумма считалась не по всем данным, распаковщик её отверг.
  const std::string payload = Pseudorandom(70000, 7);

  for (const zor::DeflateWrapper wrapper :
       {zor::DeflateWrapper::kZlib, zor::DeflateWrapper::kGzip}) {
    zor::Status status;
    const std::string restored =
        RoundTrip(payload, 6, wrapper, nullptr, &status);
    ZOR_EXPECT_OK(status);
    ZOR_EXPECT_TRUE(restored == payload);
  }
}
