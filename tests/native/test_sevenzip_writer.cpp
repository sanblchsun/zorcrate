// Запись архивов 7z.
//
// Главная проверка записи — чтение созданных архивов самим 7-Zip, она
// делается scripts/verify-7z-writer.py. Здесь закреплено то, что удобнее
// проверять напрямую: что архив читается нашим же разбором и что
// переживают при этом метаданные, пустые файлы и границы сплошного блока.

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "framework.h"
#include "zorcrate/archive/reader.h"
#include "zorcrate/format/sevenzip/sevenzip_reader.h"
#include "zorcrate/format/sevenzip/sevenzip_writer.h"
#include "zorcrate/io/stream.h"

namespace {

struct Item {
  std::string path;
  std::string data;
  bool directory = false;
};

// Создаёт архив из набора элементов и возвращает его байты.
zorcrate::Result<std::vector<uint8_t>> Build(
    const std::vector<Item>& items,
    const zorcrate::sevenzip::WriteOptions& options) {
  zorcrate::MemoryWriter output;
  auto writer = zorcrate::sevenzip::SevenZipWriter::Create(&output, options);
  if (!writer.ok()) return writer.status();

  for (const Item& item : items) {
    zorcrate::EntryRequest request;
    request.path = item.path;
    request.modified = zorcrate::Timestamp{1'700'000'000, 0,
                                      zorcrate::Timestamp::Precision::kSecond};
    if (item.directory) {
      request.kind = zorcrate::EntryKind::kDirectory;
      const zorcrate::Status status = writer.value()->AddDirectory(request);
      if (!status.ok()) return status;
      continue;
    }
    zorcrate::MemoryReader content(item.data.data(), item.data.size());
    const zorcrate::Status status = writer.value()->AddFile(request, &content);
    if (!status.ok()) return status;
  }

  const zorcrate::Status status = writer.value()->Finish();
  if (!status.ok()) return status;
  return output.TakeData();
}

// Приёмник, собирающий распакованное по элементам.
class Collector : public zorcrate::ExtractSink {
 public:
  zorcrate::Result<zorcrate::Writer*> BeginEntry(size_t index,
                                       const zorcrate::Entry& entry) override {
    (void)index;
    paths.push_back(entry.path);
    contents.emplace_back();
    current_ = std::make_unique<zorcrate::MemoryWriter>();
    return current_.get();
  }

  zorcrate::Status EndEntry(size_t index, const zorcrate::Entry& entry,
                       const zorcrate::Status& result) override {
    (void)index;
    (void)entry;
    if (current_ != nullptr) {
      const std::vector<uint8_t> data = current_->TakeData();
      contents.back().assign(data.begin(), data.end());
      current_.reset();
    }
    return result;
  }

  bool ReportProgress(uint64_t, uint64_t) override { return true; }

  std::vector<std::string> paths;
  std::vector<std::string> contents;

 private:
  std::unique_ptr<zorcrate::MemoryWriter> current_;
};

// Читает архив нашим же разбором.
struct ReadBack {
  zorcrate::Status status;
  std::vector<std::string> paths;
  std::vector<std::string> contents;
  std::vector<uint64_t> sizes;
  std::vector<bool> directories;
  std::vector<bool> has_time;
};

ReadBack Read(const std::vector<uint8_t>& archive) {
  ReadBack result;
  zorcrate::MemoryReader source(archive);
  zorcrate::OpenOptions options;
  auto reader = zorcrate::sevenzip::Open(&source, options);
  if (!reader.ok()) {
    result.status = reader.status();
    return result;
  }

  for (size_t i = 0; i < reader.value()->EntryCount(); ++i) {
    const zorcrate::Entry& entry = reader.value()->EntryAt(i);
    result.sizes.push_back(entry.size);
    result.directories.push_back(entry.is_dir());
    result.has_time.push_back(entry.modified.has_value());
  }

  Collector collector;
  result.status = reader.value()->Extract({}, &collector);
  result.paths = std::move(collector.paths);
  result.contents = std::move(collector.contents);
  return result;
}

}  // namespace

ZORCRATE_TEST(SevenZipWriter_архив_читается_нашим_разбором) {
  const std::vector<Item> items = {
      {"readme.txt", "Проверка записи 7z.\n", false},
      {"каталог", "", true},
      {"каталог/вложенный.txt", std::string(50000, 'x'), false},
      {"пусто.txt", "", false},
  };

  auto archive = Build(items, {});
  ZORCRATE_EXPECT_OK(archive.status());
  if (!archive.ok()) return;

  ReadBack back = Read(archive.value());
  ZORCRATE_EXPECT_OK(back.status);
  ZORCRATE_EXPECT_EQ(back.sizes.size(), size_t{4});

  // Содержимое: пустой файл потока не имеет, поэтому в выдаче его данные
  // пустые, но сам элемент на месте.
  ZORCRATE_EXPECT_EQ(back.paths.size(), size_t{4});
  for (size_t i = 0; i < back.paths.size() && i < back.contents.size(); ++i) {
    for (const Item& item : items) {
      if (item.path == back.paths[i] && !item.directory) {
        ZORCRATE_EXPECT_TRUE(back.contents[i] == item.data);
      }
    }
  }
}

ZORCRATE_TEST(SevenZipWriter_каталоги_и_пустые_файлы_различаются) {
  // В 7z и каталог, и пустой файл не имеют потока данных: различает их
  // один бит в оглавлении. Перепутать его — значит превратить файлы в
  // каталоги при распаковке.
  const std::vector<Item> items = {
      {"каталог", "", true},
      {"пусто.txt", "", false},
  };

  auto archive = Build(items, {});
  ZORCRATE_EXPECT_OK(archive.status());
  if (!archive.ok()) return;

  ReadBack back = Read(archive.value());
  ZORCRATE_EXPECT_OK(back.status);
  ZORCRATE_EXPECT_EQ(back.directories.size(), size_t{2});
  if (back.directories.size() == 2) {
    ZORCRATE_EXPECT_TRUE(back.directories[0]);
    ZORCRATE_EXPECT_FALSE(back.directories[1]);
  }
}

ZORCRATE_TEST(SevenZipWriter_время_сохраняется) {
  auto archive = Build({{"файл.txt", "данные", false}}, {});
  ZORCRATE_EXPECT_OK(archive.status());
  if (!archive.ok()) return;

  ReadBack back = Read(archive.value());
  ZORCRATE_EXPECT_OK(back.status);
  ZORCRATE_EXPECT_EQ(back.has_time.size(), size_t{1});
  if (!back.has_time.empty()) ZORCRATE_EXPECT_TRUE(back.has_time[0]);
}

ZORCRATE_TEST(SevenZipWriter_файл_больше_сплошного_блока) {
  // Файл, не влезающий в блок, сжимается отдельной папкой и потоком.
  // Проверяется именно стык: начало файла уже прочитано в блок, и его
  // нельзя потерять.
  zorcrate::sevenzip::WriteOptions options;
  options.solid_block_size = 4096;

  std::string big;
  for (int i = 0; i < 20000; ++i) big += static_cast<char>(i * 7 + i / 5);

  const std::vector<Item> items = {
      {"мелкий.txt", "начало", false},
      {"крупный.bin", big, false},
      {"после.txt", "конец", false},
  };

  auto archive = Build(items, options);
  ZORCRATE_EXPECT_OK(archive.status());
  if (!archive.ok()) return;

  ReadBack back = Read(archive.value());
  ZORCRATE_EXPECT_OK(back.status);
  ZORCRATE_EXPECT_EQ(back.contents.size(), size_t{3});
  if (back.contents.size() == 3) {
    ZORCRATE_EXPECT_TRUE(back.contents[0] == "начало");
    ZORCRATE_EXPECT_TRUE(back.contents[1] == big);
    ZORCRATE_EXPECT_TRUE(back.contents[2] == "конец");
  }
}

ZORCRATE_TEST(SevenZipWriter_без_сжатия) {
  zorcrate::sevenzip::WriteOptions options;
  options.level = 0;

  const std::string data(10000, 'z');
  auto archive = Build({{"файл.bin", data, false}}, options);
  ZORCRATE_EXPECT_OK(archive.status());
  if (!archive.ok()) return;

  ReadBack back = Read(archive.value());
  ZORCRATE_EXPECT_OK(back.status);
  if (!back.contents.empty()) ZORCRATE_EXPECT_TRUE(back.contents[0] == data);
}

ZORCRATE_TEST(SevenZipWriter_несжатое_оглавление_читается) {
  zorcrate::sevenzip::WriteOptions options;
  options.compress_header = false;

  auto archive = Build({{"файл.txt", "данные", false}}, options);
  ZORCRATE_EXPECT_OK(archive.status());
  if (!archive.ok()) return;

  ReadBack back = Read(archive.value());
  ZORCRATE_EXPECT_OK(back.status);
  if (!back.contents.empty()) ZORCRATE_EXPECT_TRUE(back.contents[0] == "данные");
}

ZORCRATE_TEST(SevenZipWriter_пустой_архив) {
  auto archive = Build({}, {});
  ZORCRATE_EXPECT_OK(archive.status());
  if (!archive.ok()) return;
  ZORCRATE_EXPECT_EQ(archive.value().size(), size_t{32});

  ReadBack back = Read(archive.value());
  ZORCRATE_EXPECT_OK(back.status);
  ZORCRATE_EXPECT_EQ(back.sizes.size(), size_t{0});
}

ZORCRATE_TEST(SevenZipWriter_путь_приводится_к_допустимому) {
  // Ведущие слэши, обратные слэши и части «.» в архиве не пишут.
  auto archive = Build({{"/каталог\\\\./файл.txt", "данные", false}}, {});
  ZORCRATE_EXPECT_OK(archive.status());
  if (!archive.ok()) return;

  ReadBack back = Read(archive.value());
  ZORCRATE_EXPECT_OK(back.status);
  if (!back.paths.empty()) {
    ZORCRATE_EXPECT_EQ(back.paths[0], std::string("каталог/файл.txt"));
  }
}

ZORCRATE_TEST(SevenZipWriter_отвергает_недопустимый_уровень) {
  zorcrate::sevenzip::WriteOptions options;
  options.level = 15;
  zorcrate::MemoryWriter output;
  auto writer = zorcrate::sevenzip::SevenZipWriter::Create(&output, options);
  ZORCRATE_EXPECT_ERROR(writer.status(), zorcrate::Error::kInvalidArgument);
}
