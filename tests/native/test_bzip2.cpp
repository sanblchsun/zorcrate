// test_bzip2.cpp — распаковка bzip2.
//
// Эталонные потоки сжаты libbz2 и записаны здесь шестнадцатеричными
// строками: тесты ядра не должны зависеть от наличия bzip2 на машине и
// обязаны проходить под wine. Широкая сверка с эталоном на сотнях наборов
// данных — отдельно, в scripts/verify-bzip2.py.

#include <cstddef>
#include <string>
#include <vector>

#include "framework.h"
#include "zorcrate/codec/bzip2.h"
#include "zorcrate/io/stream.h"

namespace {

std::vector<uint8_t> FromHex(const std::string& text) {
  std::vector<uint8_t> bytes;
  for (size_t i = 0; i + 1 < text.size(); i += 2) {
    bytes.push_back(static_cast<uint8_t>(
        std::stoul(text.substr(i, 2), nullptr, 16)));
  }
  return bytes;
}

// Короткий текст.
const char kShortText[] =
    "425a68393141592653595064cb2200001199ea600510001020401070000000d251e00020"
    "0021a8f546469e83531ea1468c81a34c8d09b4aaff78ccc841080169e93aac7625d82e7a"
    "d7bb5199e0bb9229c2848283265910";

// Пустые данные: поток из нуля блоков, только заголовок и концовка.
const char kEmpty[] = "425a683917724538509000000000";

// Тысяча одинаковых байт: работает упаковщик серий.
const char kRun[] =
    "425a68393141592653594126ba950000018401a00000800008200020aa6d4198ba83c5dc"
    "914e14241049aea540";

// Повторяющийся восьмибайтовый узор на 320 КБ при размере блока 100 КБ:
// поток заведомо из четырёх блоков.
const char kPattern[] =
    "425a6831314159265359b8db142200186881003fc020007043020295007a1282e651282d"
    "22505b44a0b889416e1282ec2505e84a0be6282b24ca6b25a6b4dcc00f41702007f80400"
    "0e08604052a00f22505844a0b309416a1282dc25059e42505d44a0bc89417cc50564994d"
    "643798c9800124e60400ff008001c10c080a544f51ea6c2505c84a0bb09416e22505ea25"
    "05f22505a8941642505f98a0ac9329ac96b4670080112340801fe0100028430204d5401e"
    "250ac128564942b44a15b250ae128574942bbe250af8bb9229c2848225548260";

// Серии длиной 1, 2, 3, 4, 5, 6, 255, 256, 257 и 600 байт: четыре
// одинаковых байта означают, что следующий байт — счётчик остальных, а сам
// счётчик не больше 251, поэтому длинные серии разбиваются на части.
const char kRuns[] =
    "425a6839314159265359264f547c0000055200ff00000201400008a0005440d034069900"
    "4591d49e20ab41562c18ca98c31bcdddd870fc050b41a678232c78bb9229c28481327aa3"
    "e0";

// Два потока подряд: так пишут распараллеленные сжиматели.
const char kTwoStreams[] =
    "425a683931415926535957ec6af0000001d1800010400021205c00200031064c40d01ea6"
    "8d15b81c9f8bb9229c28482bf6357800425a6839314159265359f50036de000005518000"
    "1040002e01dc002000310340d02000c86bb3481c01f177245385090f50036de0";

// Распаковывает поток целиком. chunk задаёт, по сколько байт забирают
// данные: поток вытягивающий, и его состояние должно переживать остановку
// в любом месте.
zorcrate::Result<std::vector<uint8_t>> Unpack(const std::vector<uint8_t>& packed,
                                         size_t chunk) {
  zorcrate::MemoryReader source(packed);
  auto decoder = zorcrate::Bzip2Decoder::Create(&source);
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

// Проверяет совпадение при всех размерах порции.
void ExpectUnpacks(const char* hex, const std::string& expected,
                   const char* file, int line) {
  const std::vector<uint8_t> packed = FromHex(hex);
  for (size_t chunk : {size_t{1}, size_t{3}, size_t{64}, size_t{1 << 16}}) {
    auto result = Unpack(packed, chunk);
    if (!result.ok()) {
      zorcrate_test::ReportFailure(file, line,
                              "порция " + std::to_string(chunk) + ": " +
                                  result.status().message());
      continue;
    }
    const std::string got(result.value().begin(), result.value().end());
    if (got != expected) {
      zorcrate_test::ReportFailure(
          file, line,
          "порция " + std::to_string(chunk) + ": получено " +
              std::to_string(got.size()) + " байт вместо " +
              std::to_string(expected.size()));
    }
  }
}

#define EXPECT_UNPACKS(hex, expected) \
  ExpectUnpacks(hex, expected, __FILE__, __LINE__)

}  // namespace

ZORCRATE_TEST(Bzip2_распаковывает_текст) {
  EXPECT_UNPACKS(kShortText, "Привет, bzip2! Проверка распаковки.");
}

ZORCRATE_TEST(Bzip2_распаковывает_пустой_поток) {
  EXPECT_UNPACKS(kEmpty, std::string());
}

ZORCRATE_TEST(Bzip2_распаковывает_серию) {
  EXPECT_UNPACKS(kRun, std::string(1000, 'A'));
}

ZORCRATE_TEST(Bzip2_серии_на_границах_счётчика) {
  std::string expected;
  for (int length : {1, 2, 3, 4, 5, 6, 255, 256, 257, 600}) {
    expected.append(static_cast<size_t>(length),
                    static_cast<char>(length % 256));
    expected.push_back('-');
  }
  EXPECT_UNPACKS(kRuns, expected);
}

ZORCRATE_TEST(Bzip2_поток_из_нескольких_блоков) {
  std::string expected;
  for (int i = 0; i < 40000; ++i) expected += "abcdefgh";
  EXPECT_UNPACKS(kPattern, expected);
}

ZORCRATE_TEST(Bzip2_читает_склеенные_потоки) {
  EXPECT_UNPACKS(kTwoStreams, "first part\nsecond part\n");
}

ZORCRATE_TEST(Bzip2_пропускает_дополнение_за_последним_потоком) {
  // Шифрование и контейнеры дополняют данные до своей границы: за концом
  // последнего потока оказываются посторонние байты. Эталонный bzip2 их
  // тоже пропускает.
  std::vector<uint8_t> packed = FromHex(kTwoStreams);
  packed.insert(packed.end(), {0, 0, 0, 0, 0, 0, 0, 0});
  auto result = Unpack(packed, 64);
  ZORCRATE_EXPECT_OK(result.status());
  if (result.ok()) {
    const std::string got(result.value().begin(), result.value().end());
    ZORCRATE_EXPECT_EQ(got, std::string("first part\nsecond part\n"));
  }
}

ZORCRATE_TEST(Bzip2_не_прощает_порчу_второго_потока) {
  // Пропуск дополнения не должен превращаться в пропуск повреждений:
  // заголовок второго потока на месте — значит поток есть, и разобран он
  // обязан быть целиком. Портим признак первого блока сразу за
  // заголовком, который занимает четыре байта.
  const size_t second = 52;  // длина первого потока
  std::vector<uint8_t> packed = FromHex(kTwoStreams);
  packed[second + 5] ^= 0x20;
  auto result = Unpack(packed, 64);
  ZORCRATE_EXPECT_ERROR(result.status(), zorcrate::Error::kDataError);
}

ZORCRATE_TEST(Bzip2_отвергает_чужие_данные) {
  const std::vector<uint8_t> garbage = {'n', 'o', 't', ' ', 'b', 'z'};
  auto result = Unpack(garbage, 64);
  ZORCRATE_EXPECT_ERROR(result.status(), zorcrate::Error::kDataError);
}

ZORCRATE_TEST(Bzip2_отвергает_недопустимый_размер_блока) {
  std::vector<uint8_t> packed = FromHex(kShortText);
  packed[3] = '0';  // допустимы только цифры от 1 до 9
  auto result = Unpack(packed, 64);
  ZORCRATE_EXPECT_ERROR(result.status(), zorcrate::Error::kDataError);
}

ZORCRATE_TEST(Bzip2_замечает_подмену_данных) {
  // Меняем байт в середине сжатого блока: контрольная сумма блока обязана
  // не сойтись, даже если разбор пройдёт без ошибок.
  std::vector<uint8_t> packed = FromHex(kShortText);
  packed[40] ^= 0x10;
  auto result = Unpack(packed, 64);
  ZORCRATE_EXPECT_FALSE(result.ok());
}

ZORCRATE_TEST(Bzip2_замечает_обрыв_данных) {
  std::vector<uint8_t> packed = FromHex(kShortText);
  packed.resize(packed.size() - 6);
  auto result = Unpack(packed, 64);
  ZORCRATE_EXPECT_FALSE(result.ok());
}

ZORCRATE_TEST(Bzip2_внятно_отказывает_на_перемешивании) {
  // Признак случайного перемешивания стоит сразу за суммой блока. Способ
  // убрали из формата в 1998 году, и отказ должен быть внятным, а не
  // выглядеть как порча архива.
  std::vector<uint8_t> packed = FromHex(kShortText);
  packed[14] ^= 0x80;
  auto result = Unpack(packed, 64);
  ZORCRATE_EXPECT_ERROR(result.status(), zorcrate::Error::kUnsupported);
}

ZORCRATE_TEST(Bzip2_переживает_порчу_любого_байта) {
  // Ни одно повреждение не должно приводить к падению или зацикливанию:
  // параллельно это проверяется фаззингом, но здесь — на каждом байте.
  const std::vector<uint8_t> original = FromHex(kRuns);
  for (size_t i = 0; i < original.size(); ++i) {
    for (uint8_t mask : {uint8_t{0x01}, uint8_t{0x40}, uint8_t{0xFF}}) {
      std::vector<uint8_t> packed = original;
      packed[i] ^= mask;
      auto result = Unpack(packed, 64);
      // Результат может оказаться и верным (испорчен незначащий бит), и
      // ошибочным. Недопустим только отказ работать вовсе.
      ZORCRATE_UNUSED_OK(result.ok());
    }
  }
}
