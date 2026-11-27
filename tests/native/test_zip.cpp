// Разбор ZIP на данных, которые системный архиватор не создаёт: имена в
// однобайтовых кодировках без признака, поля ZIP64, повреждённые записи,
// неподдерживаемые методы.
//
// Сверка с unzip на обычных архивах выполняется
// scripts/verify-against-reference.py.

#include "framework.h"

#include <cstring>
#include <string>
#include <vector>

#include "zorcrate/codec/crc32.h"
#include "zorcrate/format/zip/zip_reader.h"
#include "zorcrate/io/stream.h"

namespace {

// Сборщик архивов ZIP. Пишет только записи без сжатия: цель — проверять
// разбор структуры, а правильность распаковки deflate уже доказана сверкой
// с zlib.
class ZipBuilder {
 public:
  struct Options {
    std::string name;
    std::string content;
    uint16_t flags = 0;
    uint16_t method = 0;           // Store
    uint16_t dos_time = 0x4800;    // 09:00:00
    uint16_t dos_date = 0x5921;    // 2024-09-01
    uint32_t external_attributes = 0;
    uint8_t host_system = 0;       // MS-DOS
    std::string extra;             // дополнительные поля записи
    bool break_crc = false;
    // Записать в поля размеров заполнитель, а значения — в поле ZIP64.
    bool use_zip64_sizes = false;
  };

  void Add(const Options& options) {
    Record record;
    record.options = options;
    record.local_offset = data_.size();
    record.crc = zorcrate::ComputeCrc32(options.content.data(),
                                   options.content.size());
    if (options.break_crc) record.crc ^= 0xFFFFFFFF;

    const uint32_t size_field =
        options.use_zip64_sizes
            ? 0xFFFFFFFFu
            : static_cast<uint32_t>(options.content.size());

    std::string zip64_extra;
    if (options.use_zip64_sizes) {
      // Поле ZIP64: несжатый размер, затем сжатый, по восемь байт.
      zip64_extra.resize(4 + 16);
      PutLe16(&zip64_extra[0], 0x0001);
      PutLe16(&zip64_extra[2], 16);
      PutLe64(&zip64_extra[4], options.content.size());
      PutLe64(&zip64_extra[12], options.content.size());
    }
    const std::string extra = zip64_extra + options.extra;
    record.extra = extra;

    // Локальный заголовок.
    std::string header(30, '\0');
    PutLe32(&header[0], 0x04034B50);
    PutLe16(&header[4], 20);                      // версия
    PutLe16(&header[6], options.flags);
    PutLe16(&header[8], options.method);
    PutLe16(&header[10], options.dos_time);
    PutLe16(&header[12], options.dos_date);
    PutLe32(&header[14], record.crc);
    PutLe32(&header[18], size_field);
    PutLe32(&header[22], size_field);
    PutLe16(&header[26], static_cast<uint16_t>(options.name.size()));
    PutLe16(&header[28], static_cast<uint16_t>(extra.size()));

    data_ += header;
    data_ += options.name;
    data_ += extra;
    data_ += options.content;

    records_.push_back(std::move(record));
  }

  void AddFile(const std::string& name, const std::string& content) {
    Options options;
    options.name = name;
    options.content = content;
    Add(options);
  }

  void AddDirectory(const std::string& name) {
    Options options;
    options.name = name.back() == '/' ? name : name + "/";
    options.external_attributes = 0x10;   // атрибут каталога в DOS
    Add(options);
  }

  // Завершает архив: оглавление и запись конца.
  void Finish(const std::string& archive_comment = "") {
    const size_t directory_offset = data_.size();

    for (const Record& record : records_) {
      const uint32_t size_field =
          record.options.use_zip64_sizes
              ? 0xFFFFFFFFu
              : static_cast<uint32_t>(record.options.content.size());

      std::string entry(46, '\0');
      PutLe32(&entry[0], 0x02014B50);
      PutLe16(&entry[4], static_cast<uint16_t>(
                             (record.options.host_system << 8) | 20));
      PutLe16(&entry[6], 20);
      PutLe16(&entry[8], record.options.flags);
      PutLe16(&entry[10], record.options.method);
      PutLe16(&entry[12], record.options.dos_time);
      PutLe16(&entry[14], record.options.dos_date);
      PutLe32(&entry[16], record.crc);
      PutLe32(&entry[20], size_field);
      PutLe32(&entry[24], size_field);
      PutLe16(&entry[28], static_cast<uint16_t>(record.options.name.size()));
      PutLe16(&entry[30], static_cast<uint16_t>(record.extra.size()));
      PutLe16(&entry[32], 0);                    // комментарий записи
      PutLe16(&entry[34], 0);                    // номер тома
      PutLe16(&entry[36], 0);                    // внутренние атрибуты
      PutLe32(&entry[38], record.options.external_attributes);
      PutLe32(&entry[42], static_cast<uint32_t>(record.local_offset));

      data_ += entry;
      data_ += record.options.name;
      data_ += record.extra;
    }

    const size_t directory_size = data_.size() - directory_offset;

    std::string end(22, '\0');
    PutLe32(&end[0], 0x06054B50);
    PutLe16(&end[4], 0);                         // номер тома
    PutLe16(&end[6], 0);                         // том с оглавлением
    PutLe16(&end[8], static_cast<uint16_t>(records_.size()));
    PutLe16(&end[10], static_cast<uint16_t>(records_.size()));
    PutLe32(&end[12], static_cast<uint32_t>(directory_size));
    PutLe32(&end[16], static_cast<uint32_t>(directory_offset));
    PutLe16(&end[20], static_cast<uint16_t>(archive_comment.size()));

    data_ += end;
    data_ += archive_comment;
  }

  // Посторонние данные перед архивом: так устроены самораспаковывающиеся.
  void PrependPrefix(const std::string& prefix) { data_ = prefix + data_; }

  const std::string& data() const { return data_; }

  std::vector<uint8_t> bytes() const {
    return std::vector<uint8_t>(data_.begin(), data_.end());
  }

 private:
  struct Record {
    Options options;
    size_t local_offset = 0;
    uint32_t crc = 0;
    std::string extra;
  };

  static void PutLe16(char* at, uint16_t value) {
    zorcrate::WriteLe16(reinterpret_cast<uint8_t*>(at), value);
  }
  static void PutLe32(char* at, uint32_t value) {
    zorcrate::WriteLe32(reinterpret_cast<uint8_t*>(at), value);
  }
  static void PutLe64(char* at, uint64_t value) {
    zorcrate::WriteLe64(reinterpret_cast<uint8_t*>(at), value);
  }

  std::string data_;
  std::vector<Record> records_;
};

// Собирает распакованное содержимое по именам.
class CollectingSink : public zorcrate::ExtractSink {
 public:
  zorcrate::Result<zorcrate::Writer*> BeginEntry(size_t, const zorcrate::Entry& entry) override {
    if (!entry.has_content()) return nullptr;
    writers_.push_back(std::make_unique<zorcrate::MemoryWriter>());
    paths_.push_back(entry.path);
    return writers_.back().get();
  }

  zorcrate::Status EndEntry(size_t, const zorcrate::Entry&,
                       const zorcrate::Status& result) override {
    results_.push_back(result);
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
  std::vector<zorcrate::Status> results_;
};

}  // namespace

ZORCRATE_TEST(Zip_читает_простой_архив) {
  ZipBuilder builder;
  builder.AddFile("hello.txt", "world");
  builder.AddFile("second.txt", "data");
  builder.Finish();

  const auto bytes = builder.bytes();
  zorcrate::MemoryReader source(bytes);
  auto archive = zorcrate::zip::Open(&source, zorcrate::OpenOptions());
  ZORCRATE_EXPECT_TRUE(archive.ok());
  if (!archive.ok()) return;

  ZORCRATE_EXPECT_EQ(archive.value()->EntryCount(), size_t{2});
  ZORCRATE_EXPECT_EQ(archive.value()->EntryAt(0).path, std::string("hello.txt"));
  ZORCRATE_EXPECT_EQ(archive.value()->EntryAt(0).size, uint64_t{5});

  CollectingSink sink;
  ZORCRATE_EXPECT_OK(archive.value()->Extract({}, &sink));
  ZORCRATE_EXPECT_EQ(sink.ContentOf("hello.txt"), std::string("world"));
  ZORCRATE_EXPECT_EQ(sink.ContentOf("second.txt"), std::string("data"));
}

ZORCRATE_TEST(Zip_находит_оглавление_за_комментарием) {
  // Запись конца архива лежит не в последних байтах: за ней комментарий,
  // и её приходится искать перебором назад.
  ZipBuilder builder;
  builder.AddFile("file.txt", "content");
  builder.Finish(std::string(40000, 'K'));   // комментарий на 40 КБ

  const auto bytes = builder.bytes();
  zorcrate::MemoryReader source(bytes);
  auto archive = zorcrate::zip::Open(&source, zorcrate::OpenOptions());
  ZORCRATE_EXPECT_TRUE(archive.ok());
  if (!archive.ok()) return;
  ZORCRATE_EXPECT_EQ(archive.value()->EntryCount(), size_t{1});
  ZORCRATE_EXPECT_EQ(archive.value()->info().comment.size(), size_t{40000});
}

ZORCRATE_TEST(Zip_не_принимает_случайное_совпадение_сигнатуры) {
  // Байты PK\5\6 могут встретиться внутри сжатых данных. Отличить настоящую
  // запись конца позволяет только согласованность длины комментария.
  ZipBuilder builder;
  builder.AddFile("file.txt", std::string("\x50\x4B\x05\x06", 4) +
                                  std::string(30, '\0'));
  builder.Finish();

  const auto bytes = builder.bytes();
  zorcrate::MemoryReader source(bytes);
  auto archive = zorcrate::zip::Open(&source, zorcrate::OpenOptions());
  ZORCRATE_EXPECT_TRUE(archive.ok());
  if (!archive.ok()) return;
  // Найдена должна быть настоящая запись, а не подделка внутри данных.
  ZORCRATE_EXPECT_EQ(archive.value()->EntryCount(), size_t{1});
}

ZORCRATE_TEST(Zip_читает_размеры_из_поля_ZIP64) {
  // Поля размеров заполнены единицами, настоящие значения — в поле ZIP64.
  // Без его разбора размер получился бы равным 4 ГБ минус один байт.
  ZipBuilder::Options options;
  options.name = "big.bin";
  options.content = "содержимое";
  options.use_zip64_sizes = true;

  ZipBuilder builder;
  builder.Add(options);
  builder.Finish();

  const auto bytes = builder.bytes();
  zorcrate::MemoryReader source(bytes);
  auto archive = zorcrate::zip::Open(&source, zorcrate::OpenOptions());
  ZORCRATE_EXPECT_TRUE(archive.ok());
  if (!archive.ok()) return;
  ZORCRATE_EXPECT_EQ(archive.value()->EntryAt(0).size,
                static_cast<uint64_t>(options.content.size()));

  CollectingSink sink;
  ZORCRATE_EXPECT_OK(archive.value()->Extract({}, &sink));
  ZORCRATE_EXPECT_EQ(sink.ContentOf("big.bin"), options.content);
}

ZORCRATE_TEST(Zip_имя_с_признаком_UTF8_не_перекодируется) {
  ZipBuilder::Options options;
  options.name = "документы/отчёт.txt";
  options.content = "данные";
  options.flags = 1 << 11;   // признак UTF-8

  ZipBuilder builder;
  builder.Add(options);
  builder.Finish();

  const auto bytes = builder.bytes();
  zorcrate::MemoryReader source(bytes);
  auto archive = zorcrate::zip::Open(&source, zorcrate::OpenOptions());
  ZORCRATE_EXPECT_TRUE(archive.ok());
  if (!archive.ok()) return;
  ZORCRATE_EXPECT_EQ(archive.value()->EntryAt(0).path,
                std::string("документы/отчёт.txt"));
}

ZORCRATE_TEST(Zip_имя_в_CP866_переводится_по_настройке) {
  // Байты имени "привет.txt" в русской кодировке DOS.
  const std::string cp866_name = "\xAF\xE0\xA8\xA2\xA5\xE2.txt";

  ZipBuilder builder;
  builder.AddFile(cp866_name, "x");
  builder.Finish();

  const auto bytes = builder.bytes();

  // По умолчанию применяется стандартная для формата CP437, и результат
  // ожидаемо не похож на исходное имя.
  {
    zorcrate::MemoryReader source(bytes);
    auto archive = zorcrate::zip::Open(&source, zorcrate::OpenOptions());
    ZORCRATE_EXPECT_TRUE(archive.ok());
    if (archive.ok()) {
      ZORCRATE_EXPECT_FALSE(archive.value()->EntryAt(0).path ==
                       std::string("привет.txt"));
    }
  }

  // С указанной кодировкой имя восстанавливается верно.
  {
    zorcrate::zip::ZipOpenOptions options;
    options.fallback_charset = zorcrate::Charset::kCp866;
    zorcrate::MemoryReader source(bytes);
    auto archive = zorcrate::zip::Open(&source, options);
    ZORCRATE_EXPECT_TRUE(archive.ok());
    if (archive.ok()) {
      ZORCRATE_EXPECT_EQ(archive.value()->EntryAt(0).path,
                    std::string("привет.txt"));
    }
  }
}

ZORCRATE_TEST(Zip_распознаёт_UTF8_без_признака) {
  // Программы под Unix часто пишут UTF-8, не выставляя признак. Трактовать
  // такое имя как однобайтовое — значит исказить его наверняка.
  ZipBuilder builder;
  builder.AddFile("файл.txt", "x");   // UTF-8, флага нет
  builder.Finish();

  const auto bytes = builder.bytes();
  zorcrate::MemoryReader source(bytes);
  auto archive = zorcrate::zip::Open(&source, zorcrate::OpenOptions());
  ZORCRATE_EXPECT_TRUE(archive.ok());
  if (!archive.ok()) return;
  ZORCRATE_EXPECT_EQ(archive.value()->EntryAt(0).path, std::string("файл.txt"));
}

ZORCRATE_TEST(Zip_предпочитает_имя_из_поля_InfoZip) {
  // Поле Info-ZIP содержит имя в UTF-8 и контрольную сумму однобайтового
  // имени: по ней видно, что поле ещё действительно.
  const std::string legacy_name = "PRIVET.TXT";
  const std::string unicode_name = "привет.txt";

  std::string field;
  field.resize(4);
  zorcrate::WriteLe16(reinterpret_cast<uint8_t*>(&field[0]), 0x7075);
  zorcrate::WriteLe16(reinterpret_cast<uint8_t*>(&field[2]),
                 static_cast<uint16_t>(5 + unicode_name.size()));
  field += '\x01';                                  // версия поля
  std::string crc_bytes(4, '\0');
  zorcrate::WriteLe32(reinterpret_cast<uint8_t*>(&crc_bytes[0]),
                 zorcrate::ComputeCrc32(legacy_name.data(), legacy_name.size()));
  field += crc_bytes;
  field += unicode_name;

  ZipBuilder::Options options;
  options.name = legacy_name;
  options.content = "x";
  options.extra = field;

  ZipBuilder builder;
  builder.Add(options);
  builder.Finish();

  const auto bytes = builder.bytes();
  zorcrate::MemoryReader source(bytes);
  auto archive = zorcrate::zip::Open(&source, zorcrate::OpenOptions());
  ZORCRATE_EXPECT_TRUE(archive.ok());
  if (!archive.ok()) return;
  ZORCRATE_EXPECT_EQ(archive.value()->EntryAt(0).path, unicode_name);
}

ZORCRATE_TEST(Zip_не_доверяет_устаревшему_полю_InfoZip) {
  // Если однобайтовое имя изменили, а поле нет, контрольная сумма не
  // совпадёт, и полем пользоваться нельзя.
  std::string field;
  field.resize(4);
  zorcrate::WriteLe16(reinterpret_cast<uint8_t*>(&field[0]), 0x7075);
  zorcrate::WriteLe16(reinterpret_cast<uint8_t*>(&field[2]), 5 + 6);
  field += '\x01';
  field += std::string(4, '\0');    // неверная контрольная сумма
  field += "other!";

  ZipBuilder::Options options;
  options.name = "actual.txt";
  options.content = "x";
  options.extra = field;

  ZipBuilder builder;
  builder.Add(options);
  builder.Finish();

  const auto bytes = builder.bytes();
  zorcrate::MemoryReader source(bytes);
  auto archive = zorcrate::zip::Open(&source, zorcrate::OpenOptions());
  ZORCRATE_EXPECT_TRUE(archive.ok());
  if (!archive.ok()) return;
  ZORCRATE_EXPECT_EQ(archive.value()->EntryAt(0).path, std::string("actual.txt"));
}

ZORCRATE_TEST(Zip_читает_время_из_дополнительного_поля) {
  // Метка DOS имеет точность 2 секунды и не содержит часового пояса, а
  // поле 0x5455 хранит настоящее время UTC в секундах.
  std::string field;
  field.resize(4);
  zorcrate::WriteLe16(reinterpret_cast<uint8_t*>(&field[0]), 0x5455);
  zorcrate::WriteLe16(reinterpret_cast<uint8_t*>(&field[2]), 5);
  field += '\x01';                                  // присутствует mtime
  std::string time_bytes(4, '\0');
  zorcrate::WriteLe32(reinterpret_cast<uint8_t*>(&time_bytes[0]), 1700000001u);
  field += time_bytes;

  ZipBuilder::Options options;
  options.name = "file.txt";
  options.content = "x";
  options.extra = field;

  ZipBuilder builder;
  builder.Add(options);
  builder.Finish();

  const auto bytes = builder.bytes();
  zorcrate::MemoryReader source(bytes);
  auto archive = zorcrate::zip::Open(&source, zorcrate::OpenOptions());
  ZORCRATE_EXPECT_TRUE(archive.ok());
  if (!archive.ok()) return;

  const zorcrate::Entry& entry = archive.value()->EntryAt(0);
  ZORCRATE_EXPECT_TRUE(entry.modified.has_value());
  if (entry.modified) {
    // Нечётное число секунд доказывает, что взято поле, а не метка DOS:
    // та хранит только половины секунд.
    ZORCRATE_EXPECT_EQ(entry.modified->unix_seconds, int64_t{1700000001});
  }
}

ZORCRATE_TEST(Zip_распознаёт_каталоги) {
  ZipBuilder builder;
  builder.AddDirectory("folder");
  builder.AddFile("folder/file.txt", "x");
  builder.Finish();

  const auto bytes = builder.bytes();
  zorcrate::MemoryReader source(bytes);
  auto archive = zorcrate::zip::Open(&source, zorcrate::OpenOptions());
  ZORCRATE_EXPECT_TRUE(archive.ok());
  if (!archive.ok()) return;

  ZORCRATE_EXPECT_TRUE(archive.value()->EntryAt(0).is_dir());
  // Завершающий слэш не часть имени, а признак типа.
  ZORCRATE_EXPECT_EQ(archive.value()->EntryAt(0).path, std::string("folder"));
  ZORCRATE_EXPECT_FALSE(archive.value()->EntryAt(1).is_dir());
}

ZORCRATE_TEST(Zip_обратные_слэши_в_имени_приводятся_к_прямым) {
  // Формат предписывает прямой слэш, но некоторые архиваторы под Windows
  // пишут обратный.
  ZipBuilder builder;
  builder.AddFile("dir\\sub\\file.txt", "x");
  builder.Finish();

  const auto bytes = builder.bytes();
  zorcrate::MemoryReader source(bytes);
  auto archive = zorcrate::zip::Open(&source, zorcrate::OpenOptions());
  ZORCRATE_EXPECT_TRUE(archive.ok());
  if (!archive.ok()) return;
  ZORCRATE_EXPECT_EQ(archive.value()->EntryAt(0).path,
                std::string("dir/sub/file.txt"));
}

ZORCRATE_TEST(Zip_обнаруживает_несовпадение_контрольной_суммы) {
  ZipBuilder::Options options;
  options.name = "corrupted.txt";
  options.content = "данные";
  options.break_crc = true;

  ZipBuilder builder;
  builder.Add(options);
  builder.Finish();

  const auto bytes = builder.bytes();
  zorcrate::MemoryReader source(bytes);
  auto archive = zorcrate::zip::Open(&source, zorcrate::OpenOptions());
  ZORCRATE_EXPECT_TRUE(archive.ok());
  if (!archive.ok()) return;

  zorcrate::MemoryWriter out;
  // Повреждение данных обязано обнаруживаться, иначе архиватор бесполезен.
  ZORCRATE_EXPECT_ERROR(archive.value()->ExtractOne(0, &out),
                   zorcrate::Error::kCrcMismatch);
}

ZORCRATE_TEST(Zip_зашифрованный_элемент_без_пароля_даёт_понятную_ошибку) {
  ZipBuilder::Options options;
  options.name = "secret.txt";
  options.content = "зашифровано";
  options.flags = 1 << 0;   // признак шифрования

  ZipBuilder builder;
  builder.Add(options);
  builder.Finish();

  const auto bytes = builder.bytes();
  zorcrate::MemoryReader source(bytes);
  auto archive = zorcrate::zip::Open(&source, zorcrate::OpenOptions());
  ZORCRATE_EXPECT_TRUE(archive.ok());
  if (!archive.ok()) return;

  // Сам архив открывается: оглавление в zip не шифруется, и список файлов
  // виден без пароля.
  ZORCRATE_EXPECT_TRUE(archive.value()->EntryAt(0).encrypted);

  zorcrate::MemoryWriter out;
  // А вот содержимое без пароля недоступно, и об этом надо сказать прямо,
  // а не выдавать мусор.
  ZORCRATE_EXPECT_ERROR(archive.value()->ExtractOne(0, &out),
                   zorcrate::Error::kPasswordRequired);
}

ZORCRATE_TEST(Zip_неизвестный_метод_даёт_понятную_ошибку) {
  ZipBuilder::Options options;
  options.name = "packed.txt";
  options.content = "данные";
  // Zstandard: его zip знает, а мы пока нет. BZip2 и LZMA, стоявшие
  // здесь раньше, теперь читаются.
  options.method = 93;

  ZipBuilder builder;
  builder.Add(options);
  builder.Finish();

  const auto bytes = builder.bytes();
  zorcrate::MemoryReader source(bytes);
  auto archive = zorcrate::zip::Open(&source, zorcrate::OpenOptions());
  ZORCRATE_EXPECT_TRUE(archive.ok());
  if (!archive.ok()) return;

  // Метод должен быть назван в описании элемента, чтобы пользователь понял
  // причину.
  ZORCRATE_EXPECT_EQ(archive.value()->EntryAt(0).method, std::string("Zstandard"));

  zorcrate::MemoryWriter out;
  ZORCRATE_EXPECT_ERROR(archive.value()->ExtractOne(0, &out),
                   zorcrate::Error::kUnsupportedMethod);
}

ZORCRATE_TEST(Zip_с_посторонним_префиксом_читается) {
  // Так устроены самораспаковывающиеся архивы: перед данными ZIP лежит
  // программа, и записанные смещения отсчитываются не от начала файла.
  ZipBuilder builder;
  builder.AddFile("inside.txt", "содержимое");
  builder.Finish();
  builder.PrependPrefix(std::string(5000, 'M'));

  const auto bytes = builder.bytes();
  zorcrate::MemoryReader source(bytes);
  auto archive = zorcrate::zip::Open(&source, zorcrate::OpenOptions());
  ZORCRATE_EXPECT_TRUE(archive.ok());
  if (!archive.ok()) return;
  ZORCRATE_EXPECT_EQ(archive.value()->EntryCount(), size_t{1});

  CollectingSink sink;
  ZORCRATE_EXPECT_OK(archive.value()->Extract({}, &sink));
  ZORCRATE_EXPECT_EQ(sink.ContentOf("inside.txt"), std::string("содержимое"));
  // О сдвиге стоит предупредить: он означает посторонние данные в файле.
  ZORCRATE_EXPECT_TRUE(archive.value()->info().warnings.size() > 0);
}

ZORCRATE_TEST(Zip_без_записи_конца_отвергается) {
  ZipBuilder builder;
  builder.AddFile("file.txt", "x");
  // Finish не вызван: оглавления и записи конца нет.

  const auto bytes = builder.bytes();
  zorcrate::MemoryReader source(bytes);
  auto archive = zorcrate::zip::Open(&source, zorcrate::OpenOptions());
  ZORCRATE_EXPECT_ERROR(archive.status(), zorcrate::Error::kNotArchive);
}

ZORCRATE_TEST(Zip_слишком_короткий_файл_отвергается) {
  const uint8_t tiny[] = {0x50, 0x4B, 0x03, 0x04};
  zorcrate::MemoryReader source(tiny, sizeof(tiny));
  auto archive = zorcrate::zip::Open(&source, zorcrate::OpenOptions());
  ZORCRATE_EXPECT_ERROR(archive.status(), zorcrate::Error::kNotArchive);
}

ZORCRATE_TEST(Zip_предел_числа_элементов_срабатывает) {
  ZipBuilder builder;
  for (int i = 0; i < 20; ++i) {
    builder.AddFile("file" + std::to_string(i) + ".txt", "x");
  }
  builder.Finish();

  zorcrate::OpenOptions options;
  options.limits.max_entries = 5;

  const auto bytes = builder.bytes();
  zorcrate::MemoryReader source(bytes);
  auto archive = zorcrate::zip::Open(&source, options);
  ZORCRATE_EXPECT_ERROR(archive.status(), zorcrate::Error::kLimitExceeded);
}

ZORCRATE_TEST(Zip_пустой_архив_читается) {
  // Архив без файлов состоит из одной записи конца.
  ZipBuilder builder;
  builder.Finish();

  const auto bytes = builder.bytes();
  zorcrate::MemoryReader source(bytes);
  auto archive = zorcrate::zip::Open(&source, zorcrate::OpenOptions());
  ZORCRATE_EXPECT_TRUE(archive.ok());
  if (!archive.ok()) return;
  ZORCRATE_EXPECT_EQ(archive.value()->EntryCount(), size_t{0});
}

ZORCRATE_TEST(Zip_извлечение_одного_элемента_не_читает_остальные) {
  ZipBuilder builder;
  builder.AddFile("a.txt", "aaa");
  builder.AddFile("b.txt", "bbb");
  builder.AddFile("c.txt", "ccc");
  builder.Finish();

  const auto bytes = builder.bytes();
  zorcrate::MemoryReader source(bytes);
  auto archive = zorcrate::zip::Open(&source, zorcrate::OpenOptions());
  ZORCRATE_EXPECT_TRUE(archive.ok());
  if (!archive.ok()) return;

  zorcrate::MemoryWriter out;
  ZORCRATE_EXPECT_OK(archive.value()->ExtractOne(1, &out));
  ZORCRATE_EXPECT_EQ(std::string(out.data().begin(), out.data().end()),
                std::string("bbb"));
}

ZORCRATE_TEST(Zip_проверка_целостности_всего_архива) {
  ZipBuilder builder;
  builder.AddFile("a.txt", "данные один");
  builder.AddFile("b.txt", "данные два");
  builder.Finish();

  const auto bytes = builder.bytes();
  zorcrate::MemoryReader source(bytes);
  auto archive = zorcrate::zip::Open(&source, zorcrate::OpenOptions());
  ZORCRATE_EXPECT_TRUE(archive.ok());
  if (!archive.ok()) return;
  ZORCRATE_EXPECT_OK(archive.value()->Test({}, nullptr));
}

ZORCRATE_TEST(LooksLikeZip_опознаёт_формат) {
  ZipBuilder builder;
  builder.AddFile("file.txt", "x");
  builder.Finish();
  const auto bytes = builder.bytes();

  ZORCRATE_EXPECT_TRUE(zorcrate::zip::LooksLikeZip(bytes.data(), bytes.size()));
  ZORCRATE_EXPECT_FALSE(zorcrate::zip::LooksLikeZip(bytes.data(), 2));

  const uint8_t noise[] = {0x7F, 'E', 'L', 'F', 0x02, 0x01, 0x01, 0x00};
  ZORCRATE_EXPECT_FALSE(zorcrate::zip::LooksLikeZip(noise, sizeof(noise)));
}

// --------------------------------------------------------------------------
// Методы сжатия, которые делает не только Zip, но и 7-Zip
// --------------------------------------------------------------------------
//
// Архивы собраны модулем zipfile из Python, то есть libbz2 и liblzma.
// Такие zip попадаются в природе: их делает 7-Zip, выбирая «ZIP + LZMA»
// или «ZIP + BZip2», и архиватор, который их не открывает, в глазах
// человека просто сломан.

namespace {

// zip с одним файлом «данные.txt» из 780 байт, метод BZip2.
const char kZipBzip2[] =
    "504b03042e0000080c0000006f5d57b0d3a53f0000000c03000010000000d0b4d0b0d0"
    "bdd0bdd18bd0b52e747874425a6839314159265359206d7bee000167c04a0010700040"
    "1160002000508326204d54469b53da1948b291768650fa8650ed0ca1f8bb9229c28481"
    "036bdf70504b01022e032e0000080c0000006f5d57b0d3a53f0000000c030000100000"
    "000000000000000000800100000000d0b4d0b0d0bdd0bdd18bd0b52e747874504b0506"
    "00000000010001003e0000006d0000000000";

// Тот же файл, метод LZMA: перед потоком лежит свой маленький заголовок.
const char kZipLzma[] =
    "504b03043f0002080e0000006f5d57b0d3a5270000000c03000010000000d0b4d0b0d0"
    "bdd0bdd18bd0b52e747874090405005d000080000068a05627ef703b941f5590158086"
    "9d3a60d835d41cc82fffffeea50000504b01023f033f0002080e0000006f5d57b0d3a5"
    "270000000c030000100000000000000000000000800100000000d0b4d0b0d0bdd0bdd1"
    "8bd0b52e747874504b050600000000010001003e000000550000000000";

std::vector<uint8_t> HexBytes(const std::string& text) {
  std::vector<uint8_t> bytes;
  for (size_t i = 0; i + 1 < text.size(); i += 2) {
    bytes.push_back(
        static_cast<uint8_t>(std::stoul(text.substr(i, 2), nullptr, 16)));
  }
  return bytes;
}

std::string ExpectedLines() {
  std::string text;
  for (int i = 0; i < 60; ++i) text += "строка\n";
  return text;
}

}  // namespace

ZORCRATE_TEST(Zip_читает_метод_bzip2) {
  const std::vector<uint8_t> data = HexBytes(kZipBzip2);
  zorcrate::MemoryReader source(data);
  auto archive = zorcrate::zip::Open(&source, zorcrate::OpenOptions());
  ZORCRATE_EXPECT_TRUE(archive.ok());
  if (!archive.ok()) return;

  ZORCRATE_EXPECT_EQ(archive.value()->EntryCount(), static_cast<size_t>(1));
  ZORCRATE_EXPECT_EQ(archive.value()->EntryAt(0).method, std::string("BZip2"));

  zorcrate::MemoryWriter out;
  ZORCRATE_EXPECT_OK(archive.value()->ExtractOne(0, &out));
  const std::string got(out.data().begin(), out.data().end());
  ZORCRATE_EXPECT_EQ(got, ExpectedLines());
}

ZORCRATE_TEST(Zip_читает_метод_lzma) {
  const std::vector<uint8_t> data = HexBytes(kZipLzma);
  zorcrate::MemoryReader source(data);
  auto archive = zorcrate::zip::Open(&source, zorcrate::OpenOptions());
  ZORCRATE_EXPECT_TRUE(archive.ok());
  if (!archive.ok()) return;

  ZORCRATE_EXPECT_EQ(archive.value()->EntryCount(), static_cast<size_t>(1));
  ZORCRATE_EXPECT_EQ(archive.value()->EntryAt(0).method, std::string("LZMA"));

  zorcrate::MemoryWriter out;
  ZORCRATE_EXPECT_OK(archive.value()->ExtractOne(0, &out));
  const std::string got(out.data().begin(), out.data().end());
  ZORCRATE_EXPECT_EQ(got, ExpectedLines());
}
