// bzip2_tool.cpp — средство разработки: распаковывает файл .bz2 ядром Zorcrate.
// Нужно для сверки с эталонным bunzip2 на большом числе случаев.
//
//   bzip2_tool <вход.bz2> <выход>
//
// Размер порции чтения можно задать третьим аргументом: распаковщик
// вытягивающий, и границы его внутренних состояний не должны зависеть от
// того, какими кусками у него забирают данные.
//
// В поставку не входит.

#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

#include "zorcrate/codec/bzip2.h"
#include "zorcrate/io/file_stream.h"
#include "zorcrate/io/stream.h"

namespace {

int Fail(const std::string& message) {
  std::fprintf(stderr, "ошибка: %s\n", message.c_str());
  return 1;
}

}  // namespace

int main(int argc, char** argv) {
  if (argc < 3 || argc > 4) {
    std::fprintf(stderr, "использование: bzip2_tool <вход.bz2> <выход> "
                         "[порция]\n");
    return 2;
  }

  size_t chunk = 256 * 1024;
  if (argc == 4) {
    chunk = static_cast<size_t>(std::strtoull(argv[3], nullptr, 10));
    if (chunk == 0) return Fail("порция нулевой длины");
  }

  auto source = zorcrate::OpenStdioFileReader(argv[1]);
  if (!source.ok()) return Fail(source.status().message());

  auto decoder = zorcrate::Bzip2Decoder::Create(source.value().get());
  if (!decoder.ok()) return Fail(decoder.status().message());

  auto output = zorcrate::CreateStdioFileWriter(argv[2]);
  if (!output.ok()) return Fail(output.status().message());

  std::vector<uint8_t> buffer(chunk);
  while (true) {
    auto got = decoder.value()->Read(buffer.data(), buffer.size());
    if (!got.ok()) return Fail(got.status().message());
    if (got.value() == 0) break;
    const zorcrate::Status put = output.value()->Write(buffer.data(), got.value());
    if (!put.ok()) return Fail(put.message());
  }
  return 0;
}
