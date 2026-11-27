// inflate_tool.cpp — средство разработки: распаковывает поток deflate
// ядром Zorcrate. Нужно для сверки с эталонной реализацией (zlib).
//
//   inflate_tool <raw|raw64|zlib|gzip> <вход> <выход>
//
// В поставку не входит.

#include <chrono>
#include <cinttypes>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#include "zorcrate/codec/inflate.h"
#include "zorcrate/io/file_stream.h"
#include "zorcrate/io/stream.h"

namespace {

// Замер чистой распаковки: данные читаются из памяти и выбрасываются,
// чтобы в измерение не попали запуск процесса и запись на диск.
int RunBenchmark(const std::string& wrapper_name, const char* path,
                 int repeats, zorcrate::DeflateWrapper wrapper) {
  auto input = zorcrate::OpenStdioFileReader(path);
  if (!input.ok()) {
    std::fprintf(stderr, "ошибка: %s\n", input.status().message().c_str());
    return 1;
  }

  std::vector<uint8_t> packed(static_cast<size_t>(input.value()->Size()));
  if (!input.value()->ReadExact(packed.data(), packed.size()).ok()) {
    std::fprintf(stderr, "ошибка чтения\n");
    return 1;
  }

  double best_seconds = 1e9;
  uint64_t produced = 0;

  for (int i = 0; i < repeats; ++i) {
    zorcrate::MemoryReader source(packed);
    zorcrate::NullWriter sink;

    zorcrate::InflateOptions options;
    options.wrapper = wrapper;

    const auto start = std::chrono::steady_clock::now();
    auto stats = zorcrate::Inflate(&source, &sink, options);
    const auto finish = std::chrono::steady_clock::now();

    if (!stats.ok()) {
      std::fprintf(stderr, "ошибка распаковки: %s\n",
                   stats.status().message().c_str());
      return 1;
    }
    produced = stats.value().bytes_out;

    const double seconds =
        std::chrono::duration<double>(finish - start).count();
    if (seconds < best_seconds) best_seconds = seconds;
  }

  const double megabytes = static_cast<double>(produced) / (1024.0 * 1024.0);
  std::printf("%s: %.1f мс, %.0f МБ/с (%.1f МБ за проход)\n",
              wrapper_name.c_str(), best_seconds * 1000.0,
              megabytes / best_seconds, megabytes);
  return 0;
}

}  // namespace

int main(int argc, char** argv) {
  if (argc != 4 && argc != 5) {
    std::fprintf(stderr,
                 "Использование: inflate_tool <raw|raw64|zlib|gzip> <вход> <выход>\n"
                 "               inflate_tool <raw|raw64|zlib|gzip> <вход> "
                 "--bench <повторов>\n");
    return 2;
  }

  const std::string wrapper_name = argv[1];
  zorcrate::InflateOptions options;

  if (wrapper_name == "raw") {
    options.wrapper = zorcrate::DeflateWrapper::kRaw;
  } else if (wrapper_name == "zlib") {
    options.wrapper = zorcrate::DeflateWrapper::kZlib;
  } else if (wrapper_name == "gzip") {
    options.wrapper = zorcrate::DeflateWrapper::kGzip;
  } else if (wrapper_name == "raw64") {
    // Deflate64: окно 64 КБ и длинные совпадения.
    options.wrapper = zorcrate::DeflateWrapper::kRaw;
    options.deflate64 = true;
  } else {
    std::fprintf(stderr, "неизвестная оболочка: %s\n", wrapper_name.c_str());
    return 2;
  }

  if (argc == 5 && std::strcmp(argv[3], "--bench") == 0) {
    return RunBenchmark(wrapper_name, argv[2], std::atoi(argv[4]),
                        options.wrapper);
  }

  auto input = zorcrate::OpenStdioFileReader(argv[2]);
  if (!input.ok()) {
    std::fprintf(stderr, "ошибка: %s\n", input.status().message().c_str());
    return 1;
  }

  auto output = zorcrate::CreateStdioFileWriter(argv[3]);
  if (!output.ok()) {
    std::fprintf(stderr, "ошибка: %s\n", output.status().message().c_str());
    return 1;
  }

  auto stats = zorcrate::Inflate(input.value().get(), output.value().get(), options);
  if (!stats.ok()) {
    std::fprintf(stderr, "ошибка распаковки: %s\n",
                 stats.status().message().c_str());
    return 1;
  }

  ZORCRATE_UNUSED_OK(output.value()->Flush());

  std::fprintf(stderr, "прочитано %" PRIu64 ", записано %" PRIu64
                       ", остаток битов %u\n",
               stats.value().bytes_in, stats.value().bytes_out,
               stats.value().trailing_bits);
  return 0;
}
