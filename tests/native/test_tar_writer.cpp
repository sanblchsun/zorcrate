// test_tar_writer.cpp — запись tar.
//
// Главное, что здесь проверяется, — не «записалось без ошибки», а что
// записанное читается обратно и совпадает с исходным. Широкая сверка с
// чужой реализацией (модуль tarfile из Python) — отдельно, в
// scripts/verify-tar-writer.py: свой читатель мог бы повторять ту же
// ошибку, что и свой писатель.

#include <cstring>
#include <string>
#include <vector>

#include "framework.h"
#include "zorcrate/format/tar/tar_reader.h"
#include "zorcrate/format/tar/tar_writer.h"
#include "zorcrate/io/stream.h"

namespace {

zorcrate::EntryRequest FileRequest(const std::string& path, uint64_t size) {
  zorcrate::EntryRequest request;
  request.path = path;
  request.size = size;
  zorcrate::Timestamp moment;
  moment.unix_seconds = 1700000000;
  request.modified = moment;
  return request;
}

// Записывает один файл и возвращает готовый архив.
std::vector<uint8_t> MakeArchive(const std::string& path,
                                 const std::string& content) {
  zorcrate::MemoryWriter output;
  auto writer = zorcrate::tar::Create(&output, zorcrate::tar::WriteOptions());
  if (!writer.ok()) return {};

  zorcrate::MemoryReader source(
      reinterpret_cast<const uint8_t*>(content.data()), content.size());
  if (!writer.value()->AddFile(FileRequest(path, content.size()), &source)
           .ok()) {
    return {};
  }
  if (!writer.value()->Finish().ok()) return {};
  return output.data();
}

class CollectingSink : public zorcrate::ExtractSink {
 public:
  zorcrate::Result<zorcrate::Writer*> BeginEntry(size_t, const zorcrate::Entry& entry) override {
    if (!entry.has_content()) return nullptr;
    writers_.push_back(std::make_unique<zorcrate::MemoryWriter>());
    paths_.push_back(entry.path);
    return writers_.back().get();
  }

  zorcrate::Status EndEntry(size_t, const zorcrate::Entry&, const zorcrate::Status&) override {
    return zorcrate::Status::Ok();
  }

  std::string ContentOf(const std::string& path) const {
    for (size_t i = 0; i < paths_.size(); ++i) {
      if (paths_[i] == path) {
        const auto& bytes = writers_[i]->data();
        return std::string(bytes.begin(), bytes.end());
      }
    }
    return std::string();
  }

 private:
  std::vector<std::unique_ptr<zorcrate::MemoryWriter>> writers_;
  std::vector<std::string> paths_;
};

}  // namespace

ZORCRATE_TEST(TarWriter_записанное_читается_обратно) {
  const std::string content = "содержимое файла\n";
  const std::vector<uint8_t> archive = MakeArchive("записка.txt", content);
  ZORCRATE_EXPECT_TRUE(!archive.empty());

  zorcrate::MemoryReader source(archive);
  auto opened = zorcrate::tar::Open(&source, zorcrate::OpenOptions());
  ZORCRATE_EXPECT_TRUE(opened.ok());
  if (!opened.ok()) return;

  ZORCRATE_EXPECT_EQ(opened.value()->EntryCount(), static_cast<size_t>(1));
  const zorcrate::Entry& entry = opened.value()->EntryAt(0);
  ZORCRATE_EXPECT_EQ(entry.path, std::string("записка.txt"));
  ZORCRATE_EXPECT_EQ(entry.size, static_cast<uint64_t>(content.size()));
  ZORCRATE_EXPECT_TRUE(entry.modified.has_value());
  if (entry.modified.has_value()) {
    ZORCRATE_EXPECT_EQ(entry.modified->unix_seconds,
                  static_cast<int64_t>(1700000000));
  }

  CollectingSink sink;
  ZORCRATE_EXPECT_OK(opened.value()->Extract({}, &sink));
  ZORCRATE_EXPECT_EQ(sink.ContentOf("записка.txt"), content);
}

ZORCRATE_TEST(TarWriter_размер_архива_кратен_записи) {
  // Архив дополняется нулями до 20 блоков: так пишет GNU tar, и часть
  // старых средств ждёт именно этого.
  const std::vector<uint8_t> archive = MakeArchive("a.txt", "x");
  ZORCRATE_EXPECT_EQ(archive.size() % (512 * 20), static_cast<size_t>(0));
}

ZORCRATE_TEST(TarWriter_длинное_имя_делится_на_части) {
  // Имя до 255 знаков умещается в ustar: оно делится по слэшу на
  // prefix и name. Записи PAX для этого не нужны.
  std::string path;
  for (int i = 0; i < 12; ++i) path += "каталог-с-длинным-именем/";
  path += "файл.txt";
  ZORCRATE_EXPECT_TRUE(path.size() > 100);

  const std::vector<uint8_t> archive = MakeArchive(path, "данные");
  zorcrate::MemoryReader source(archive);
  auto opened = zorcrate::tar::Open(&source, zorcrate::OpenOptions());
  ZORCRATE_EXPECT_TRUE(opened.ok());
  if (!opened.ok()) return;
  ZORCRATE_EXPECT_EQ(opened.value()->EntryCount(), static_cast<size_t>(1));
  ZORCRATE_EXPECT_EQ(opened.value()->EntryAt(0).path, path);
}

ZORCRATE_TEST(TarWriter_очень_длинное_имя_уходит_в_pax) {
  std::string path;
  for (int i = 0; i < 40; ++i) path += "каталог/";
  path += "файл.txt";
  ZORCRATE_EXPECT_TRUE(path.size() > 255);

  const std::vector<uint8_t> archive = MakeArchive(path, "данные");
  zorcrate::MemoryReader source(archive);
  auto opened = zorcrate::tar::Open(&source, zorcrate::OpenOptions());
  ZORCRATE_EXPECT_TRUE(opened.ok());
  if (!opened.ok()) return;
  ZORCRATE_EXPECT_EQ(opened.value()->EntryCount(), static_cast<size_t>(1));
  ZORCRATE_EXPECT_EQ(opened.value()->EntryAt(0).path, path);

  CollectingSink sink;
  ZORCRATE_EXPECT_OK(opened.value()->Extract({}, &sink));
  ZORCRATE_EXPECT_EQ(sink.ContentOf(path), std::string("данные"));
}

ZORCRATE_TEST(TarWriter_каталоги_и_ссылки) {
  zorcrate::MemoryWriter output;
  auto writer = zorcrate::tar::Create(&output, zorcrate::tar::WriteOptions());
  ZORCRATE_EXPECT_TRUE(writer.ok());
  if (!writer.ok()) return;

  zorcrate::EntryRequest directory;
  directory.path = "дерево";
  directory.kind = zorcrate::EntryKind::kDirectory;
  ZORCRATE_EXPECT_OK(writer.value()->AddDirectory(directory));

  zorcrate::EntryRequest link;
  link.path = "дерево/ссылка";
  link.kind = zorcrate::EntryKind::kSymlink;
  ZORCRATE_EXPECT_OK(writer.value()->AddSymlink(link, "../цель.txt"));

  ZORCRATE_EXPECT_OK(writer.value()->Finish());

  zorcrate::MemoryReader source(output.data());
  auto opened = zorcrate::tar::Open(&source, zorcrate::OpenOptions());
  ZORCRATE_EXPECT_TRUE(opened.ok());
  if (!opened.ok()) return;
  ZORCRATE_EXPECT_EQ(opened.value()->EntryCount(), static_cast<size_t>(2));

  ZORCRATE_EXPECT_TRUE(opened.value()->EntryAt(0).kind ==
                  zorcrate::EntryKind::kDirectory);
  // В архив имя каталога пишется с завершающим слэшем, а читатель его
  // снимает: наружу пути выдаются в одном виде, без него.
  ZORCRATE_EXPECT_EQ(opened.value()->EntryAt(0).path, std::string("дерево"));
  ZORCRATE_EXPECT_TRUE(opened.value()->EntryAt(1).kind == zorcrate::EntryKind::kSymlink);
  ZORCRATE_EXPECT_EQ(opened.value()->EntryAt(1).link_target,
                std::string("../цель.txt"));
}

ZORCRATE_TEST(TarWriter_без_размера_отказывается) {
  // Размер стоит в заголовке перед данными, и узнать его по ходу записи
  // нельзя: поток последовательный. Молча записать ноль значило бы
  // сделать архив, в котором файла нет.
  zorcrate::MemoryWriter output;
  auto writer = zorcrate::tar::Create(&output, zorcrate::tar::WriteOptions());
  ZORCRATE_EXPECT_TRUE(writer.ok());
  if (!writer.ok()) return;

  zorcrate::EntryRequest request;
  request.path = "файл.txt";
  const std::string content = "данные";
  zorcrate::MemoryReader source(
      reinterpret_cast<const uint8_t*>(content.data()), content.size());

  const zorcrate::Status status = writer.value()->AddFile(request, &source);
  ZORCRATE_EXPECT_FALSE(status.ok());
  ZORCRATE_EXPECT_TRUE(status.code() == zorcrate::Error::kInvalidArgument);
}

ZORCRATE_TEST(TarWriter_короткое_содержимое_замечено) {
  // Файл изменился между тем, как узнали его размер, и чтением. Архив с
  // заголовком, не отвечающим данным, не читается вовсе, поэтому лучше
  // прекратить запись.
  zorcrate::MemoryWriter output;
  auto writer = zorcrate::tar::Create(&output, zorcrate::tar::WriteOptions());
  ZORCRATE_EXPECT_TRUE(writer.ok());
  if (!writer.ok()) return;

  const std::string content = "коротко";
  zorcrate::MemoryReader source(
      reinterpret_cast<const uint8_t*>(content.data()), content.size());

  const zorcrate::Status status =
      writer.value()->AddFile(FileRequest("файл.txt", 1000), &source);
  ZORCRATE_EXPECT_FALSE(status.ok());
  ZORCRATE_EXPECT_TRUE(status.code() == zorcrate::Error::kUnexpectedEnd);
}

ZORCRATE_TEST(TarWriter_время_вне_восьмеричного_поля) {
  // Время после 2242 года в восьмеричное поле не влезает и уходит в
  // запись PAX. Проверяем, что оно вернулось целым.
  zorcrate::MemoryWriter output;
  auto writer = zorcrate::tar::Create(&output, zorcrate::tar::WriteOptions());
  ZORCRATE_EXPECT_TRUE(writer.ok());
  if (!writer.ok()) return;

  zorcrate::EntryRequest request = FileRequest("будущее.txt", 4);
  zorcrate::Timestamp moment;
  moment.unix_seconds = 60000000000;   // 3871 год
  request.modified = moment;

  const std::string content = "абвг";
  zorcrate::MemoryReader source(
      reinterpret_cast<const uint8_t*>(content.data()), content.size());
  ZORCRATE_EXPECT_OK(writer.value()->AddFile(request, &source));
  ZORCRATE_EXPECT_OK(writer.value()->Finish());

  zorcrate::MemoryReader archive(output.data());
  auto opened = zorcrate::tar::Open(&archive, zorcrate::OpenOptions());
  ZORCRATE_EXPECT_TRUE(opened.ok());
  if (!opened.ok()) return;
  const zorcrate::Entry& entry = opened.value()->EntryAt(0);
  ZORCRATE_EXPECT_TRUE(entry.modified.has_value());
  if (entry.modified.has_value()) {
    ZORCRATE_EXPECT_EQ(entry.modified->unix_seconds,
                  static_cast<int64_t>(60000000000));
  }
}
