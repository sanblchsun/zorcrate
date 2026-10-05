// probe.cpp — средство разработки: читает архив ядром Zor и печатает
// содержимое в виде, пригодном для машинной сверки с эталоном.
//
// Нужно, чтобы проверять свои парсеры против системных архиваторов на
// больших наборах файлов. В поставку не входит.

#include <cinttypes>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include "zor/archive/path.h"
#include "zor/archive/reader.h"
#include "zor/codec/crc32.h"
#include "zor/format/tar/tar_reader.h"
#include "zor/io/file_stream.h"

namespace {

const char* KindName(zor::EntryKind kind) {
  switch (kind) {
    case zor::EntryKind::kFile:      return "файл";
    case zor::EntryKind::kDirectory: return "каталог";
    case zor::EntryKind::kSymlink:   return "ссылка";
    case zor::EntryKind::kHardLink:  return "жсылка";
    case zor::EntryKind::kSpecial:   return "особый";
  }
  return "?";
}

// Считает CRC распакованных данных, ничего не сохраняя: так проверяется,
// что распаковка даёт в точности те же байты, что у эталона.
class CrcSink : public zor::ExtractSink {
 public:
  struct Item {
    std::string path;
    uint64_t size = 0;
    uint32_t crc = 0;
    bool ok = false;
  };

  zor::Result<zor::Writer*> BeginEntry(size_t, const zor::Entry& entry) override {
    current_ = Item{entry.path, 0, 0, false};
    writer_.Reset();
    return entry.has_content() ? static_cast<zor::Writer*>(&writer_) : nullptr;
  }

  zor::Status EndEntry(size_t, const zor::Entry& entry,
                       const zor::Status& result) override {
    if (entry.has_content()) {
      current_.size = writer_.size();
      current_.crc = writer_.crc();
      current_.ok = result.ok();
      if (!result.ok()) {
        std::fprintf(stderr, "  ошибка на \"%s\": %s\n", entry.path.c_str(),
                     result.message().c_str());
      }
      items_.push_back(current_);
    }
    return zor::Status::Ok();
  }

  const std::vector<Item>& items() const { return items_; }

 private:
  class CrcWriter : public zor::Writer {
   public:
    zor::Status Write(const void* buffer, size_t size) override {
      crc_.Update(buffer, size);
      size_ += size;
      return zor::Status::Ok();
    }
    void Reset() {
      crc_.Reset();
      size_ = 0;
    }
    uint32_t crc() const { return crc_.value(); }
    uint64_t size() const { return size_; }

   private:
    zor::Crc32 crc_;
    uint64_t size_ = 0;
  };

  CrcWriter writer_;
  Item current_;
  std::vector<Item> items_;
};

int Usage() {
  std::fprintf(stderr,
               "Использование: zor_probe <list|crc|info> <файл-архива>\n");
  return 2;
}

}  // namespace

int main(int argc, char** argv) {
  if (argc != 3) return Usage();

  const std::string command = argv[1];
  const std::string path = argv[2];

  auto source = zor::OpenStdioFileReader(path);
  if (!source.ok()) {
    std::fprintf(stderr, "ошибка: %s\n", source.status().message().c_str());
    return 1;
  }

  zor::OpenOptions options;
  options.tolerate_errors = false;

  auto archive = zor::tar::Open(source.value().get(), options);
  if (!archive.ok()) {
    std::fprintf(stderr, "ошибка: %s\n", archive.status().message().c_str());
    return 1;
  }

  zor::ArchiveReader* reader = archive.value().get();

  if (command == "info") {
    std::printf("формат: %s\n", reader->info().format_name.c_str());
    std::printf("элементов: %zu\n", reader->EntryCount());
    for (const auto& warning : reader->info().warnings) {
      std::printf("предупреждение: %s\n", warning.c_str());
    }
    return 0;
  }

  if (command == "list") {
    // Формат строки рассчитан на сравнение с выводом эталона.
    for (size_t i = 0; i < reader->EntryCount(); ++i) {
      const zor::Entry& entry = reader->EntryAt(i);
      std::printf("%-8s %12" PRIu64 "  %s", KindName(entry.kind), entry.size,
                  entry.path.c_str());
      if (!entry.link_target.empty()) {
        std::printf(" -> %s", entry.link_target.c_str());
      }
      if (entry.unix_mode) std::printf("  [%04o]", *entry.unix_mode);
      if (entry.modified) {
        std::printf("  mtime=%" PRId64, entry.modified->unix_seconds);
        if (entry.modified->nanoseconds != 0) {
          std::printf(".%09u", entry.modified->nanoseconds);
        }
      }
      // Обезвреженный путь печатаем, только если он отличается: так заметны
      // архивы с опасными именами.
      const auto sanitized = zor::SanitizeArchivePath(entry.path);
      if (sanitized.value != entry.path) {
        std::printf("  (безопасно: %s)", sanitized.value.c_str());
      }
      std::printf("\n");
    }
    return 0;
  }

  if (command == "crc") {
    CrcSink sink;
    const zor::Status status = reader->Extract({}, &sink);
    if (!status.ok()) {
      std::fprintf(stderr, "ошибка распаковки: %s\n", status.message().c_str());
      return 1;
    }
    for (const auto& item : sink.items()) {
      std::printf("%08X %12" PRIu64 "  %s\n", item.crc, item.size,
                  item.path.c_str());
    }
    return 0;
  }

  return Usage();
}
