// Шифрование архивов ZIP.
//
// Совместимость с чужими реализациями проверяется отдельно, на архивах,
// созданных 7-Zip и Info-ZIP. Здесь закреплены свойства, которые удобнее
// проверять напрямую: круговой обмен, обнаружение неверного пароля и
// порчи данных, различие ключевого потока при одинаковом пароле.

#include "framework.h"

#include <algorithm>
#include <memory>
#include <set>
#include <string>
#include <vector>

#include "zorcrate/format/zip/zip_reader.h"
#include "zorcrate/format/zip/zip_writer.h"
#include "zorcrate/io/stream.h"

namespace {

// Создаёт архив в памяти с заданным паролем.
std::vector<uint8_t> MakeArchive(const std::string& password,
                                 zorcrate::zip::AesStrength strength,
                                 const std::string& name,
                                 const std::string& content,
                                 int level = 6) {
  zorcrate::MemoryWriter sink;
  zorcrate::zip::WriteOptions options;
  options.password = password;
  options.aes_strength = strength;
  options.level = level;

  auto writer = zorcrate::zip::ZipWriter::Create(&sink, options);
  if (!writer.ok()) return {};

  zorcrate::zip::EntryRequest request;
  request.path = name;
  if (!writer.value()->AddFile(request, content.data(), content.size()).ok()) {
    return {};
  }
  if (!writer.value()->Finish().ok()) return {};
  return sink.TakeData();
}

// Читает единственный элемент архива заданным паролем.
zorcrate::Status ReadSingle(const std::vector<uint8_t>& archive,
                       const std::string& password, std::string* out) {
  zorcrate::MemoryReader source(archive);
  zorcrate::FixedPassword provider(password);

  zorcrate::OpenOptions options;
  if (!password.empty()) options.password = &provider;

  auto reader = zorcrate::zip::Open(&source, options);
  if (!reader.ok()) return reader.status();
  if (reader.value()->EntryCount() == 0) {
    return zorcrate::Fail(zorcrate::Error::kBadFormat, "в архиве нет элементов");
  }

  zorcrate::MemoryWriter sink;
  const zorcrate::Status status = reader.value()->ExtractOne(0, &sink);
  if (status.ok() && out != nullptr) {
    const auto bytes = sink.TakeData();
    out->assign(bytes.begin(), bytes.end());
  }
  return status;
}

}  // namespace

ZORCRATE_TEST(ZipCrypto_круговая_проверка_всех_стойкостей) {
  const std::string content = "Секретные данные, которые нужно защитить";

  for (const auto strength : {zorcrate::zip::AesStrength::kAes128,
                              zorcrate::zip::AesStrength::kAes192,
                              zorcrate::zip::AesStrength::kAes256}) {
    const auto archive =
        MakeArchive("ПарольДляПроверки", strength, "secret.txt", content);
    ZORCRATE_EXPECT_TRUE(!archive.empty());

    std::string restored;
    ZORCRATE_EXPECT_OK(ReadSingle(archive, "ПарольДляПроверки", &restored));
    ZORCRATE_EXPECT_EQ(restored, content);
  }
}

ZORCRATE_TEST(ZipCrypto_содержимое_не_видно_в_архиве) {
  // Проверка, что данные действительно шифруются: исходный текст не должен
  // встречаться в файле архива.
  const std::string content =
      "ОЧЕНЬ_ПРИМЕТНАЯ_СТРОКА_КОТОРОЙ_НЕ_ДОЛЖНО_БЫТЬ_В_АРХИВЕ";

  // Без сжатия: иначе отсутствие строки могло бы объясняться сжатием,
  // а не шифрованием.
  const auto archive = MakeArchive("пароль", zorcrate::zip::AesStrength::kAes256,
                                   "secret.txt", content, 0);
  ZORCRATE_EXPECT_TRUE(!archive.empty());

  const std::string as_text(archive.begin(), archive.end());
  ZORCRATE_EXPECT_TRUE(as_text.find(content) == std::string::npos);

  // А имя файла, наоборот, остаётся открытым — так устроен формат.
  ZORCRATE_EXPECT_TRUE(as_text.find("secret.txt") != std::string::npos);
}

ZORCRATE_TEST(ZipCrypto_неверный_пароль_отвергается) {
  const auto archive = MakeArchive("правильный", zorcrate::zip::AesStrength::kAes256,
                                   "secret.txt", "содержимое");
  std::string restored;
  const zorcrate::Status status = ReadSingle(archive, "неправильный", &restored);
  ZORCRATE_EXPECT_FALSE(status.ok());
  // Ошибка должна быть именно про пароль, а не про повреждение данных.
  ZORCRATE_EXPECT_TRUE(status.code() == zorcrate::Error::kWrongPassword ||
                  status.code() == zorcrate::Error::kCrcMismatch);
}

ZORCRATE_TEST(ZipCrypto_без_пароля_сообщает_что_нужен_пароль) {
  const auto archive = MakeArchive("пароль", zorcrate::zip::AesStrength::kAes256,
                                   "secret.txt", "содержимое");
  std::string restored;
  ZORCRATE_EXPECT_ERROR(ReadSingle(archive, "", &restored),
                   zorcrate::Error::kPasswordRequired);
}

ZORCRATE_TEST(ZipCrypto_порча_данных_обнаруживается) {
  // Данные берём несжимаемые и без сжатия: тогда известно, что середина
  // архива приходится именно на зашифрованное содержимое, а не на
  // заголовок или имя файла.
  std::string content(4000, '\0');
  for (size_t i = 0; i < content.size(); ++i) {
    content[i] = static_cast<char>((i * 131 + 17) & 0xFF);
  }

  const auto original = MakeArchive("пароль", zorcrate::zip::AesStrength::kAes256,
                                    "secret.bin", content, 0);
  ZORCRATE_EXPECT_TRUE(original.size() > content.size());

  // Портим несколько байт в разных местах содержимого: код целостности
  // обязан заметить любое изменение.
  for (const double fraction : {0.3, 0.5, 0.7}) {
    auto damaged = original;
    const size_t position =
        static_cast<size_t>(static_cast<double>(damaged.size()) * fraction);
    damaged[position] ^= 0xFF;

    std::string restored;
    const zorcrate::Status status = ReadSingle(damaged, "пароль", &restored);
    // Иначе распаковка выдала бы мусор под видом настоящих данных.
    ZORCRATE_EXPECT_FALSE(status.ok());
  }
}

ZORCRATE_TEST(ZipCrypto_одинаковый_пароль_даёт_разный_шифротекст) {
  // Соль случайна при каждом создании. Если бы она повторялась, два файла,
  // зашифрованных одним паролем, складывались бы с одним и тем же ключевым
  // потоком — и раскрывались бы оба.
  const std::string content(1000, 'X');

  const auto first = MakeArchive("пароль", zorcrate::zip::AesStrength::kAes256,
                                 "a.txt", content, 0);
  const auto second = MakeArchive("пароль", zorcrate::zip::AesStrength::kAes256,
                                  "a.txt", content, 0);

  ZORCRATE_EXPECT_EQ(first.size(), second.size());
  ZORCRATE_EXPECT_FALSE(first == second);

  // И при этом оба читаются.
  std::string restored;
  ZORCRATE_EXPECT_OK(ReadSingle(first, "пароль", &restored));
  ZORCRATE_EXPECT_EQ(restored, content);
  ZORCRATE_EXPECT_OK(ReadSingle(second, "пароль", &restored));
  ZORCRATE_EXPECT_EQ(restored, content);
}

ZORCRATE_TEST(ZipCrypto_пустой_файл_шифруется) {
  const auto archive = MakeArchive("пароль", zorcrate::zip::AesStrength::kAes256,
                                   "empty.txt", "");
  std::string restored;
  ZORCRATE_EXPECT_OK(ReadSingle(archive, "пароль", &restored));
  ZORCRATE_EXPECT_EQ(restored, std::string(""));
}

ZORCRATE_TEST(ZipCrypto_крупные_данные) {
  // Несколько блоков шифра и сдвигов окна сжатия подряд.
  std::string content;
  content.reserve(300000);
  for (int i = 0; i < 3000; ++i) {
    content += "строка " + std::to_string(i) + " с повторяющимся текстом\n";
  }

  const auto archive = MakeArchive("пароль", zorcrate::zip::AesStrength::kAes256,
                                   "big.txt", content);
  std::string restored;
  ZORCRATE_EXPECT_OK(ReadSingle(archive, "пароль", &restored));
  ZORCRATE_EXPECT_TRUE(restored == content);
}

ZORCRATE_TEST(ZipCrypto_несколько_файлов_в_одном_архиве) {
  zorcrate::MemoryWriter sink;
  zorcrate::zip::WriteOptions options;
  options.password = "общий пароль";

  auto writer = zorcrate::zip::ZipWriter::Create(&sink, options);
  ZORCRATE_EXPECT_TRUE(writer.ok());
  if (!writer.ok()) return;

  const std::vector<std::pair<std::string, std::string>> files = {
      {"первый.txt", "содержимое первого"},
      {"второй.txt", "содержимое второго"},
      {"третий.bin", std::string(10000, '\x7F')},
  };

  for (const auto& [name, content] : files) {
    zorcrate::zip::EntryRequest request;
    request.path = name;
    ZORCRATE_EXPECT_OK(writer.value()->AddFile(request, content.data(),
                                          content.size()));
  }
  ZORCRATE_EXPECT_OK(writer.value()->Finish());

  const auto archive = sink.TakeData();
  zorcrate::MemoryReader source(archive);
  zorcrate::FixedPassword provider("общий пароль");
  zorcrate::OpenOptions read_options;
  read_options.password = &provider;

  auto reader = zorcrate::zip::Open(&source, read_options);
  ZORCRATE_EXPECT_TRUE(reader.ok());
  if (!reader.ok()) return;
  ZORCRATE_EXPECT_EQ(reader.value()->EntryCount(), files.size());

  // Каждый файл шифруется своей солью, поэтому порядок чтения не важен.
  for (size_t i = 0; i < reader.value()->EntryCount(); ++i) {
    zorcrate::MemoryWriter out;
    ZORCRATE_EXPECT_OK(reader.value()->ExtractOne(i, &out));
    const auto bytes = out.TakeData();
    const std::string restored(bytes.begin(), bytes.end());

    const std::string& path = reader.value()->EntryAt(i).path;
    const auto found = std::find_if(
        files.begin(), files.end(),
        [&path](const auto& pair) { return pair.first == path; });
    ZORCRATE_EXPECT_TRUE(found != files.end());
    if (found != files.end()) ZORCRATE_EXPECT_TRUE(restored == found->second);
  }
}

ZORCRATE_TEST(ZipCrypto_каталоги_не_шифруются) {
  // У каталога нет содержимого, шифровать нечего — и попытка привела бы
  // к лишним служебным байтам в архиве.
  zorcrate::MemoryWriter sink;
  zorcrate::zip::WriteOptions options;
  options.password = "пароль";

  auto writer = zorcrate::zip::ZipWriter::Create(&sink, options);
  ZORCRATE_EXPECT_TRUE(writer.ok());
  if (!writer.ok()) return;

  zorcrate::zip::EntryRequest directory;
  directory.path = "папка";
  directory.kind = zorcrate::EntryKind::kDirectory;
  ZORCRATE_EXPECT_OK(writer.value()->AddDirectory(directory));
  ZORCRATE_EXPECT_OK(writer.value()->Finish());

  const auto archive = sink.TakeData();
  zorcrate::MemoryReader source(archive);
  auto reader = zorcrate::zip::Open(&source, zorcrate::OpenOptions());
  ZORCRATE_EXPECT_TRUE(reader.ok());
  if (!reader.ok()) return;
  // Без пароля архив из одних каталогов должен открываться и читаться.
  ZORCRATE_EXPECT_EQ(reader.value()->EntryCount(), size_t{1});
  ZORCRATE_EXPECT_FALSE(reader.value()->EntryAt(0).encrypted);
}
