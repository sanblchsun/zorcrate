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
#include "zor/format/tar/tar_reader.h"
#include "zor/format/tar/tar_writer.h"
#include "zor/io/stream.h"

namespace {

zor::EntryRequest FileRequest(const std::string& path, uint64_t size) {
  zor::EntryRequest request;
  request.path = path;
  request.size = size;
  zor::Timestamp moment;
  moment.unix_seconds = 1700000000;
  request.modified = moment;
  return request;
}

// Записывает один файл и возвращает готовый архив.
std::vector<uint8_t> MakeArchive(const std::string& path,
                                 const std::string& content) {
  zor::MemoryWriter output;
  auto writer = zor::tar::Create(&output, zor::tar::WriteOptions());
  if (!writer.ok()) return {};

  zor::MemoryReader source(
      reinterpret_cast<const uint8_t*>(content.data()), content.size());
  if (!writer.value()->AddFile(FileRequest(path, content.size()), &source)
           .ok()) {
    return {};
  }
  if (!writer.value()->Finish().ok()) return {};
  return output.data();
}

class CollectingSink : public zor::ExtractSink {
 public:
  zor::Result<zor::Writer*> BeginEntry(size_t, const zor::Entry& entry) override {
    if (!entry.has_content()) return nullptr;
    writers_.push_back(std::make_unique<zor::MemoryWriter>());
    paths_.push_back(entry.path);
    return writers_.back().get();
  }

  zor::Status EndEntry(size_t, const zor::Entry&, const zor::Status&) override {
    return zor::Status::Ok();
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
  std::vector<std::unique_ptr<zor::MemoryWriter>> writers_;
  std::vector<std::string> paths_;
};

}  // namespace

ZOR_TEST(TarWriter_записанное_читается_обратно) {
  const std::string content = "содержимое файла\n";
  const std::vector<uint8_t> archive = MakeArchive("записка.txt", content);
  ZOR_EXPECT_TRUE(!archive.empty());

  zor::MemoryReader source(archive);
  auto opened = zor::tar::Open(&source, zor::OpenOptions());
  ZOR_EXPECT_TRUE(opened.ok());
  if (!opened.ok()) return;

  ZOR_EXPECT_EQ(opened.value()->EntryCount(), static_cast<size_t>(1));
  const zor::Entry& entry = opened.value()->EntryAt(0);
  ZOR_EXPECT_EQ(entry.path, std::string("записка.txt"));
  ZOR_EXPECT_EQ(entry.size, static_cast<uint64_t>(content.size()));
  ZOR_EXPECT_TRUE(entry.modified.has_value());
  if (entry.modified.has_value()) {
    ZOR_EXPECT_EQ(entry.modified->unix_seconds,
                  static_cast<int64_t>(1700000000));
  }

  CollectingSink sink;
  ZOR_EXPECT_OK(opened.value()->Extract({}, &sink));
  ZOR_EXPECT_EQ(sink.ContentOf("записка.txt"), content);
}

ZOR_TEST(TarWriter_размер_архива_кратен_записи) {
  // Архив дополняется нулями до 20 блоков: так пишет GNU tar, и часть
  // старых средств ждёт именно этого.
  const std::vector<uint8_t> archive = MakeArchive("a.txt", "x");
  ZOR_EXPECT_EQ(archive.size() % (512 * 20), static_cast<size_t>(0));
}

ZOR_TEST(TarWriter_длинное_имя_делится_на_части) {
  // Имя до 255 знаков умещается в ustar: оно делится по слэшу на
  // prefix и name. Записи PAX для этого не нужны.
  std::string path;
  for (int i = 0; i < 12; ++i) path += "каталог-с-длинным-именем/";
  path += "файл.txt";
  ZOR_EXPECT_TRUE(path.size() > 100);

  const std::vector<uint8_t> archive = MakeArchive(path, "данные");
  zor::MemoryReader source(archive);
  auto opened = zor::tar::Open(&source, zor::OpenOptions());
  ZOR_EXPECT_TRUE(opened.ok());
  if (!opened.ok()) return;
  ZOR_EXPECT_EQ(opened.value()->EntryCount(), static_cast<size_t>(1));
  ZOR_EXPECT_EQ(opened.value()->EntryAt(0).path, path);
}

ZOR_TEST(TarWriter_очень_длинное_имя_уходит_в_pax) {
  std::string path;
  for (int i = 0; i < 40; ++i) path += "каталог/";
  path += "файл.txt";
  ZOR_EXPECT_TRUE(path.size() > 255);

  const std::vector<uint8_t> archive = MakeArchive(path, "данные");
  zor::MemoryReader source(archive);
  auto opened = zor::tar::Open(&source, zor::OpenOptions());
  ZOR_EXPECT_TRUE(opened.ok());
  if (!opened.ok()) return;
  ZOR_EXPECT_EQ(opened.value()->EntryCount(), static_cast<size_t>(1));
  ZOR_EXPECT_EQ(opened.value()->EntryAt(0).path, path);

  CollectingSink sink;
  ZOR_EXPECT_OK(opened.value()->Extract({}, &sink));
  ZOR_EXPECT_EQ(sink.ContentOf(path), std::string("данные"));
}

ZOR_TEST(TarWriter_каталоги_и_ссылки) {
  zor::MemoryWriter output;
  auto writer = zor::tar::Create(&output, zor::tar::WriteOptions());
  ZOR_EXPECT_TRUE(writer.ok());
  if (!writer.ok()) return;

  zor::EntryRequest directory;
  directory.path = "дерево";
  directory.kind = zor::EntryKind::kDirectory;
  ZOR_EXPECT_OK(writer.value()->AddDirectory(directory));

  zor::EntryRequest link;
  link.path = "дерево/ссылка";
  link.kind = zor::EntryKind::kSymlink;
  ZOR_EXPECT_OK(writer.value()->AddSymlink(link, "../цель.txt"));

  ZOR_EXPECT_OK(writer.value()->Finish());

  zor::MemoryReader source(output.data());
  auto opened = zor::tar::Open(&source, zor::OpenOptions());
  ZOR_EXPECT_TRUE(opened.ok());
  if (!opened.ok()) return;
  ZOR_EXPECT_EQ(opened.value()->EntryCount(), static_cast<size_t>(2));

  ZOR_EXPECT_TRUE(opened.value()->EntryAt(0).kind ==
                  zor::EntryKind::kDirectory);
  // В архив имя каталога пишется с завершающим слэшем, а читатель его
  // снимает: наружу пути выдаются в одном виде, без него.
  ZOR_EXPECT_EQ(opened.value()->EntryAt(0).path, std::string("дерево"));
  ZOR_EXPECT_TRUE(opened.value()->EntryAt(1).kind == zor::EntryKind::kSymlink);
  ZOR_EXPECT_EQ(opened.value()->EntryAt(1).link_target,
                std::string("../цель.txt"));
}

ZOR_TEST(TarWriter_без_размера_отказывается) {
  // Размер стоит в заголовке перед данными, и узнать его по ходу записи
  // нельзя: поток последовательный. Молча записать ноль значило бы
  // сделать архив, в котором файла нет.
  zor::MemoryWriter output;
  auto writer = zor::tar::Create(&output, zor::tar::WriteOptions());
  ZOR_EXPECT_TRUE(writer.ok());
  if (!writer.ok()) return;

  zor::EntryRequest request;
  request.path = "файл.txt";
  const std::string content = "данные";
  zor::MemoryReader source(
      reinterpret_cast<const uint8_t*>(content.data()), content.size());

  const zor::Status status = writer.value()->AddFile(request, &source);
  ZOR_EXPECT_FALSE(status.ok());
  ZOR_EXPECT_TRUE(status.code() == zor::Error::kInvalidArgument);
}

ZOR_TEST(TarWriter_короткое_содержимое_замечено) {
  // Файл изменился между тем, как узнали его размер, и чтением. Архив с
  // заголовком, не отвечающим данным, не читается вовсе, поэтому лучше
  // прекратить запись.
  zor::MemoryWriter output;
  auto writer = zor::tar::Create(&output, zor::tar::WriteOptions());
  ZOR_EXPECT_TRUE(writer.ok());
  if (!writer.ok()) return;

  const std::string content = "коротко";
  zor::MemoryReader source(
      reinterpret_cast<const uint8_t*>(content.data()), content.size());

  const zor::Status status =
      writer.value()->AddFile(FileRequest("файл.txt", 1000), &source);
  ZOR_EXPECT_FALSE(status.ok());
  ZOR_EXPECT_TRUE(status.code() == zor::Error::kUnexpectedEnd);
}

ZOR_TEST(TarWriter_время_вне_восьмеричного_поля) {
  // Время после 2242 года в восьмеричное поле не влезает и уходит в
  // запись PAX. Проверяем, что оно вернулось целым.
  zor::MemoryWriter output;
  auto writer = zor::tar::Create(&output, zor::tar::WriteOptions());
  ZOR_EXPECT_TRUE(writer.ok());
  if (!writer.ok()) return;

  zor::EntryRequest request = FileRequest("будущее.txt", 4);
  zor::Timestamp moment;
  moment.unix_seconds = 60000000000;   // 3871 год
  request.modified = moment;

  const std::string content = "абвг";
  zor::MemoryReader source(
      reinterpret_cast<const uint8_t*>(content.data()), content.size());
  ZOR_EXPECT_OK(writer.value()->AddFile(request, &source));
  ZOR_EXPECT_OK(writer.value()->Finish());

  zor::MemoryReader archive(output.data());
  auto opened = zor::tar::Open(&archive, zor::OpenOptions());
  ZOR_EXPECT_TRUE(opened.ok());
  if (!opened.ok()) return;
  const zor::Entry& entry = opened.value()->EntryAt(0);
  ZOR_EXPECT_TRUE(entry.modified.has_value());
  if (entry.modified.has_value()) {
    ZOR_EXPECT_EQ(entry.modified->unix_seconds,
                  static_cast<int64_t>(60000000000));
  }
}
