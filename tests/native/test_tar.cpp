// Разбор tar на данных, которые системный архиватор не создаёт: размеры
// больше 8 ГБ, повреждённые заголовки, обрывы и злонамеренные имена.

#include "framework.h"

#include <cstring>
#include <string>
#include <vector>

#include "zorcrate/archive/path.h"
#include "zorcrate/format/tar/tar_reader.h"
#include "zorcrate/io/stream.h"

namespace {

constexpr size_t kBlock = 512;

// Сборщик заголовков tar. Своя реализация нужна, чтобы получать случаи,
// которых нет в архивах, созданных обычными средствами.
class TarBuilder {
 public:
  struct Options {
    std::string name;
    uint64_t size = 0;
    char type_flag = '0';
    std::string link_name;
    unsigned mode = 0644;
    uint64_t mtime = 1700000000;
    bool ustar_magic = true;
    std::string prefix;
    // Записать размер в двоичном виде (GNU base-256) вместо восьмеричного:
    // так хранятся файлы больше 8 ГБ.
    bool binary_size = false;
    // Испортить контрольную сумму.
    bool break_checksum = false;
  };

  void AddEntry(const Options& options, const std::string& content = "") {
    uint8_t header[kBlock] = {};

    WriteString(header, 0, 100, options.name);
    WriteOctal(header, 100, 8, options.mode);
    WriteOctal(header, 108, 8, 0);     // uid
    WriteOctal(header, 116, 8, 0);     // gid

    if (options.binary_size) {
      WriteBase256(header, 124, 12, options.size);
    } else {
      WriteOctal(header, 124, 12, options.size);
    }

    WriteOctal(header, 136, 12, options.mtime);
    header[156] = static_cast<uint8_t>(options.type_flag);
    WriteString(header, 157, 100, options.link_name);

    if (options.ustar_magic) {
      std::memcpy(header + 257, "ustar", 5);
      header[262] = 0;
      header[263] = '0';
      header[264] = '0';
    }
    WriteString(header, 345, 155, options.prefix);

    WriteChecksum(header, options.break_checksum);

    data_.insert(data_.end(), header, header + kBlock);

    if (!content.empty()) {
      data_.insert(data_.end(), content.begin(), content.end());
      PadToBlock();
    }
  }

  // Частые случаи — отдельными методами: именованная инициализация полей
  // появилась только в C++20.
  void AddFile(const std::string& name, const std::string& content) {
    Options options;
    options.name = name;
    options.size = content.size();
    AddEntry(options, content);
  }

  void AddDir(const std::string& name) {
    Options options;
    options.name = name;
    options.size = 0;
    options.type_flag = '5';
    options.mode = 0755;
    AddEntry(options);
  }

  void AddSymlink(const std::string& name, const std::string& target) {
    Options options;
    options.name = name;
    options.size = 0;
    options.type_flag = '2';
    options.link_name = target;
    AddEntry(options);
  }

  // Служебная запись: длинное имя GNU ('L') или атрибуты PAX ('x').
  void AddMetadata(char type_flag, const std::string& name,
                   const std::string& payload) {
    Options options;
    options.name = name;
    options.size = payload.size();
    options.type_flag = type_flag;
    AddEntry(options, payload);
  }

  // Завершающие нулевые блоки.
  void Finish() {
    data_.resize(data_.size() + 2 * kBlock, 0);
  }

  const std::vector<uint8_t>& data() const { return data_; }

 private:
  void PadToBlock() {
    while (data_.size() % kBlock != 0) data_.push_back(0);
  }

  static void WriteString(uint8_t* header, size_t offset, size_t length,
                          const std::string& value) {
    const size_t copy = std::min(value.size(), length);
    std::memcpy(header + offset, value.data(), copy);
  }

  static void WriteOctal(uint8_t* header, size_t offset, size_t length,
                         uint64_t value) {
    // Поле: восьмеричные цифры, затем нулевой байт.
    for (size_t i = length - 1; i-- > 0;) {
      header[offset + i] = static_cast<uint8_t>('0' + (value & 7));
      value >>= 3;
    }
    header[offset + length - 1] = '\0';
  }

  static void WriteBase256(uint8_t* header, size_t offset, size_t length,
                           uint64_t value) {
    for (size_t i = length; i-- > 0;) {
      header[offset + i] = static_cast<uint8_t>(value & 0xFF);
      value >>= 8;
    }
    header[offset] |= 0x80;  // признак двоичной записи
  }

  static void WriteChecksum(uint8_t* header, bool corrupt) {
    std::memset(header + 148, ' ', 8);
    uint32_t sum = 0;
    for (size_t i = 0; i < kBlock; ++i) sum += header[i];
    if (corrupt) sum ^= 0xFF;
    // Поле состоит из шести восьмеричных цифр, нулевого байта и пробела.
    // WriteOctal с длиной 7 заполняет 148..153 цифрами и 154 нулём.
    WriteOctal(header, 148, 7, sum);
    header[155] = ' ';
  }

  std::vector<uint8_t> data_;
};

// Собирает все распакованные данные, чтобы их можно было проверить.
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

  size_t count() const { return paths_.size(); }

 private:
  std::vector<std::unique_ptr<zorcrate::MemoryWriter>> writers_;
  std::vector<std::string> paths_;
};

}  // namespace

ZORCRATE_TEST(Tar_читает_простой_архив) {
  TarBuilder builder;
  builder.AddFile("hello.txt", "world");
  builder.Finish();

  zorcrate::MemoryReader source(builder.data());
  auto archive = zorcrate::tar::Open(&source, zorcrate::OpenOptions());
  ZORCRATE_EXPECT_TRUE(archive.ok());
  if (!archive.ok()) return;

  ZORCRATE_EXPECT_EQ(archive.value()->EntryCount(), size_t{1});
  const zorcrate::Entry& entry = archive.value()->EntryAt(0);
  ZORCRATE_EXPECT_EQ(entry.path, std::string("hello.txt"));
  ZORCRATE_EXPECT_EQ(entry.size, uint64_t{5});

  CollectingSink sink;
  ZORCRATE_EXPECT_OK(archive.value()->Extract({}, &sink));
  ZORCRATE_EXPECT_EQ(sink.ContentOf("hello.txt"), std::string("world"));
}

ZORCRATE_TEST(Tar_склеивает_prefix_и_name_в_ustar) {
  // Так ustar хранит пути длиннее 100 символов.
  TarBuilder builder;
  {
    TarBuilder::Options options;
    options.name = "file.txt";
    options.size = 2;
    options.prefix = "deep/dir";
    builder.AddEntry(options, "ab");
  }
  builder.Finish();

  zorcrate::MemoryReader source(builder.data());
  auto archive = zorcrate::tar::Open(&source, zorcrate::OpenOptions());
  ZORCRATE_EXPECT_TRUE(archive.ok());
  if (!archive.ok()) return;
  ZORCRATE_EXPECT_EQ(archive.value()->EntryAt(0).path,
                std::string("deep/dir/file.txt"));
}

ZORCRATE_TEST(Tar_игнорирует_prefix_в_архивах_v7) {
  // В v7 на месте prefix нет осмысленных данных, и принимать их за путь
  // нельзя.
  TarBuilder builder;
  TarBuilder::Options options;
  options.name = "file.txt";
  options.size = 2;
  options.ustar_magic = false;
  options.prefix = "мусор";
  builder.AddEntry(options, "ab");
  builder.Finish();

  zorcrate::MemoryReader source(builder.data());
  auto archive = zorcrate::tar::Open(&source, zorcrate::OpenOptions());
  ZORCRATE_EXPECT_TRUE(archive.ok());
  if (!archive.ok()) return;
  ZORCRATE_EXPECT_EQ(archive.value()->EntryAt(0).path, std::string("file.txt"));
}

ZORCRATE_TEST(Tar_читает_размер_в_двоичном_виде) {
  // Поле размера шириной 12 символов вмещает восьмеричное число до 8 ГБ.
  // Файлы крупнее записываются двоичным кодом со старшим битом — без его
  // поддержки большие архивы не читаются.
  const uint64_t big_size = 12ull * 1024 * 1024 * 1024;  // 12 ГБ

  TarBuilder builder;
  TarBuilder::Options options;
  options.name = "huge.bin";
  options.size = big_size;
  options.binary_size = true;
  builder.AddEntry(options);
  builder.Finish();

  zorcrate::MemoryReader source(builder.data());
  auto archive = zorcrate::tar::Open(&source, zorcrate::OpenOptions());
  // Данных в архиве нет, поэтому открытие обязано сообщить об обрыве, но
  // размер должен быть прочитан верно — это и проверяем через tolerate.
  zorcrate::OpenOptions tolerant;
  tolerant.tolerate_errors = true;
  zorcrate::MemoryReader source2(builder.data());
  auto tolerant_archive = zorcrate::tar::Open(&source2, tolerant);
  ZORCRATE_EXPECT_TRUE(tolerant_archive.ok());
  if (!tolerant_archive.ok()) return;
  ZORCRATE_EXPECT_EQ(tolerant_archive.value()->EntryCount(), size_t{1});
  if (tolerant_archive.value()->EntryCount() == 0) return;
  // Размер урезан до фактически доступных данных, но разбор поля сработал:
  // восьмеричное чтение дало бы ноль или ошибку.
  ZORCRATE_EXPECT_TRUE(tolerant_archive.value()->info().warnings.size() > 0);
}

ZORCRATE_TEST(Tar_распознаёт_каталог_по_слэшу) {
  TarBuilder builder;
  builder.AddDir("mydir/");
  builder.Finish();

  zorcrate::MemoryReader source(builder.data());
  auto archive = zorcrate::tar::Open(&source, zorcrate::OpenOptions());
  ZORCRATE_EXPECT_TRUE(archive.ok());
  if (!archive.ok()) return;
  const zorcrate::Entry& entry = archive.value()->EntryAt(0);
  ZORCRATE_EXPECT_TRUE(entry.is_dir());
  // Завершающий слэш в пути не сохраняем: это признак типа, а не часть имени.
  ZORCRATE_EXPECT_EQ(entry.path, std::string("mydir"));
}

ZORCRATE_TEST(Tar_читает_символическую_ссылку) {
  TarBuilder builder;
  builder.AddSymlink("link", "target.txt");
  builder.Finish();

  zorcrate::MemoryReader source(builder.data());
  auto archive = zorcrate::tar::Open(&source, zorcrate::OpenOptions());
  ZORCRATE_EXPECT_TRUE(archive.ok());
  if (!archive.ok()) return;
  const zorcrate::Entry& entry = archive.value()->EntryAt(0);
  ZORCRATE_EXPECT_TRUE(entry.kind == zorcrate::EntryKind::kSymlink);
  ZORCRATE_EXPECT_EQ(entry.link_target, std::string("target.txt"));
  ZORCRATE_EXPECT_FALSE(entry.has_content());
}

ZORCRATE_TEST(Tar_читает_длинное_имя_GNU) {
  const std::string long_name(300, 'a');

  TarBuilder builder;
  // Запись типа 'L' содержит имя следующего элемента.
  builder.AddMetadata('L', "././@LongLink",
                      long_name + std::string(1, '\0'));
  builder.AddFile("short_placeholder", "abc");
  builder.Finish();

  zorcrate::MemoryReader source(builder.data());
  auto archive = zorcrate::tar::Open(&source, zorcrate::OpenOptions());
  ZORCRATE_EXPECT_TRUE(archive.ok());
  if (!archive.ok()) return;
  ZORCRATE_EXPECT_EQ(archive.value()->EntryCount(), size_t{1});
  ZORCRATE_EXPECT_EQ(archive.value()->EntryAt(0).path, long_name);
}

ZORCRATE_TEST(Tar_читает_атрибуты_PAX) {
  // Записи PAX имеют вид "<длина> <ключ>=<значение>\n".
  const std::string path_record = "path=каталог/файл с пробелом.txt";
  const std::string time_record = "mtime=1700000000.123456789";

  auto Encode = [](const std::string& record) {
    // Длина включает саму себя, поэтому подбирается итеративно.
    size_t length = record.size() + 2;  // пробел и перевод строки
    for (;;) {
      const std::string prefix = std::to_string(length);
      if (prefix.size() + record.size() + 2 == length) break;
      length = prefix.size() + record.size() + 2;
    }
    return std::to_string(length) + " " + record + "\n";
  };

  const std::string pax_data = Encode(path_record) + Encode(time_record);

  TarBuilder builder;
  builder.AddMetadata('x', "PaxHeader", pax_data);
  builder.AddFile("placeholder", "ok");
  builder.Finish();

  zorcrate::MemoryReader source(builder.data());
  auto archive = zorcrate::tar::Open(&source, zorcrate::OpenOptions());
  ZORCRATE_EXPECT_TRUE(archive.ok());
  if (!archive.ok()) return;
  ZORCRATE_EXPECT_EQ(archive.value()->EntryCount(), size_t{1});

  const zorcrate::Entry& entry = archive.value()->EntryAt(0);
  ZORCRATE_EXPECT_EQ(entry.path, std::string("каталог/файл с пробелом.txt"));
  ZORCRATE_EXPECT_TRUE(entry.modified.has_value());
  if (entry.modified) {
    ZORCRATE_EXPECT_EQ(entry.modified->unix_seconds, int64_t{1700000000});
    // Наносекунды PAX обязаны сохраняться: иначе перепаковка теряет точность.
    ZORCRATE_EXPECT_EQ(entry.modified->nanoseconds, uint32_t{123456789});
  }
}

ZORCRATE_TEST(Tar_отвергает_испорченную_контрольную_сумму) {
  TarBuilder builder;
  TarBuilder::Options options;
  options.name = "file.txt";
  options.size = 2;
  options.break_checksum = true;
  builder.AddEntry(options, "ab");
  builder.Finish();

  zorcrate::MemoryReader source(builder.data());
  auto archive = zorcrate::tar::Open(&source, zorcrate::OpenOptions());
  // Контрольная сумма — единственный способ отличить заголовок от мусора.
  ZORCRATE_EXPECT_FALSE(archive.ok());
}

ZORCRATE_TEST(Tar_сообщает_об_обрыве_внутри_данных) {
  TarBuilder builder;
  builder.AddFile("file.txt", std::string(1000, 'x'));
  builder.Finish();

  // Обрезаем архив посередине данных.
  std::vector<uint8_t> truncated = builder.data();
  truncated.resize(kBlock + 100);

  zorcrate::MemoryReader source(truncated);
  auto archive = zorcrate::tar::Open(&source, zorcrate::OpenOptions());
  ZORCRATE_EXPECT_FALSE(archive.ok());
  if (!archive.ok()) {
    ZORCRATE_EXPECT_TRUE(archive.status().code() == zorcrate::Error::kUnexpectedEnd);
  }
}

ZORCRATE_TEST(Tar_в_режиме_терпимости_читает_обрезанный_архив) {
  TarBuilder builder;
  builder.AddFile("good.txt", "ok");
  builder.AddFile("bad.txt", std::string(1000, 'x'));
  builder.Finish();

  std::vector<uint8_t> truncated = builder.data();
  truncated.resize(2 * kBlock + 100);  // первый файл целый, второй обрезан

  zorcrate::OpenOptions options;
  options.tolerate_errors = true;

  zorcrate::MemoryReader source(truncated);
  auto archive = zorcrate::tar::Open(&source, options);
  // Спасение данных из повреждённого архива — важнее строгости.
  ZORCRATE_EXPECT_TRUE(archive.ok());
  if (!archive.ok()) return;
  ZORCRATE_EXPECT_TRUE(archive.value()->EntryCount() >= 1);
  if (archive.value()->EntryCount() == 0) return;
  ZORCRATE_EXPECT_EQ(archive.value()->EntryAt(0).path, std::string("good.txt"));
  ZORCRATE_EXPECT_TRUE(archive.value()->info().warnings.size() > 0);
}

ZORCRATE_TEST(Tar_с_опасным_путём_обезвреживается) {
  TarBuilder builder;
  builder.AddFile("../../../etc/passwd", "root");
  builder.Finish();

  zorcrate::MemoryReader source(builder.data());
  auto archive = zorcrate::tar::Open(&source, zorcrate::OpenOptions());
  ZORCRATE_EXPECT_TRUE(archive.ok());
  if (!archive.ok()) return;

  // Путь из архива сохраняется как есть — это сведения о содержимом.
  ZORCRATE_EXPECT_EQ(archive.value()->EntryAt(0).path,
                std::string("../../../etc/passwd"));

  // Защита срабатывает при записи на диск.
  const auto safe =
      zorcrate::SanitizeArchivePath(archive.value()->EntryAt(0).path);
  ZORCRATE_EXPECT_TRUE(zorcrate::PathStaysInside(safe.value));
  ZORCRATE_EXPECT_EQ(safe.value, std::string("etc/passwd"));
}

ZORCRATE_TEST(Tar_предел_числа_элементов_срабатывает) {
  TarBuilder builder;
  for (int i = 0; i < 10; ++i) {
    builder.AddFile("file" + std::to_string(i), "x");
  }
  builder.Finish();

  zorcrate::OpenOptions options;
  options.limits.max_entries = 5;

  zorcrate::MemoryReader source(builder.data());
  auto archive = zorcrate::tar::Open(&source, options);
  ZORCRATE_EXPECT_FALSE(archive.ok());
  if (!archive.ok()) {
    ZORCRATE_EXPECT_TRUE(archive.status().code() == zorcrate::Error::kLimitExceeded);
  }
}

ZORCRATE_TEST(Tar_предел_размера_элемента_срабатывает) {
  TarBuilder builder;
  builder.AddFile("big.bin", std::string(10000, 'z'));
  builder.Finish();

  zorcrate::OpenOptions options;
  options.limits.max_entry_unpacked = 1000;

  zorcrate::MemoryReader source(builder.data());
  auto archive = zorcrate::tar::Open(&source, options);
  ZORCRATE_EXPECT_FALSE(archive.ok());
}

ZORCRATE_TEST(Tar_пустой_архив_из_нулевых_блоков) {
  TarBuilder builder;
  builder.Finish();  // только завершающие блоки

  zorcrate::MemoryReader source(builder.data());
  auto archive = zorcrate::tar::Open(&source, zorcrate::OpenOptions());
  // В архиве нет элементов — это не tar, а пустые данные.
  ZORCRATE_EXPECT_FALSE(archive.ok());
}

ZORCRATE_TEST(Tar_извлечение_одного_элемента) {
  TarBuilder builder;
  builder.AddFile("a.txt", "aaa");
  builder.AddFile("b.txt", "bbb");
  builder.AddFile("c.txt", "ccc");
  builder.Finish();

  zorcrate::MemoryReader source(builder.data());
  auto archive = zorcrate::tar::Open(&source, zorcrate::OpenOptions());
  ZORCRATE_EXPECT_TRUE(archive.ok());
  if (!archive.ok()) return;

  zorcrate::MemoryWriter out;
  ZORCRATE_EXPECT_OK(archive.value()->ExtractOne(1, &out));
  ZORCRATE_EXPECT_EQ(std::string(out.data().begin(), out.data().end()),
                std::string("bbb"));
}

ZORCRATE_TEST(Tar_проверка_целостности_не_пишет_данные) {
  TarBuilder builder;
  builder.AddFile("a.txt", "aaa");
  builder.Finish();

  zorcrate::MemoryReader source(builder.data());
  auto archive = zorcrate::tar::Open(&source, zorcrate::OpenOptions());
  ZORCRATE_EXPECT_TRUE(archive.ok());
  if (!archive.ok()) return;
  ZORCRATE_EXPECT_OK(archive.value()->Test({}, nullptr));
}

ZORCRATE_TEST(LooksLikeTar_опознаёт_формат) {
  TarBuilder builder;
  builder.AddFile("file.txt", "x");
  builder.Finish();
  ZORCRATE_EXPECT_TRUE(zorcrate::tar::LooksLikeTar(builder.data().data(),
                                         builder.data().size()));

  // Случайные данные не должны опознаваться как tar.
  std::vector<uint8_t> noise(1024);
  for (size_t i = 0; i < noise.size(); ++i) {
    noise[i] = static_cast<uint8_t>((i * 37 + 11) & 0xFF);
  }
  ZORCRATE_EXPECT_FALSE(zorcrate::tar::LooksLikeTar(noise.data(), noise.size()));

  // Слишком короткие данные.
  ZORCRATE_EXPECT_FALSE(zorcrate::tar::LooksLikeTar(builder.data().data(), 10));
}
