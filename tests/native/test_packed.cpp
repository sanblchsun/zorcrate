// test_packed.cpp — чтение gz и bz2, в том числе tar внутри них.
//
// Эталонные потоки сжаты чужими реализациями — модулями gzip, bz2 и
// tarfile из Python — и записаны здесь шестнадцатеричными строками.
// Так проверяется именно то, что нужно: мы читаем то, что производит
// остальной мир, а не только то, что пишем сами. Своих потоков здесь нет
// намеренно: совпадение с самим собой ничего не доказывает.

#include <cstddef>
#include <string>
#include <vector>

#include "framework.h"
#include "zorcrate/format/packed/packed_reader.h"
#include "zorcrate/io/stream.h"

namespace {

std::vector<uint8_t> FromHex(const std::string& text) {
  std::vector<uint8_t> bytes;
  for (size_t i = 0; i + 1 < text.size(); i += 2) {
    bytes.push_back(
        static_cast<uint8_t>(std::stoul(text.substr(i, 2), nullptr, 16)));
  }
  return bytes;
}

// gzip с именем «zapiska.txt» и временем 1700000000; внутри строка
// «Zorcrate proverka gzip\n» трижды, 69 байт.
const char kGzipNamed[] =
    "1f8b080800f1536502ff7a617069736b612e747874008bca2f4a2e4a2c49552828ca2f4b"
    "2dca4e5448afca2ce08a224918005a76b66745000000";

// Два склеенных потока gzip: «chast odin\n» и «chast dva\n», 21 байт.
const char kGzipTwoMembers[] =
    "1f8b08000000000002ff4bce482c2e51c84fc9cce302009b2846e50b0000001f8b0800"
    "0000000002ff4bce482c2e5148294be40200b73959d60a000000";

// bzip2: «Zorcrate proverka bzip2\n» пятьдесят раз, 1200 байт.
const char kBzip2Plain[] =
    "425a6839314159265359debb98ac00007cdb8000104000100000103a28d5102000602954"
    "991a334ca14c00134f48b845ca2ed1708ba45845ca2d91788b28b48b745da2d916517c45"
    "945a45845845e22dd16917f177245385090debb98ac0";

// tar из двух файлов, сжатый gzip. Внутри src/a.txt («aaa\n») и
// src/b.txt («bbb bbb\n»); сам tar — 10240 байт.
const char kTarGz[] =
    "1f8b080000f1536502ffedd4310e83300c8561cf9c8213405239e43c4e6f405289e363"
    "6584b9a92afe4fb29ee4c5d373dddfab2ded68f23dc16daa3ddd359d4ad4f4d29c83f6"
    "7d4e29ca1c64804f6db6fb497926339b048f55bdffe5d7fd8fe1d67fcdf47f8452caec"
    "c30f000000000000000000000000f8532708fbd5b600280000";

// Тот же tar, сжатый bzip2.
const char kTarBz2[] =
    "425a6839314159265359b46b1c3b00009a7b80cb1001004001f780008078001e400828"
    "20009284aa794f5340680341e502a909a269a68f486d203f7a684d94812c22210e9b70"
    "b333944e4c508491bde9124f859539c862c930ba83451bdb04d8b6aaecd5a0922f2e15"
    "4b452b09d11fa36190d5b8247a770e40c3906aea883f8bb9229c28485a358e1d80";

// gzip без имени в заголовке: 1024 байта, которые не похожи на tar.
const char kGzipBinary[] =
    "1f8b08000000000002ffe33608ad9a7fe4a5b0456cd3f2331fa51d52bbd65ff9a9ec91"
    "3b69fb1d36ed80d259fb9ff01947d42e3afe46cc3aa175d5f92f72ce19bd9bae33aa79"
    "174cdd759f532fb862eea1e78266d10d4b4fbd97b44bee587be9bba25bf684adb75834"
    "fd8a67ec7dc4631856bde0e82b11cbb8e615673fc938a6756fb8fa4bc5336ff28ebbec"
    "3a8165b30f3ce53789ac5b7ce2adb84d62dbea0b5fe55d32fb36df6052f7299cb6fb01"
    "977e48e5bcc32f84cc631a979dfe20659fd2b9eef20f25f79c89db6eb36af997ccdcf7"
    "98d728bc66e1b1d7a256f12d2bcf7d96754aefd9788d41d52b7fcace7b1cba41e5730e"
    "3e13308daa5f72f29d846d52fb9a8bdf145cb3fab7dc64d6f02d9abee721f7a8d747bd"
    "3ed2bd0e004d6ca76b00040000";

class CollectingSink : public zorcrate::ExtractSink {
 public:
  zorcrate::Result<zorcrate::Writer*> BeginEntry(size_t,
                                       const zorcrate::Entry& entry) override {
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

  std::string FirstContent() const {
    if (writers_.empty()) return std::string();
    const auto& bytes = writers_.front()->data();
    return std::string(bytes.begin(), bytes.end());
  }

  size_t count() const { return paths_.size(); }

 private:
  std::vector<std::unique_ptr<zorcrate::MemoryWriter>> writers_;
  std::vector<std::string> paths_;
};

zorcrate::packed::PackedOpenOptions Options(const std::string& archive_name) {
  zorcrate::packed::PackedOpenOptions options;
  options.archive_name = archive_name;
  return options;
}

}  // namespace

ZORCRATE_TEST(Packed_опознаёт_gzip_и_bzip2) {
  const std::vector<uint8_t> gzip = FromHex(kGzipNamed);
  const std::vector<uint8_t> bzip2 = FromHex(kBzip2Plain);

  ZORCRATE_EXPECT_TRUE(zorcrate::packed::LooksLikeGzip(gzip.data(), gzip.size()));
  ZORCRATE_EXPECT_FALSE(zorcrate::packed::LooksLikeBzip2(gzip.data(), gzip.size()));
  ZORCRATE_EXPECT_TRUE(zorcrate::packed::LooksLikeBzip2(bzip2.data(), bzip2.size()));

  zorcrate::packed::Method method = zorcrate::packed::Method::kBzip2;
  ZORCRATE_EXPECT_TRUE(
      zorcrate::packed::LooksLikePacked(gzip.data(), gzip.size(), &method));
  ZORCRATE_EXPECT_TRUE(method == zorcrate::packed::Method::kGzip);

  // Признак обязан быть полным: «1f 8b» со чужим методом сжатия — не gzip.
  const uint8_t wrong[] = {0x1F, 0x8B, 0x07};
  ZORCRATE_EXPECT_FALSE(zorcrate::packed::LooksLikeGzip(wrong, sizeof(wrong)));
  const uint8_t text[] = {'B', 'Z', 'h', '0'};
  ZORCRATE_EXPECT_FALSE(zorcrate::packed::LooksLikeBzip2(text, sizeof(text)));
}

ZORCRATE_TEST(Packed_имя_элемента_по_имени_архива) {
  using zorcrate::packed::EntryNameFromArchiveName;
  using zorcrate::packed::Method;

  ZORCRATE_EXPECT_EQ(EntryNameFromArchiveName("исходники.tar.gz", Method::kGzip),
                std::string("исходники.tar"));
  ZORCRATE_EXPECT_EQ(EntryNameFromArchiveName("ARCHIVE.TGZ", Method::kGzip),
                std::string("ARCHIVE.tar"));
  ZORCRATE_EXPECT_EQ(EntryNameFromArchiveName("записка.txt.gz", Method::kGzip),
                std::string("записка.txt"));
  ZORCRATE_EXPECT_EQ(EntryNameFromArchiveName("/путь/к/файлу.gz", Method::kGzip),
                std::string("файлу"));
  ZORCRATE_EXPECT_EQ(EntryNameFromArchiveName("исходники.tbz2", Method::kBzip2),
                std::string("исходники.tar"));
  ZORCRATE_EXPECT_EQ(EntryNameFromArchiveName("записка.txt.bz2", Method::kBzip2),
                std::string("записка.txt"));
  ZORCRATE_EXPECT_EQ(EntryNameFromArchiveName("", Method::kGzip),
                std::string("данные"));

  // Знакомого расширения нет. Отдать элементу имя архива нельзя:
  // распаковка рядом с архивом записала бы поверх него самого.
  ZORCRATE_EXPECT_EQ(EntryNameFromArchiveName("резерв", Method::kGzip),
                std::string("резерв.out"));
}

ZORCRATE_TEST(Packed_gzip_имя_и_время_из_заголовка) {
  const std::vector<uint8_t> data = FromHex(kGzipNamed);
  zorcrate::MemoryReader source(data);
  auto archive = zorcrate::packed::Open(&source, zorcrate::packed::Method::kGzip,
                                   Options("не-важно.gz"));
  ZORCRATE_EXPECT_TRUE(archive.ok());
  if (!archive.ok()) return;

  ZORCRATE_EXPECT_EQ(archive.value()->EntryCount(), static_cast<size_t>(1));
  const zorcrate::Entry& entry = archive.value()->EntryAt(0);
  // Имя в заголовке важнее имени файла: так предписано форматом.
  ZORCRATE_EXPECT_EQ(entry.path, std::string("zapiska.txt"));
  ZORCRATE_EXPECT_EQ(entry.method, std::string("Deflate"));
  ZORCRATE_EXPECT_TRUE(entry.modified.has_value());
  if (entry.modified.has_value()) {
    ZORCRATE_EXPECT_EQ(entry.modified->unix_seconds, static_cast<int64_t>(1700000000));
  }
  // Размер до распаковки известен из конца файла.
  ZORCRATE_EXPECT_EQ(entry.size, static_cast<uint64_t>(69));

  CollectingSink sink;
  ZORCRATE_EXPECT_OK(archive.value()->Extract({}, &sink));
  std::string expected;
  for (int i = 0; i < 3; ++i) expected += "Zorcrate proverka gzip\n";
  ZORCRATE_EXPECT_EQ(sink.ContentOf("zapiska.txt"), expected);
}

ZORCRATE_TEST(Packed_gzip_склеенные_потоки) {
  // Так пишет pbzip2 и pigz, и так получается от склейки двух файлов.
  // Прочитать только первый член — значит молча потерять данные.
  const std::vector<uint8_t> data = FromHex(kGzipTwoMembers);
  zorcrate::MemoryReader source(data);
  auto archive = zorcrate::packed::Open(&source, zorcrate::packed::Method::kGzip,
                                   Options("склейка.gz"));
  ZORCRATE_EXPECT_TRUE(archive.ok());
  if (!archive.ok()) return;

  CollectingSink sink;
  ZORCRATE_EXPECT_OK(archive.value()->Extract({}, &sink));
  ZORCRATE_EXPECT_EQ(sink.FirstContent(), std::string("chast odin\nchast dva\n"));
  // Размер уточнён по факту распаковки: в конце файла записан только
  // последний член.
  ZORCRATE_EXPECT_EQ(archive.value()->EntryAt(0).size, static_cast<uint64_t>(21));
}

ZORCRATE_TEST(Packed_gzip_порча_замечена) {
  std::vector<uint8_t> data = FromHex(kGzipNamed);
  // Портим один байт сжатых данных: контрольная сумма в конце перестанет
  // совпадать.
  data[30] ^= 0x40;

  zorcrate::MemoryReader source(data);
  auto archive = zorcrate::packed::Open(&source, zorcrate::packed::Method::kGzip,
                                   Options("битый.gz"));
  if (!archive.ok()) return;   // отказ при открытии тоже допустим

  CollectingSink sink;
  const zorcrate::Status status = archive.value()->Extract({}, &sink);
  ZORCRATE_EXPECT_FALSE(status.ok());
}

ZORCRATE_TEST(Packed_bzip2_распаковывается) {
  const std::vector<uint8_t> data = FromHex(kBzip2Plain);
  zorcrate::MemoryReader source(data);
  auto archive = zorcrate::packed::Open(&source, zorcrate::packed::Method::kBzip2,
                                   Options("записка.txt.bz2"));
  ZORCRATE_EXPECT_TRUE(archive.ok());
  if (!archive.ok()) return;

  // Имени внутри bzip2 нет вовсе — оно берётся из имени файла.
  ZORCRATE_EXPECT_EQ(archive.value()->EntryAt(0).path, std::string("записка.txt"));
  ZORCRATE_EXPECT_EQ(archive.value()->EntryAt(0).method, std::string("BZip2"));

  CollectingSink sink;
  ZORCRATE_EXPECT_OK(archive.value()->Extract({}, &sink));
  std::string expected;
  for (int i = 0; i < 50; ++i) expected += "Zorcrate proverka bzip2\n";
  ZORCRATE_EXPECT_EQ(sink.ContentOf("записка.txt"), expected);
  ZORCRATE_EXPECT_EQ(archive.value()->EntryAt(0).size,
                static_cast<uint64_t>(expected.size()));
}

ZORCRATE_TEST(Packed_tar_gz_показывается_содержимым) {
  const std::vector<uint8_t> data = FromHex(kTarGz);
  zorcrate::MemoryReader source(data);
  auto archive = zorcrate::packed::Open(&source, zorcrate::packed::Method::kGzip,
                                   Options("исходники.tar.gz"));
  ZORCRATE_EXPECT_TRUE(archive.ok());
  if (!archive.ok()) return;

  // Один элемент «исходники.tar», который надо открывать вторым
  // действием, — это работа, переложенная на человека.
  ZORCRATE_EXPECT_EQ(archive.value()->EntryCount(), static_cast<size_t>(2));
  ZORCRATE_EXPECT_EQ(archive.value()->info().format_name, std::string("tar.gz"));

  CollectingSink sink;
  ZORCRATE_EXPECT_OK(archive.value()->Extract({}, &sink));
  ZORCRATE_EXPECT_EQ(sink.ContentOf("src/a.txt"), std::string("aaa\n"));
  ZORCRATE_EXPECT_EQ(sink.ContentOf("src/b.txt"), std::string("bbb bbb\n"));
}

ZORCRATE_TEST(Packed_tar_bz2_показывается_содержимым) {
  const std::vector<uint8_t> data = FromHex(kTarBz2);
  zorcrate::MemoryReader source(data);
  auto archive = zorcrate::packed::Open(&source, zorcrate::packed::Method::kBzip2,
                                   Options("исходники.tar.bz2"));
  ZORCRATE_EXPECT_TRUE(archive.ok());
  if (!archive.ok()) return;

  ZORCRATE_EXPECT_EQ(archive.value()->EntryCount(), static_cast<size_t>(2));
  ZORCRATE_EXPECT_EQ(archive.value()->info().format_name, std::string("tar.bz2"));

  CollectingSink sink;
  ZORCRATE_EXPECT_OK(archive.value()->Extract({}, &sink));
  ZORCRATE_EXPECT_EQ(sink.ContentOf("src/b.txt"), std::string("bbb bbb\n"));
}

ZORCRATE_TEST(Packed_раскрытие_можно_отключить) {
  const std::vector<uint8_t> data = FromHex(kTarGz);
  zorcrate::MemoryReader source(data);
  zorcrate::packed::PackedOpenOptions options = Options("исходники.tar.gz");
  options.unwrap_tar = false;

  auto archive =
      zorcrate::packed::Open(&source, zorcrate::packed::Method::kGzip, options);
  ZORCRATE_EXPECT_TRUE(archive.ok());
  if (!archive.ok()) return;

  ZORCRATE_EXPECT_EQ(archive.value()->EntryCount(), static_cast<size_t>(1));
  ZORCRATE_EXPECT_EQ(archive.value()->EntryAt(0).path, std::string("исходники.tar"));
  ZORCRATE_EXPECT_EQ(archive.value()->info().format_name, std::string("gz"));
}

ZORCRATE_TEST(Packed_слишком_большой_tar_показан_одним_элементом) {
  // Раскрытие требует памяти, и предел на неё должен приводить не к
  // отказу, а к показу архива таким, каков он и есть.
  const std::vector<uint8_t> data = FromHex(kTarGz);
  zorcrate::MemoryReader source(data);
  zorcrate::packed::PackedOpenOptions options = Options("исходники.tar.gz");
  options.max_unwrap_bytes = 1024;   // внутри 10240 байт

  auto archive =
      zorcrate::packed::Open(&source, zorcrate::packed::Method::kGzip, options);
  ZORCRATE_EXPECT_TRUE(archive.ok());
  if (!archive.ok()) return;

  ZORCRATE_EXPECT_EQ(archive.value()->EntryCount(), static_cast<size_t>(1));
  ZORCRATE_EXPECT_EQ(archive.value()->EntryAt(0).path, std::string("исходники.tar"));
  // Молчать об этом нельзя: человек ждал содержимого, а получил один файл.
  ZORCRATE_EXPECT_FALSE(archive.value()->info().warnings.empty());
}

ZORCRATE_TEST(Packed_не_tar_остаётся_одним_элементом) {
  // Расширение .tar.gz ничего не гарантирует, и наоборот: решает
  // содержимое. Здесь внутри двоичные данные.
  const std::vector<uint8_t> data = FromHex(kGzipBinary);
  zorcrate::MemoryReader source(data);
  auto archive = zorcrate::packed::Open(&source, zorcrate::packed::Method::kGzip,
                                   Options("образ.tar.gz"));
  ZORCRATE_EXPECT_TRUE(archive.ok());
  if (!archive.ok()) return;

  ZORCRATE_EXPECT_EQ(archive.value()->EntryCount(), static_cast<size_t>(1));
  ZORCRATE_EXPECT_EQ(archive.value()->EntryAt(0).path, std::string("образ.tar"));

  CollectingSink sink;
  ZORCRATE_EXPECT_OK(archive.value()->Extract({}, &sink));
  ZORCRATE_EXPECT_EQ(sink.FirstContent().size(), static_cast<size_t>(1024));
}
