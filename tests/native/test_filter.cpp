// Фильтры 7z: перестановка байт.
//
// Преобразования переходов и Delta взяты из LZMA SDK и проверяются сверкой
// с 7-Zip на настоящих архивах (scripts/verify-7z.py). Перестановка байт
// написана нами, поэтому закреплена здесь — вместе с её единственной
// тонкостью: неполная группа в конце данных остаётся как есть.

#include <cstddef>
#include <cstdint>
#include <vector>

#include "framework.h"
#include "zorcrate/codec/filter.h"
#include "zorcrate/io/stream.h"

namespace {

zorcrate::Result<std::vector<uint8_t>> Apply(const std::vector<uint8_t>& input,
                                        zorcrate::FilterReader::Kind kind,
                                        size_t chunk) {
  zorcrate::MemoryReader source(input);
  auto filter = zorcrate::FilterReader::Create(&source, kind, nullptr, 0);
  if (!filter.ok()) return filter.status();

  std::vector<uint8_t> out;
  std::vector<uint8_t> buffer(chunk);
  while (true) {
    auto got = filter.value()->Read(buffer.data(), buffer.size());
    if (!got.ok()) return got.status();
    if (got.value() == 0) break;
    out.insert(out.end(), buffer.begin(),
               buffer.begin() + static_cast<ptrdiff_t>(got.value()));
  }
  return out;
}

std::vector<uint8_t> Bytes(std::initializer_list<int> values) {
  std::vector<uint8_t> data;
  for (int value : values) data.push_back(static_cast<uint8_t>(value));
  return data;
}

}  // namespace

ZORCRATE_TEST(Swap2_меняет_байты_в_парах) {
  const auto input = Bytes({1, 2, 3, 4, 5, 6});
  const auto want = Bytes({2, 1, 4, 3, 6, 5});
  for (size_t chunk : {size_t{1}, size_t{3}, size_t{64}}) {
    auto got = Apply(input, zorcrate::FilterReader::Kind::kSwap2, chunk);
    ZORCRATE_EXPECT_OK(got.status());
    if (got.ok()) ZORCRATE_EXPECT_TRUE(got.value() == want);
  }
}

ZORCRATE_TEST(Swap4_переворачивает_четвёрки) {
  const auto input = Bytes({1, 2, 3, 4, 5, 6, 7, 8});
  const auto want = Bytes({4, 3, 2, 1, 8, 7, 6, 5});
  for (size_t chunk : {size_t{1}, size_t{3}, size_t{64}}) {
    auto got = Apply(input, zorcrate::FilterReader::Kind::kSwap4, chunk);
    ZORCRATE_EXPECT_OK(got.status());
    if (got.ok()) ZORCRATE_EXPECT_TRUE(got.value() == want);
  }
}

ZORCRATE_TEST(Swap_неполная_группа_остаётся_как_есть) {
  // Данные не обязаны делиться на размер группы: 7-Zip оставляет хвост
  // нетронутым, и мы обязаны делать то же — иначе последние байты файла
  // окажутся перепутаны.
  const auto odd = Bytes({1, 2, 3});
  auto two = Apply(odd, zorcrate::FilterReader::Kind::kSwap2, 16);
  ZORCRATE_EXPECT_OK(two.status());
  if (two.ok()) ZORCRATE_EXPECT_TRUE(two.value() == Bytes({2, 1, 3}));

  const auto six = Bytes({1, 2, 3, 4, 5, 6});
  auto four = Apply(six, zorcrate::FilterReader::Kind::kSwap4, 16);
  ZORCRATE_EXPECT_OK(four.status());
  if (four.ok()) ZORCRATE_EXPECT_TRUE(four.value() == Bytes({4, 3, 2, 1, 5, 6}));
}

ZORCRATE_TEST(Swap_обратен_сам_себе) {
  // Перестановка — своя же обратная, и на этом держится её применение в
  // архиве: один и тот же код годится и для сжатия, и для распаковки.
  std::vector<uint8_t> input;
  for (int i = 0; i < 1000; ++i) {
    input.push_back(static_cast<uint8_t>(i * 37 + i / 3));
  }

  for (auto kind : {zorcrate::FilterReader::Kind::kSwap2,
                    zorcrate::FilterReader::Kind::kSwap4}) {
    auto once = Apply(input, kind, 128);
    ZORCRATE_EXPECT_OK(once.status());
    if (!once.ok()) continue;
    auto twice = Apply(once.value(), kind, 128);
    ZORCRATE_EXPECT_OK(twice.status());
    if (twice.ok()) ZORCRATE_EXPECT_TRUE(twice.value() == input);
  }
}

ZORCRATE_TEST(Swap_работает_на_данных_больше_буфера) {
  // Внутренний буфер фильтра — 64 КБ: на большем объёме подкачка идёт
  // несколько раз, и группа не должна разорваться на стыке.
  std::vector<uint8_t> input(200000);
  for (size_t i = 0; i < input.size(); ++i) {
    input[i] = static_cast<uint8_t>(i);
  }
  auto once = Apply(input, zorcrate::FilterReader::Kind::kSwap4, 4096);
  ZORCRATE_EXPECT_OK(once.status());
  if (!once.ok()) return;
  ZORCRATE_EXPECT_EQ(once.value().size(), input.size());
  auto twice = Apply(once.value(), zorcrate::FilterReader::Kind::kSwap4, 4096);
  ZORCRATE_EXPECT_OK(twice.status());
  if (twice.ok()) ZORCRATE_EXPECT_TRUE(twice.value() == input);
}
