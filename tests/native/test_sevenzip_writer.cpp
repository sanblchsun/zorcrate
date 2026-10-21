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
#include "zor/archive/reader.h"
#include "zor/format/sevenzip/sevenzip_reader.h"
#include "zor/format/sevenzip/sevenzip_writer.h"
#include "zor/io/stream.h"

namespace {

struct Item {
  std::string path;
  std::string data;
  bool directory = false;
};

// Создаёт архив из набора элементов и возвращает его байты.
zor::Result<std::vector<uint8_t>> Build(
    const std::vector<Item>& items,
    const zor::sevenzip::WriteOptions& options) {
  zor::MemoryWriter output;
  auto writer = zor::sevenzip::SevenZipWriter::Create(&output, options);
  if (!writer.ok()) return writer.status();

  for (const Item& item : items) {
    zor::EntryRequest request;
    request.path = item.path;
    request.modified = zor::Timestamp{1'700'000'000, 0,
                                      zor::Timestamp::Precision::kSecond};
    if (item.directory) {
      request.kind = zor::EntryKind::kDirectory;
      const zor::Status status = writer.value()->AddDirectory(request);
      if (!status.ok()) return status;
      continue;
    }
    zor::MemoryReader content(item.data.data(), item.data.size());
    const zor::Status status = writer.value()->AddFile(request, &content);
    if (!status.ok()) return status;
  }

  const zor::Status status = writer.value()->Finish();
  if (!status.ok()) return status;
  return output.TakeData();
}

// Приёмник, собирающий распакованное по элементам.
class Collector : public zor::ExtractSink {
 public:
  zor::Result<zor::Writer*> BeginEntry(size_t index,
                                       const zor::Entry& entry) override {
    (void)index;
    paths.push_back(entry.path);
    contents.emplace_back();
    current_ = std::make_unique<zor::MemoryWriter>();
    return current_.get();
  }

  zor::Status EndEntry(size_t index, const zor::Entry& entry,
                       const zor::Status& result) override {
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
  std::unique_ptr<zor::MemoryWriter> current_;
};

// Читает архив нашим же разбором.
struct ReadBack {
  zor::Status status;
  std::vector<std::string> paths;
  std::vector<std::string> contents;
  std::vector<uint64_t> sizes;
  std::vector<bool> directories;
  std::vector<bool> has_time;
};

ReadBack Read(const std::vector<uint8_t>& archive) {
  ReadBack result;
  zor::MemoryReader source(archive);
  zor::OpenOptions options;
  auto reader = zor::sevenzip::Open(&source, options);
  if (!reader.ok()) {
    result.status = reader.status();
    return result;
  }

  for (size_t i = 0; i < reader.value()->EntryCount(); ++i) {
    const zor::Entry& entry = reader.value()->EntryAt(i);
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

ZOR_TEST(SevenZipWriter_архив_читается_нашим_разбором) {
  const std::vector<Item> items = {
      {"readme.txt", "Проверка записи 7z.\n", false},
      {"каталог", "", true},
      {"каталог/вложенный.txt", std::string(50000, 'x'), false},
      {"пусто.txt", "", false},
  };

  auto archive = Build(items, {});
  ZOR_EXPECT_OK(archive.status());
  if (!archive.ok()) return;

  ReadBack back = Read(archive.value());
  ZOR_EXPECT_OK(back.status);
  ZOR_EXPECT_EQ(back.sizes.size(), size_t{4});

  // Содержимое: пустой файл потока не имеет, поэтому в выдаче его данные
  // пустые, но сам элемент на месте.
  ZOR_EXPECT_EQ(back.paths.size(), size_t{4});
  for (size_t i = 0; i < back.paths.size() && i < back.contents.size(); ++i) {
    for (const Item& item : items) {
      if (item.path == back.paths[i] && !item.directory) {
        ZOR_EXPECT_TRUE(back.contents[i] == item.data);
      }
    }
  }
}

ZOR_TEST(SevenZipWriter_каталоги_и_пустые_файлы_различаются) {
  // В 7z и каталог, и пустой файл не имеют потока данных: различает их
  // один бит в оглавлении. Перепутать его — значит превратить файлы в
  // каталоги при распаковке.
  const std::vector<Item> items = {
      {"каталог", "", true},
      {"пусто.txt", "", false},
  };

  auto archive = Build(items, {});
  ZOR_EXPECT_OK(archive.status());
  if (!archive.ok()) return;

  ReadBack back = Read(archive.value());
  ZOR_EXPECT_OK(back.status);
  ZOR_EXPECT_EQ(back.directories.size(), size_t{2});
  if (back.directories.size() == 2) {
    ZOR_EXPECT_TRUE(back.directories[0]);
    ZOR_EXPECT_FALSE(back.directories[1]);
  }
}

ZOR_TEST(SevenZipWriter_время_сохраняется) {
  auto archive = Build({{"файл.txt", "данные", false}}, {});
  ZOR_EXPECT_OK(archive.status());
  if (!archive.ok()) return;

  ReadBack back = Read(archive.value());
  ZOR_EXPECT_OK(back.status);
  ZOR_EXPECT_EQ(back.has_time.size(), size_t{1});
  if (!back.has_time.empty()) ZOR_EXPECT_TRUE(back.has_time[0]);
}

ZOR_TEST(SevenZipWriter_файл_больше_сплошного_блока) {
  // Файл, не влезающий в блок, сжимается отдельной папкой и потоком.
  // Проверяется именно стык: начало файла уже прочитано в блок, и его
  // нельзя потерять.
  zor::sevenzip::WriteOptions options;
  options.solid_block_size = 4096;

  std::string big;
  for (int i = 0; i < 20000; ++i) big += static_cast<char>(i * 7 + i / 5);

  const std::vector<Item> items = {
      {"мелкий.txt", "начало", false},
      {"крупный.bin", big, false},
      {"после.txt", "конец", false},
  };

  auto archive = Build(items, options);
  ZOR_EXPECT_OK(archive.status());
  if (!archive.ok()) return;

  ReadBack back = Read(archive.value());
  ZOR_EXPECT_OK(back.status);
  ZOR_EXPECT_EQ(back.contents.size(), size_t{3});
  if (back.contents.size() == 3) {
    ZOR_EXPECT_TRUE(back.contents[0] == "начало");
    ZOR_EXPECT_TRUE(back.contents[1] == big);
    ZOR_EXPECT_TRUE(back.contents[2] == "конец");
  }
}

ZOR_TEST(SevenZipWriter_без_сжатия) {
  zor::sevenzip::WriteOptions options;
  options.level = 0;

  const std::string data(10000, 'z');
  auto archive = Build({{"файл.bin", data, false}}, options);
  ZOR_EXPECT_OK(archive.status());
  if (!archive.ok()) return;

  ReadBack back = Read(archive.value());
  ZOR_EXPECT_OK(back.status);
  if (!back.contents.empty()) ZOR_EXPECT_TRUE(back.contents[0] == data);
}

ZOR_TEST(SevenZipWriter_несжатое_оглавление_читается) {
  zor::sevenzip::WriteOptions options;
  options.compress_header = false;

  auto archive = Build({{"файл.txt", "данные", false}}, options);
  ZOR_EXPECT_OK(archive.status());
  if (!archive.ok()) return;

  ReadBack back = Read(archive.value());
  ZOR_EXPECT_OK(back.status);
  if (!back.contents.empty()) ZOR_EXPECT_TRUE(back.contents[0] == "данные");
}

ZOR_TEST(SevenZipWriter_пустой_архив) {
  auto archive = Build({}, {});
  ZOR_EXPECT_OK(archive.status());
  if (!archive.ok()) return;
  ZOR_EXPECT_EQ(archive.value().size(), size_t{32});

  ReadBack back = Read(archive.value());
  ZOR_EXPECT_OK(back.status);
  ZOR_EXPECT_EQ(back.sizes.size(), size_t{0});
}

ZOR_TEST(SevenZipWriter_путь_приводится_к_допустимому) {
  // Ведущие слэши, обратные слэши и части «.» в архиве не пишут.
  auto archive = Build({{"/каталог\\\\./файл.txt", "данные", false}}, {});
  ZOR_EXPECT_OK(archive.status());
  if (!archive.ok()) return;

  ReadBack back = Read(archive.value());
  ZOR_EXPECT_OK(back.status);
  if (!back.paths.empty()) {
    ZOR_EXPECT_EQ(back.paths[0], std::string("каталог/файл.txt"));
  }
}

ZOR_TEST(SevenZipWriter_отвергает_недопустимый_уровень) {
  zor::sevenzip::WriteOptions options;
  options.level = 15;
  zor::MemoryWriter output;
  auto writer = zor::sevenzip::SevenZipWriter::Create(&output, options);
  ZOR_EXPECT_ERROR(writer.status(), zor::Error::kInvalidArgument);
}
