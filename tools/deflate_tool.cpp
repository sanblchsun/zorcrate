// deflate_tool.cpp — средство разработки: сжимает поток ядром Zor.
//
//   deflate_tool <raw|zlib|gzip> <уровень> <вход> <выход>
//   deflate_tool <raw|zlib|gzip> <уровень> <вход> --bench <повторов>
//
// В поставку не входит.

#include <chrono>
#include <cinttypes>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#include "zor/codec/deflate.h"
#include "zor/io/file_stream.h"
#include "zor/io/stream.h"

namespace {

bool ParseWrapper(const std::string& name, zor::DeflateWrapper* out) {
  if (name == "raw")  { *out = zor::DeflateWrapper::kRaw;  return true; }
  if (name == "zlib") { *out = zor::DeflateWrapper::kZlib; return true; }
  if (name == "gzip") { *out = zor::DeflateWrapper::kGzip; return true; }
  return false;
}

int RunBenchmark(const char* path, const zor::DeflateOptions& options,
                 int repeats) {
  auto input = zor::OpenStdioFileReader(path);
  if (!input.ok()) {
    std::fprintf(stderr, "ошибка: %s\n", input.status().message().c_str());
    return 1;
  }
  std::vector<uint8_t> payload(static_cast<size_t>(input.value()->Size()));
  if (!input.value()->ReadExact(payload.data(), payload.size()).ok()) {
    std::fprintf(stderr, "ошибка чтения\n");
    return 1;
  }

  double best = 1e9;
  uint64_t produced = 0;
  for (int i = 0; i < repeats; ++i) {
    zor::MemoryWriter sink;
    const auto start = std::chrono::steady_clock::now();
    zor::Deflater deflater(&sink, options);
    if (!deflater.Write(payload.data(), payload.size()).ok() ||
        !deflater.Finish().ok()) {
      std::fprintf(stderr, "ошибка сжатия\n");
      return 1;
    }
    const auto finish = std::chrono::steady_clock::now();
    produced = sink.data().size();
    best = std::min(best, std::chrono::duration<double>(finish - start).count());
  }

  const double megabytes = static_cast<double>(payload.size()) / (1024 * 1024);
  std::printf("%.1f мс, %.0f МБ/с, %" PRIu64 " байт (сжатие %.3fx)\n",
              best * 1000.0, megabytes / best, produced,
              static_cast<double>(payload.size()) /
                  static_cast<double>(produced ? produced : 1));
  return 0;
}

}  // namespace

int main(int argc, char** argv) {
  if (argc != 5 && argc != 6) {
    std::fprintf(stderr,
                 "Использование: deflate_tool <raw|zlib|gzip> <уровень 0-9> "
                 "<вход> <выход>\n"
                 "               deflate_tool <raw|zlib|gzip> <уровень> "
                 "<вход> --bench <повторов>\n");
    return 2;
  }

  zor::DeflateOptions options;
  if (!ParseWrapper(argv[1], &options.wrapper)) {
    std::fprintf(stderr, "неизвестная оболочка: %s\n", argv[1]);
    return 2;
  }
  options.level = std::atoi(argv[2]);

  if (argc == 6 && std::strcmp(argv[4], "--bench") == 0) {
    return RunBenchmark(argv[3], options, std::atoi(argv[5]));
  }

  auto input = zor::OpenStdioFileReader(argv[3]);
  if (!input.ok()) {
    std::fprintf(stderr, "ошибка: %s\n", input.status().message().c_str());
    return 1;
  }
  auto output = zor::CreateStdioFileWriter(argv[4]);
  if (!output.ok()) {
    std::fprintf(stderr, "ошибка: %s\n", output.status().message().c_str());
    return 1;
  }

  const zor::Status status =
      zor::Deflate(input.value().get(), output.value().get(), options);
  if (!status.ok()) {
    std::fprintf(stderr, "ошибка сжатия: %s\n", status.message().c_str());
    return 1;
  }
  ZOR_UNUSED_OK(output.value()->Flush());
  return 0;
}
