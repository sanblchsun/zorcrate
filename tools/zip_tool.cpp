// zip_tool.cpp — средство разработки: создаёт архив ZIP ядром Zor.
//
//   zip_tool <архив.zip> [--level N] [--zip64] [--comment ТЕКСТ] <путь...>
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
#include <vector>

#include "zor/format/zip/zip_writer.h"
#include "zor/io/file_stream.h"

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
    out->push_back({disk_path, archive_path, true, false});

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
      Collect(disk_path + "/" + name, archive_path + "/" + name, out);
    }
    return;
  }

  if (S_ISREG(info.st_mode)) {
    out->push_back({disk_path, archive_path, false, false});
  }
}

zor::Timestamp TimestampOf(const struct stat& info) {
  zor::Timestamp stamp;
  stamp.unix_seconds = info.st_mtime;
  stamp.precision = zor::Timestamp::Precision::kSecond;
  return stamp;
}

}  // namespace

int main(int argc, char** argv) {
  if (argc < 3) {
    std::fprintf(stderr,
                 "Использование: zip_tool <архив.zip> [--level N] [--zip64] "
                 "[--comment ТЕКСТ] <путь...>\n");
    return 2;
  }

  const std::string archive_path = argv[1];
  zor::zip::WriteOptions options;
  std::vector<std::string> inputs;

  for (int i = 2; i < argc; ++i) {
    const std::string argument = argv[i];
    if (argument == "--level" && i + 1 < argc) {
      options.level = std::atoi(argv[++i]);
    } else if (argument == "--zip64") {
      options.force_zip64 = true;
    } else if (argument == "--comment" && i + 1 < argc) {
      options.comment = argv[++i];
    } else if (argument == "--password" && i + 1 < argc) {
      options.password = argv[++i];
    } else if (argument == "--aes" && i + 1 < argc) {
      const int bits = std::atoi(argv[++i]);
      options.aes_strength = bits == 128  ? zor::zip::AesStrength::kAes128
                             : bits == 192 ? zor::zip::AesStrength::kAes192
                                           : zor::zip::AesStrength::kAes256;
    } else {
      inputs.push_back(argument);
    }
  }

  auto output = zor::CreateStdioSeekableWriter(archive_path);
  if (!output.ok()) {
    std::fprintf(stderr, "ошибка: %s\n", output.status().message().c_str());
    return 1;
  }

  auto writer = zor::zip::ZipWriter::Create(output.value().get(), options);
  if (!writer.ok()) {
    std::fprintf(stderr, "ошибка: %s\n", writer.status().message().c_str());
    return 1;
  }

  std::vector<Item> items;
  for (const std::string& input : inputs) {
    // Имя внутри архива — последний элемент пути.
    std::string base = input;
    while (!base.empty() && base.back() == '/') base.pop_back();
    const size_t slash = base.find_last_of('/');
    const std::string name =
        slash == std::string::npos ? base : base.substr(slash + 1);
    Collect(input, name, &items);
  }

  for (const Item& item : items) {
    zor::zip::EntryRequest request;
    request.path = item.archive_path;

    struct stat info = {};
    if (lstat(item.disk_path.c_str(), &info) == 0) {
      request.modified = TimestampOf(info);
      request.unix_mode = static_cast<uint32_t>(info.st_mode);
    }

    zor::Status status = zor::Status::Ok();

    if (item.is_directory) {
      request.kind = zor::EntryKind::kDirectory;
      status = writer.value()->AddDirectory(request);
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
      status = writer.value()->AddSymlink(request, target);
    } else {
      auto content = zor::OpenStdioFileReader(item.disk_path);
      if (!content.ok()) {
        std::fprintf(stderr, "не открыт файл %s: %s\n",
                     item.disk_path.c_str(),
                     content.status().message().c_str());
        continue;
      }
      status = writer.value()->AddFile(request, content.value().get());
    }

    if (!status.ok()) {
      std::fprintf(stderr, "ошибка на \"%s\": %s\n",
                   item.archive_path.c_str(), status.message().c_str());
      return 1;
    }
  }

  const zor::Status status = writer.value()->Finish();
  if (!status.ok()) {
    std::fprintf(stderr, "ошибка завершения: %s\n", status.message().c_str());
    return 1;
  }

  std::printf("создано элементов: %zu\n", writer.value()->entry_count());
  return 0;
}
