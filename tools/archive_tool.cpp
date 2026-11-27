// archive_tool.cpp — средство разработки: создаёт архив ядром Zorcrate.
//
//   archive_tool <архив.zip|архив.7z> [параметры] <путь...>
//
// Формат выбирается по расширению. Общие параметры: --level N.
// Только для zip: --zip64, --comment ТЕКСТ, --password, --aes.
// Только для 7z: --solid БАЙТ, --no-header-compression.
//
// Каталоги обходятся рекурсивно. В поставку не входит.

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dirent.h>
#include <string>
#include <sys/stat.h>
#include <unistd.h>
#include <memory>
#include <vector>

#include "zorcrate/format/sevenzip/sevenzip_writer.h"
#include "zorcrate/format/tar/tar_writer.h"
#include "zorcrate/format/zip/zip_writer.h"
#include "zorcrate/codec/deflate.h"
#include "zorcrate/io/file_stream.h"

namespace {

struct Item {
  std::string disk_path;      // путь в файловой системе
  std::string archive_path;   // путь внутри архива
  bool is_directory = false;
  bool is_symlink = false;
};

// Собирает список файлов, обходя каталоги. Порядок устойчивый, чтобы
// повторный запуск давал тот же архив.
void Collect(const std::string& disk_path, const std::string& archive_path,
             std::vector<Item>* out) {
  struct stat info = {};
  if (lstat(disk_path.c_str(), &info) != 0) {
    std::fprintf(stderr, "пропущен (нет доступа): %s\n", disk_path.c_str());
    return;
  }

  if (S_ISLNK(info.st_mode)) {
    out->push_back({disk_path, archive_path, false, true});
    return;
  }

  if (S_ISDIR(info.st_mode)) {
    // Корень обхода с пустым именем в архив не кладём: так получается
    // архив без лишней верхней папки, когда указан «.».
    if (!archive_path.empty()) {
      out->push_back({disk_path, archive_path, true, false});
    }

    DIR* dir = opendir(disk_path.c_str());
    if (dir == nullptr) return;

    std::vector<std::string> names;
    while (const dirent* entry = readdir(dir)) {
      const std::string name = entry->d_name;
      if (name == "." || name == "..") continue;
      names.push_back(name);
    }
    closedir(dir);
    std::sort(names.begin(), names.end());

    for (const std::string& name : names) {
      Collect(disk_path + "/" + name,
              archive_path.empty() ? name : archive_path + "/" + name, out);
    }
    return;
  }

  if (S_ISREG(info.st_mode)) {
    out->push_back({disk_path, archive_path, false, false});
  }
}

zorcrate::Timestamp TimestampOf(const struct stat& info) {
  zorcrate::Timestamp stamp;
  stamp.unix_seconds = info.st_mtime;
  stamp.precision = zorcrate::Timestamp::Precision::kSecond;
  return stamp;
}

}  // namespace

int main(int argc, char** argv) {
  // Без путей тоже осмысленно: получается пустой архив.
  if (argc < 2) {
    std::fprintf(stderr,
                 "Использование: archive_tool <архив.zip|архив.7z> "
                 "[--level N] [--solid БАЙТ] [--zip64] [--comment ТЕКСТ] "
                 "<путь...>\n");
    return 2;
  }

  const std::string archive_path = argv[1];
  zorcrate::zip::WriteOptions zip_options;
  zorcrate::sevenzip::WriteOptions seven_options;
  std::vector<std::string> inputs;

  const auto ends_with = [&archive_path](const std::string& suffix) {
    return archive_path.size() >= suffix.size() &&
           archive_path.compare(archive_path.size() - suffix.size(),
                                suffix.size(), suffix) == 0;
  };
  const bool make_seven = ends_with(".7z");
  const bool make_tgz = ends_with(".tar.gz") || ends_with(".tgz");
  const bool make_tar = ends_with(".tar") || make_tgz;

  for (int i = 2; i < argc; ++i) {
    const std::string argument = argv[i];
    if (argument == "--level" && i + 1 < argc) {
      const int level = std::atoi(argv[++i]);
      zip_options.level = level;
      seven_options.level = level;
    } else if (argument == "--zip64") {
      zip_options.force_zip64 = true;
    } else if (argument == "--comment" && i + 1 < argc) {
      zip_options.comment = argv[++i];
    } else if (argument == "--password" && i + 1 < argc) {
      zip_options.password = argv[++i];
    } else if (argument == "--solid" && i + 1 < argc) {
      seven_options.solid_block_size = std::strtoull(argv[++i], nullptr, 10);
    } else if (argument == "--no-header-compression") {
      seven_options.compress_header = false;
    } else if (argument == "--aes" && i + 1 < argc) {
      const int bits = std::atoi(argv[++i]);
      zip_options.aes_strength = bits == 128  ? zorcrate::zip::AesStrength::kAes128
                                 : bits == 192 ? zorcrate::zip::AesStrength::kAes192
                                               : zorcrate::zip::AesStrength::kAes256;
    } else {
      inputs.push_back(argument);
    }
  }

  auto output = zorcrate::CreateStdioSeekableWriter(archive_path);
  if (!output.ok()) {
    std::fprintf(stderr, "ошибка: %s\n", output.status().message().c_str());
    return 1;
  }

  // tar пишется строго вперёд, поэтому для tar.gz между ним и файлом
  // ставится сжимающий поток — без временного файла.
  std::unique_ptr<zorcrate::DeflatingWriter> gzip;
  zorcrate::Writer* sink = output.value().get();
  if (make_tgz) {
    zorcrate::DeflateOptions gzip_options;
    gzip_options.level = zip_options.level;
    gzip_options.wrapper = zorcrate::DeflateWrapper::kGzip;
    gzip = std::make_unique<zorcrate::DeflatingWriter>(sink, gzip_options);
    sink = gzip.get();
  }

  zorcrate::ArchiveWriterPtr writer;
  if (make_tar) {
    auto created = zorcrate::tar::Create(sink, zorcrate::tar::WriteOptions());
    if (!created.ok()) {
      std::fprintf(stderr, "ошибка: %s\n", created.status().message().c_str());
      return 1;
    }
    writer = std::move(created.value());
  } else if (make_seven) {
    auto created = zorcrate::sevenzip::SevenZipWriter::Create(output.value().get(),
                                                         seven_options);
    if (!created.ok()) {
      std::fprintf(stderr, "ошибка: %s\n", created.status().message().c_str());
      return 1;
    }
    writer = std::move(created.value());
  } else {
    auto created = zorcrate::zip::ZipWriter::Create(output.value().get(),
                                               zip_options);
    if (!created.ok()) {
      std::fprintf(stderr, "ошибка: %s\n", created.status().message().c_str());
      return 1;
    }
    writer = std::move(created.value());
  }

  std::vector<Item> items;
  for (const std::string& input : inputs) {
    // Имя внутри архива — последний элемент пути.
    std::string base = input;
    while (!base.empty() && base.back() == '/') base.pop_back();
    const size_t slash = base.find_last_of('/');
    std::string name =
        slash == std::string::npos ? base : base.substr(slash + 1);
    if (name == ".") name.clear();
    Collect(input, name, &items);
  }

  for (const Item& item : items) {
    zorcrate::EntryRequest request;
    request.path = item.archive_path;

    struct stat info = {};
    if (lstat(item.disk_path.c_str(), &info) == 0) {
      request.modified = TimestampOf(info);
      request.unix_mode = static_cast<uint32_t>(info.st_mode);
      // tar пишет размер в заголовок перед данными: узнать его потом
      // уже нельзя.
      if (S_ISREG(info.st_mode)) {
        request.size = static_cast<uint64_t>(info.st_size);
      }
    }

    zorcrate::Status status = zorcrate::Status::Ok();

    if (item.is_directory) {
      request.kind = zorcrate::EntryKind::kDirectory;
      status = writer->AddDirectory(request);
    } else if (item.is_symlink) {
      std::string target(1024, '\0');
      const ssize_t length =
          readlink(item.disk_path.c_str(), target.data(), target.size());
      if (length < 0) {
        std::fprintf(stderr, "не прочитана ссылка: %s\n",
                     item.disk_path.c_str());
        continue;
      }
      target.resize(static_cast<size_t>(length));
      status = writer->AddSymlink(request, target);
    } else {
      auto content = zorcrate::OpenStdioFileReader(item.disk_path);
      if (!content.ok()) {
        std::fprintf(stderr, "не открыт файл %s: %s\n",
                     item.disk_path.c_str(),
                     content.status().message().c_str());
        continue;
      }
      status = writer->AddFile(request, content.value().get());
    }

    if (!status.ok()) {
      std::fprintf(stderr, "ошибка на \"%s\": %s\n",
                   item.archive_path.c_str(), status.message().c_str());
      return 1;
    }
  }

  const zorcrate::Status status = writer->Finish();
  if (!status.ok()) {
    std::fprintf(stderr, "ошибка завершения: %s\n", status.message().c_str());
    return 1;
  }

  // Сжимающий поток закрывается после архива: в его концовке лежат
  // контрольная сумма и размер.
  if (gzip != nullptr) {
    const zorcrate::Status closed = gzip->Finish();
    if (!closed.ok()) {
      std::fprintf(stderr, "ошибка сжатия: %s\n", closed.message().c_str());
      return 1;
    }
  }

  std::printf("создано элементов: %zu\n", writer->entry_count());
  return 0;
}
