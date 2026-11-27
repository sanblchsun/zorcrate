// probe.cpp — средство разработки: читает архив ядром Zorcrate и печатает
// содержимое в виде, пригодном для машинной сверки с эталоном.
//
// Нужно, чтобы проверять свои парсеры против системных архиваторов на
// больших наборах файлов. В поставку не входит.

#include <cinttypes>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include "zorcrate/archive/path.h"
#include "zorcrate/archive/reader.h"
#include "zorcrate/codec/crc32.h"
#include "zorcrate/format/cab/cab_reader.h"
#include "zorcrate/format/iso/iso_reader.h"
#include "zorcrate/format/packed/packed_reader.h"
#ifdef ZORCRATE_HAVE_UNRAR
#include "zorcrate/format/rar/rar_reader.h"
#endif
#include "zorcrate/format/sevenzip/sevenzip_reader.h"
#include "zorcrate/format/tar/tar_reader.h"
#include "zorcrate/format/zip/zip_reader.h"
#include "zorcrate/io/file_stream.h"

namespace {

// Имя файла без каталога: из него берётся имя элемента у форматов,
// которые имён не хранят (gz, bz2).
std::string BaseName(const std::string& path) {
  const size_t slash = path.find_last_of("/\\");
  return slash == std::string::npos ? path : path.substr(slash + 1);
}

const char* KindName(zorcrate::EntryKind kind) {
  switch (kind) {
    case zorcrate::EntryKind::kFile:      return "файл";
    case zorcrate::EntryKind::kDirectory: return "каталог";
    case zorcrate::EntryKind::kSymlink:   return "ссылка";
    case zorcrate::EntryKind::kHardLink:  return "жсылка";
    case zorcrate::EntryKind::kSpecial:   return "особый";
  }
  return "?";
}

// Считает CRC распакованных данных, ничего не сохраняя: так проверяется,
// что распаковка даёт в точности те же байты, что у эталона.
class CrcSink : public zorcrate::ExtractSink {
 public:
  struct Item {
    std::string path;
    uint64_t size = 0;
    uint32_t crc = 0;
    bool ok = false;
  };

  zorcrate::Result<zorcrate::Writer*> BeginEntry(size_t, const zorcrate::Entry& entry) override {
    current_ = Item{entry.path, 0, 0, false};
    writer_.Reset();
    return entry.has_content() ? static_cast<zorcrate::Writer*>(&writer_) : nullptr;
  }

  zorcrate::Status EndEntry(size_t, const zorcrate::Entry& entry,
                       const zorcrate::Status& result) override {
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
    return zorcrate::Status::Ok();
  }

  const std::vector<Item>& items() const { return items_; }

 private:
  class CrcWriter : public zorcrate::Writer {
   public:
    zorcrate::Status Write(const void* buffer, size_t size) override {
      crc_.Update(buffer, size);
      size_ += size;
      return zorcrate::Status::Ok();
    }
    void Reset() {
      crc_.Reset();
      size_ = 0;
    }
    uint32_t crc() const { return crc_.value(); }
    uint64_t size() const { return size_; }

   private:
    zorcrate::Crc32 crc_;
    uint64_t size_ = 0;
  };

  CrcWriter writer_;
  Item current_;
  std::vector<Item> items_;
};

int Usage() {
  std::fprintf(stderr,
               "Использование: zorcrate_probe <list|crc|info> <файл-архива> "
               "[--charset <имя>] [--password <пароль>]\n");
  return 2;
}

// Кодировка имён для записей ZIP без признака UTF-8.
bool ParseCharset(const std::string& name, zorcrate::Charset* out) {
  if (name == "utf8")   { *out = zorcrate::Charset::kUtf8;   return true; }
  if (name == "cp437")  { *out = zorcrate::Charset::kCp437;  return true; }
  if (name == "cp866")  { *out = zorcrate::Charset::kCp866;  return true; }
  if (name == "cp1251") { *out = zorcrate::Charset::kCp1251; return true; }
  if (name == "cp850")  { *out = zorcrate::Charset::kCp850;  return true; }
  if (name == "cp852")  { *out = zorcrate::Charset::kCp852;  return true; }
  return false;
}

}  // namespace

int main(int argc, char** argv) {
  if (argc < 3) return Usage();

  const std::string command = argv[1];
  const std::string path = argv[2];

  zorcrate::Charset fallback_charset = zorcrate::Charset::kCp437;
  std::string password;

  for (int i = 3; i < argc; ++i) {
    const std::string argument = argv[i];
    if (argument == "--charset" && i + 1 < argc) {
      if (!ParseCharset(argv[++i], &fallback_charset)) {
        std::fprintf(stderr, "неизвестная кодировка: %s\n", argv[i]);
        return 2;
      }
    } else if (argument == "--password" && i + 1 < argc) {
      password = argv[++i];
    } else {
      return Usage();
    }
  }

  auto source = zorcrate::OpenStdioFileReader(path);
  if (!source.ok()) {
    std::fprintf(stderr, "ошибка: %s\n", source.status().message().c_str());
    return 1;
  }

  zorcrate::OpenOptions options;
  options.tolerate_errors = false;

  zorcrate::FixedPassword password_source(password);
  if (!password.empty()) options.password = &password_source;

  // Формат определяется по началу данных. Сигнатуры у ZIP может не быть
  // (самораспаковывающийся архив), поэтому он пробуется и как запасной
  // вариант: его опознание опирается на запись конца файла.
  uint8_t probe[1024] = {};
  size_t probe_size = 0;
  {
    auto got = source.value()->Read(probe, sizeof(probe));
    if (got.ok()) probe_size = got.value();
    ZORCRATE_UNUSED_OK(source.value()->Seek(0));
  }

  zorcrate::Result<zorcrate::ArchiveReaderPtr> archive =
      zorcrate::Fail(zorcrate::Error::kNotArchive, "формат не определён");

  zorcrate::zip::ZipOpenOptions zip_options;
  zip_options.common = options;
  zip_options.fallback_charset = fallback_charset;

  zorcrate::packed::Method packed_method = zorcrate::packed::Method::kGzip;

  if (zorcrate::packed::LooksLikePacked(probe, probe_size, &packed_method)) {
    zorcrate::packed::PackedOpenOptions packed_options;
    packed_options.common = options;
    packed_options.archive_name = BaseName(path);
    archive = zorcrate::packed::Open(source.value().get(), packed_method,
                                packed_options);
  } else if (zorcrate::cab::LooksLikeCab(probe, probe_size)) {
    archive = zorcrate::cab::Open(source.value().get(), options);
  } else if (zorcrate::iso::LooksLikeIso(source.value().get())) {
    archive = zorcrate::iso::Open(source.value().get(), options);
#ifdef ZORCRATE_HAVE_UNRAR
  } else if (zorcrate::rar::LooksLikeRar(probe, probe_size)) {
    // RAR открывается по пути: распаковщик RARLAB работает с файлом сам.
    archive = zorcrate::rar::Open(path, options);
#endif
  } else if (zorcrate::sevenzip::LooksLikeSevenZip(probe, probe_size)) {
    archive = zorcrate::sevenzip::Open(source.value().get(), options);
  } else if (zorcrate::zip::LooksLikeZip(probe, probe_size)) {
    archive = zorcrate::zip::Open(source.value().get(), zip_options);
  } else if (zorcrate::tar::LooksLikeTar(probe, probe_size)) {
    archive = zorcrate::tar::Open(source.value().get(), options);
  } else {
    // Запасной путь: у ZIP опознание не зависит от начала файла.
    archive = zorcrate::zip::Open(source.value().get(), zip_options);
  }

  if (!archive.ok()) {
    std::fprintf(stderr, "ошибка: %s\n", archive.status().message().c_str());
    return 1;
  }

  zorcrate::ArchiveReader* reader = archive.value().get();

  if (command == "info") {
    std::printf("формат: %s\n", reader->info().format_name.c_str());
    if (!reader->info().comment.empty()) {
      std::printf("комментарий: %s\n", reader->info().comment.c_str());
    }
    std::printf("элементов: %zu\n", reader->EntryCount());
    for (const auto& warning : reader->info().warnings) {
      std::printf("предупреждение: %s\n", warning.c_str());
    }
    return 0;
  }

  if (command == "list") {
    // Формат строки рассчитан на сравнение с выводом эталона.
    for (size_t i = 0; i < reader->EntryCount(); ++i) {
      const zorcrate::Entry& entry = reader->EntryAt(i);
      std::printf("%-8s %12" PRIu64 "  %s", KindName(entry.kind), entry.size,
                  entry.path.c_str());
      if (!entry.link_target.empty()) {
        std::printf(" -> %s", entry.link_target.c_str());
      }
      if (entry.unix_mode) std::printf("  [%04o]", *entry.unix_mode);
      if (!entry.method.empty()) std::printf("  %s", entry.method.c_str());
      if (entry.encrypted) std::printf("  ЗАШИФРОВАН");
      if (entry.modified) {
        std::printf("  mtime=%" PRId64, entry.modified->unix_seconds);
        if (entry.modified->nanoseconds != 0) {
          std::printf(".%09u", entry.modified->nanoseconds);
        }
      }
      // Обезвреженный путь печатаем, только если он отличается: так заметны
      // архивы с опасными именами.
      const auto sanitized = zorcrate::SanitizeArchivePath(entry.path);
      if (sanitized.value != entry.path) {
        std::printf("  (безопасно: %s)", sanitized.value.c_str());
      }
      std::printf("\n");
    }
    return 0;
  }

  if (command == "crc") {
    CrcSink sink;
    const zorcrate::Status status = reader->Extract({}, &sink);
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
