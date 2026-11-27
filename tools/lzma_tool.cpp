// lzma_tool.cpp — средство разработки: распаковывает поток LZMA или LZMA2
// ядром Zorcrate. Нужно для сверки с эталонной реализацией.
//
//   lzma_tool alone <вход.lzma> <выход>     формат «lzma alone»
//   lzma_tool raw <свойства.hex> <размер> <вход> <выход>
//   lzma_tool raw2 <свойства.hex> <размер> <вход> <выход>   LZMA2
//
// В поставку не входит.

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#include "zorcrate/codec/lzma.h"
#include "zorcrate/io/file_stream.h"
#include "zorcrate/io/stream.h"

namespace {

int Fail(const std::string& message) {
  std::fprintf(stderr, "ошибка: %s\n", message.c_str());
  return 1;
}

std::vector<uint8_t> ParseHex(const std::string& text) {
  std::vector<uint8_t> bytes;
  for (size_t i = 0; i + 1 < text.size(); i += 2) {
    bytes.push_back(static_cast<uint8_t>(
        std::stoul(text.substr(i, 2), nullptr, 16)));
  }
  return bytes;
}

int Decode(zorcrate::Reader* source, zorcrate::LzmaDecoder::Variant variant,
           const std::vector<uint8_t>& properties, uint64_t size,
           const char* output_path) {
  auto decoder = zorcrate::LzmaDecoder::Create(source, variant, properties.data(),
                                          properties.size(), size,
                                          1ull << 32);
  if (!decoder.ok()) return Fail(decoder.status().message());

  auto output = zorcrate::CreateStdioFileWriter(output_path);
  if (!output.ok()) return Fail(output.status().message());

  std::vector<uint8_t> buffer(256 * 1024);
  uint64_t written = 0;
  while (written < size) {
    auto got = decoder.value()->Read(buffer.data(), buffer.size());
    if (!got.ok()) return Fail(got.status().message());
    if (got.value() == 0) break;
    const zorcrate::Status put = output.value()->Write(buffer.data(), got.value());
    if (!put.ok()) return Fail(put.message());
    written += got.value();
  }

  if (written != size) {
    return Fail("получено " + std::to_string(written) + " байт вместо " +
                std::to_string(size));
  }
  return 0;
}

}  // namespace

int main(int argc, char** argv) {
  if (argc < 2) {
    std::fprintf(stderr,
                 "использование:\n"
                 "  lzma_tool alone <вход.lzma> <выход>\n"
                 "  lzma_tool raw  <свойства.hex> <размер> <вход> <выход>\n"
                 "  lzma_tool raw2 <свойства.hex> <размер> <вход> <выход>\n");
    return 2;
  }

  const std::string mode = argv[1];

  if (mode == "alone") {
    if (argc != 4) return Fail("нужны вход и выход");

    auto source = zorcrate::OpenStdioFileReader(argv[2]);
    if (!source.ok()) return Fail(source.status().message());

    // Заголовок «lzma alone»: пять байт свойств и восемь байт размера.
    uint8_t header[13];
    auto read = source.value()->ReadExact(header, sizeof(header));
    if (!read.ok()) return Fail(read.message());

    uint64_t size = 0;
    for (int i = 0; i < 8; ++i) {
      size |= static_cast<uint64_t>(header[5 + i]) << (8 * i);
    }
    if (size == UINT64_MAX) return Fail("размер не задан в заголовке");

    std::vector<uint8_t> properties(header, header + 5);
    return Decode(source.value().get(), zorcrate::LzmaDecoder::Variant::kLzma,
                  properties, size, argv[3]);
  }

  if (mode == "raw" || mode == "raw2") {
    if (argc != 6) return Fail("нужны свойства, размер, вход и выход");

    const std::vector<uint8_t> properties = ParseHex(argv[2]);
    const uint64_t size = std::strtoull(argv[3], nullptr, 10);

    auto source = zorcrate::OpenStdioFileReader(argv[4]);
    if (!source.ok()) return Fail(source.status().message());

    const auto variant = mode == "raw" ? zorcrate::LzmaDecoder::Variant::kLzma
                                       : zorcrate::LzmaDecoder::Variant::kLzma2;
    return Decode(source.value().get(), variant, properties, size, argv[5]);
  }

  return Fail("неизвестный режим: " + mode);
}
