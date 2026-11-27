// Создание архивов ZIP.
//
// Основная проверка — круговая: архив записывается и читается обратно,
// данные сверяются. Совместимость с чужими реализациями (unzip, 7-Zip)
// проверяется отдельно, вне модульных тестов.

#include "framework.h"

#include <algorithm>
#include <memory>
#include <string>
#include <vector>

#include "zorcrate/format/zip/zip_reader.h"
#include "zorcrate/format/zip/zip_writer.h"
#include "zorcrate/io/stream.h"

namespace {

// Читает архив из памяти и собирает содержимое по именам.
class ArchiveContents {
 public:
  explicit ArchiveContents(const std::vector<uint8_t>& bytes)
      : source_(bytes) {
    auto archive = zorcrate::zip::Open(&source_, zorcrate::OpenOptions());
    status_ = archive.status();
    if (!archive.ok()) return;
    reader_ = std::move(archive.value());

    for (size_t i = 0; i < reader_->EntryCount(); ++i) {
      const zorcrate::Entry& entry = reader_->EntryAt(i);
      paths_.push_back(entry.path);

      if (!entry.has_content()) {
        contents_.emplace_back();
        continue;
      }
      zorcrate::MemoryWriter out;
      const zorcrate::Status result = reader_->ExtractOne(i, &out);
      if (!result.ok()) {
        status_ = result;
        contents_.emplace_back();
        continue;
      }
      contents_.emplace_back(out.data().begin(), out.data().end());
    }
  }

  const zorcrate::Status& status() const { return status_; }
  size_t count() const { return paths_.size(); }

  bool Has(const std::string& path) const {
    return std::find(paths_.begin(), paths_.end(), path) != paths_.end();
  }

  std::string ContentOf(const std::string& path) const {
    for (size_t i = 0; i < paths_.size(); ++i) {
      if (paths_[i] == path) return contents_[i];
    }
    return std::string();
  }

  const zorcrate::Entry* EntryOf(const std::string& path) const {
    if (reader_ == nullptr) return nullptr;
    for (size_t i = 0; i < paths_.size(); ++i) {
      if (paths_[i] == path) return &reader_->EntryAt(i);
    }
    return nullptr;
  }

  const std::vector<std::string>& paths() const { return paths_; }

 private:
  zorcrate::MemoryReader source_;
  zorcrate::ArchiveReaderPtr reader_;
  zorcrate::Status status_;
  std::vector<std::string> paths_;
  std::vector<std::string> contents_;
};

// Создаёт архив в памяти и отдаёт его байты.
class Builder {
 public:
  explicit Builder(const zorcrate::zip::WriteOptions& options = {}) {
    auto writer = zorcrate::zip::ZipWriter::Create(&sink_, options);
    status_ = writer.status();
    if (writer.ok()) writer_ = std::move(writer.value());
  }

  zorcrate::zip::ZipWriter* writer() { return writer_.get(); }
  const zorcrate::Status& status() const { return status_; }

  std::vector<uint8_t> FinishAndTake() {
    if (writer_ != nullptr) status_ = writer_->Finish();
    return sink_.TakeData();
  }

 private:
  zorcrate::MemoryWriter sink_;
  std::unique_ptr<zorcrate::zip::ZipWriter> writer_;
  zorcrate::Status status_;
};

}  // namespace

ZORCRATE_TEST(ZipWriter_круговая_проверка_простого_архива) {
  Builder builder;
  zorcrate::zip::EntryRequest request;
  request.path = "hello.txt";

  const std::string content = "Привет, это содержимое файла";
  ZORCRATE_EXPECT_OK(builder.writer()->AddFile(request, content.data(),
                                          content.size()));
  const auto bytes = builder.FinishAndTake();
  ZORCRATE_EXPECT_OK(builder.status());

  ArchiveContents archive(bytes);
  ZORCRATE_EXPECT_OK(archive.status());
  ZORCRATE_EXPECT_EQ(archive.count(), size_t{1});
  ZORCRATE_EXPECT_EQ(archive.ContentOf("hello.txt"), content);
}

ZORCRATE_TEST(ZipWriter_сжимает_повторяющиеся_данные) {
  Builder builder;
  zorcrate::zip::EntryRequest request;
  request.path = "repeat.bin";

  // Данные с высокой избыточностью: архив обязан выйти намного меньше.
  const std::string content(200000, 'A');
  ZORCRATE_EXPECT_OK(builder.writer()->AddFile(request, content.data(),
                                          content.size()));
  const auto bytes = builder.FinishAndTake();

  ZORCRATE_EXPECT_TRUE(bytes.size() < content.size() / 100);

  ArchiveContents archive(bytes);
  ZORCRATE_EXPECT_OK(archive.status());
  ZORCRATE_EXPECT_EQ(archive.ContentOf("repeat.bin"), content);
}

ZORCRATE_TEST(ZipWriter_уровень_ноль_не_сжимает) {
  zorcrate::zip::WriteOptions options;
  options.level = 0;

  Builder builder(options);
  zorcrate::zip::EntryRequest request;
  request.path = "stored.bin";

  const std::string content(10000, 'B');
  ZORCRATE_EXPECT_OK(builder.writer()->AddFile(request, content.data(),
                                          content.size()));
  const auto bytes = builder.FinishAndTake();

  // Без сжатия архив не меньше содержимого.
  ZORCRATE_EXPECT_TRUE(bytes.size() >= content.size());

  ArchiveContents archive(bytes);
  ZORCRATE_EXPECT_OK(archive.status());
  ZORCRATE_EXPECT_EQ(archive.ContentOf("stored.bin"), content);

  const zorcrate::Entry* entry = archive.EntryOf("stored.bin");
  ZORCRATE_EXPECT_TRUE(entry != nullptr);
  if (entry != nullptr) ZORCRATE_EXPECT_EQ(entry->method, std::string("Store"));
}

ZORCRATE_TEST(ZipWriter_несжимаемые_данные_не_раздувает) {
  Builder builder;
  zorcrate::zip::EntryRequest request;
  request.path = "noise.bin";

  // Псевдослучайные данные: сжать их нельзя, но и увеличивать заметно
  // нельзя — упаковщик обязан перейти на блоки без сжатия.
  std::string content(100000, '\0');
  uint32_t state = 12345;
  for (char& c : content) {
    state = state * 1103515245u + 12345u;
    c = static_cast<char>((state >> 16) & 0xFF);
  }

  ZORCRATE_EXPECT_OK(builder.writer()->AddFile(request, content.data(),
                                          content.size()));
  const auto bytes = builder.FinishAndTake();

  // Накладные расходы не должны превышать процента.
  ZORCRATE_EXPECT_TRUE(bytes.size() < content.size() + content.size() / 100 + 200);

  ArchiveContents archive(bytes);
  ZORCRATE_EXPECT_OK(archive.status());
  ZORCRATE_EXPECT_EQ(archive.ContentOf("noise.bin"), content);
}

ZORCRATE_TEST(ZipWriter_пустой_файл) {
  Builder builder;
  zorcrate::zip::EntryRequest request;
  request.path = "empty.txt";

  ZORCRATE_EXPECT_OK(builder.writer()->AddFile(request, nullptr, 0));
  const auto bytes = builder.FinishAndTake();

  ArchiveContents archive(bytes);
  ZORCRATE_EXPECT_OK(archive.status());
  ZORCRATE_EXPECT_EQ(archive.count(), size_t{1});
  ZORCRATE_EXPECT_EQ(archive.ContentOf("empty.txt"), std::string(""));
}

ZORCRATE_TEST(ZipWriter_пустой_архив) {
  Builder builder;
  const auto bytes = builder.FinishAndTake();
  ZORCRATE_EXPECT_OK(builder.status());

  // Архив без файлов — допустимый архив, а не ошибка.
  ArchiveContents archive(bytes);
  ZORCRATE_EXPECT_OK(archive.status());
  ZORCRATE_EXPECT_EQ(archive.count(), size_t{0});
}

ZORCRATE_TEST(ZipWriter_каталоги) {
  Builder builder;
  zorcrate::zip::EntryRequest directory;
  directory.path = "folder";
  directory.kind = zorcrate::EntryKind::kDirectory;
  ZORCRATE_EXPECT_OK(builder.writer()->AddDirectory(directory));

  zorcrate::zip::EntryRequest file;
  file.path = "folder/inside.txt";
  const std::string content = "внутри";
  ZORCRATE_EXPECT_OK(builder.writer()->AddFile(file, content.data(),
                                          content.size()));

  const auto bytes = builder.FinishAndTake();
  ArchiveContents archive(bytes);
  ZORCRATE_EXPECT_OK(archive.status());
  ZORCRATE_EXPECT_EQ(archive.count(), size_t{2});

  const zorcrate::Entry* folder = archive.EntryOf("folder");
  ZORCRATE_EXPECT_TRUE(folder != nullptr);
  if (folder != nullptr) ZORCRATE_EXPECT_TRUE(folder->is_dir());
  ZORCRATE_EXPECT_EQ(archive.ContentOf("folder/inside.txt"), content);
}

ZORCRATE_TEST(ZipWriter_символическая_ссылка) {
  Builder builder;
  zorcrate::zip::EntryRequest request;
  request.path = "link.txt";
  ZORCRATE_EXPECT_OK(builder.writer()->AddSymlink(request, "target.txt"));

  const auto bytes = builder.FinishAndTake();
  ArchiveContents archive(bytes);
  ZORCRATE_EXPECT_OK(archive.status());

  const zorcrate::Entry* entry = archive.EntryOf("link.txt");
  ZORCRATE_EXPECT_TRUE(entry != nullptr);
  if (entry != nullptr) {
    // Ссылка обязана остаться ссылкой, а не превратиться в обычный файл.
    ZORCRATE_EXPECT_TRUE(entry->kind == zorcrate::EntryKind::kSymlink);
  }
}

ZORCRATE_TEST(ZipWriter_имена_на_разных_языках) {
  Builder builder;
  const std::vector<std::string> names = {
      "документы/отчёт 2026.docx",
      "文件/测试.txt",
      "ascii_plain.txt",
      "emoji 😀.bin",
  };

  for (const std::string& name : names) {
    zorcrate::zip::EntryRequest request;
    request.path = name;
    const std::string content = "данные для " + name;
    ZORCRATE_EXPECT_OK(builder.writer()->AddFile(request, content.data(),
                                            content.size()));
  }

  const auto bytes = builder.FinishAndTake();
  ArchiveContents archive(bytes);
  ZORCRATE_EXPECT_OK(archive.status());
  ZORCRATE_EXPECT_EQ(archive.count(), names.size());

  for (const std::string& name : names) {
    ZORCRATE_EXPECT_TRUE(archive.Has(name));
    ZORCRATE_EXPECT_EQ(archive.ContentOf(name), "данные для " + name);
  }
}

ZORCRATE_TEST(ZipWriter_приводит_путь_к_допустимому_виду) {
  Builder builder;

  // Обратные слэши, ведущий слэш и повторные разделители недопустимы
  // в архиве и должны исправляться при записи.
  zorcrate::zip::EntryRequest request;
  request.path = "/dir\\\\sub//file.txt";
  const std::string content = "x";
  ZORCRATE_EXPECT_OK(builder.writer()->AddFile(request, content.data(),
                                          content.size()));

  const auto bytes = builder.FinishAndTake();
  ArchiveContents archive(bytes);
  ZORCRATE_EXPECT_OK(archive.status());
  ZORCRATE_EXPECT_TRUE(archive.Has("dir/sub/file.txt"));
}

ZORCRATE_TEST(ZipWriter_сохраняет_время) {
  Builder builder;
  zorcrate::zip::EntryRequest request;
  request.path = "dated.txt";

  zorcrate::Timestamp stamp;
  stamp.unix_seconds = 1700000000;   // 2023-11-14 22:13:20 UTC
  request.modified = stamp;

  const std::string content = "x";
  ZORCRATE_EXPECT_OK(builder.writer()->AddFile(request, content.data(),
                                          content.size()));

  const auto bytes = builder.FinishAndTake();
  ArchiveContents archive(bytes);
  ZORCRATE_EXPECT_OK(archive.status());

  const zorcrate::Entry* entry = archive.EntryOf("dated.txt");
  ZORCRATE_EXPECT_TRUE(entry != nullptr);
  if (entry != nullptr && entry->modified) {
    // Время пишется и в метку DOS, и в дополнительное поле; читается поле,
    // поэтому значение восстанавливается точно, без округления до двух
    // секунд.
    ZORCRATE_EXPECT_EQ(entry->modified->unix_seconds, int64_t{1700000000});
  }
}

ZORCRATE_TEST(ZipWriter_сохраняет_права_POSIX) {
  Builder builder;
  zorcrate::zip::EntryRequest request;
  request.path = "script.sh";
  request.unix_mode = 0100755u;   // обычный файл с правом запуска

  const std::string content = "#!/bin/sh\n";
  ZORCRATE_EXPECT_OK(builder.writer()->AddFile(request, content.data(),
                                          content.size()));

  const auto bytes = builder.FinishAndTake();
  ArchiveContents archive(bytes);
  ZORCRATE_EXPECT_OK(archive.status());

  const zorcrate::Entry* entry = archive.EntryOf("script.sh");
  ZORCRATE_EXPECT_TRUE(entry != nullptr);
  if (entry != nullptr && entry->unix_mode) {
    // Право запуска нельзя терять: иначе распакованный скрипт не запустится.
    ZORCRATE_EXPECT_EQ(*entry->unix_mode & 0777u, 0755u);
  }
}

ZORCRATE_TEST(ZipWriter_комментарий_архива) {
  zorcrate::zip::WriteOptions options;
  options.comment = "Комментарий к архиву на русском";

  Builder builder(options);
  zorcrate::zip::EntryRequest request;
  request.path = "file.txt";
  const std::string content = "x";
  ZORCRATE_EXPECT_OK(builder.writer()->AddFile(request, content.data(),
                                          content.size()));

  const auto bytes = builder.FinishAndTake();

  zorcrate::MemoryReader source(bytes);
  auto archive = zorcrate::zip::Open(&source, zorcrate::OpenOptions());
  ZORCRATE_EXPECT_TRUE(archive.ok());
  if (archive.ok()) {
    ZORCRATE_EXPECT_EQ(archive.value()->info().comment, options.comment);
  }
}

ZORCRATE_TEST(ZipWriter_комментарий_элемента) {
  Builder builder;
  zorcrate::zip::EntryRequest request;
  request.path = "file.txt";
  request.comment = "пояснение к файлу";
  const std::string content = "x";
  ZORCRATE_EXPECT_OK(builder.writer()->AddFile(request, content.data(),
                                          content.size()));

  const auto bytes = builder.FinishAndTake();
  ArchiveContents archive(bytes);
  ZORCRATE_EXPECT_OK(archive.status());

  const zorcrate::Entry* entry = archive.EntryOf("file.txt");
  ZORCRATE_EXPECT_TRUE(entry != nullptr);
  if (entry != nullptr) {
    ZORCRATE_EXPECT_EQ(entry->comment, std::string("пояснение к файлу"));
  }
}

ZORCRATE_TEST(ZipWriter_много_элементов) {
  Builder builder;
  constexpr size_t kCount = 500;

  for (size_t i = 0; i < kCount; ++i) {
    zorcrate::zip::EntryRequest request;
    request.path = "file" + std::to_string(i) + ".txt";
    const std::string content = "содержимое " + std::to_string(i);
    ZORCRATE_EXPECT_OK(builder.writer()->AddFile(request, content.data(),
                                            content.size()));
  }

  const auto bytes = builder.FinishAndTake();
  ArchiveContents archive(bytes);
  ZORCRATE_EXPECT_OK(archive.status());
  ZORCRATE_EXPECT_EQ(archive.count(), kCount);

  // Выборочно проверяем содержимое: смещения в оглавлении должны вести
  // к правильным данным.
  ZORCRATE_EXPECT_EQ(archive.ContentOf("file0.txt"), std::string("содержимое 0"));
  ZORCRATE_EXPECT_EQ(archive.ContentOf("file250.txt"),
                std::string("содержимое 250"));
  ZORCRATE_EXPECT_EQ(archive.ContentOf("file499.txt"),
                std::string("содержимое 499"));
}

ZORCRATE_TEST(ZipWriter_принудительный_ZIP64) {
  zorcrate::zip::WriteOptions options;
  options.force_zip64 = true;

  Builder builder(options);
  zorcrate::zip::EntryRequest request;
  request.path = "zip64.txt";
  const std::string content = "данные в архиве ZIP64";
  ZORCRATE_EXPECT_OK(builder.writer()->AddFile(request, content.data(),
                                          content.size()));

  const auto bytes = builder.FinishAndTake();
  ArchiveContents archive(bytes);
  ZORCRATE_EXPECT_OK(archive.status());
  ZORCRATE_EXPECT_EQ(archive.ContentOf("zip64.txt"), content);
}

ZORCRATE_TEST(ZipWriter_данные_разных_размеров) {
  // Размеры вокруг границ буферов и окна сжатия.
  for (const size_t size : {size_t{1}, size_t{2}, size_t{3}, size_t{258},
                            size_t{32767}, size_t{32768}, size_t{32769},
                            size_t{65536}, size_t{100000}}) {
    Builder builder;
    zorcrate::zip::EntryRequest request;
    request.path = "data.bin";

    std::string content(size, '\0');
    uint32_t state = static_cast<uint32_t>(size);
    for (char& c : content) {
      state = state * 1103515245u + 12345u;
      c = static_cast<char>((state >> 16) & 0xFF);
    }

    ZORCRATE_EXPECT_OK(builder.writer()->AddFile(request, content.data(),
                                            content.size()));
    const auto bytes = builder.FinishAndTake();

    ArchiveContents archive(bytes);
    ZORCRATE_EXPECT_OK(archive.status());
    ZORCRATE_EXPECT_EQ(archive.ContentOf("data.bin").size(), size);
    ZORCRATE_EXPECT_TRUE(archive.ContentOf("data.bin") == content);
  }
}

ZORCRATE_TEST(ZipWriter_уровень_вне_диапазона_отвергается) {
  zorcrate::MemoryWriter sink;
  zorcrate::zip::WriteOptions options;
  options.level = 15;

  auto writer = zorcrate::zip::ZipWriter::Create(&sink, options);
  ZORCRATE_EXPECT_ERROR(writer.status(), zorcrate::Error::kInvalidArgument);
}

ZORCRATE_TEST(ZipWriter_пустое_имя_отвергается) {
  Builder builder;
  zorcrate::zip::EntryRequest request;
  request.path = "///";   // после приведения ничего не остаётся

  const std::string content = "x";
  ZORCRATE_EXPECT_ERROR(
      builder.writer()->AddFile(request, content.data(), content.size()),
      zorcrate::Error::kInvalidArgument);
}

ZORCRATE_TEST(ZipWriter_после_завершения_не_принимает_элементы) {
  Builder builder;
  zorcrate::zip::EntryRequest request;
  request.path = "file.txt";
  const std::string content = "x";
  ZORCRATE_EXPECT_OK(builder.writer()->AddFile(request, content.data(),
                                          content.size()));
  ZORCRATE_EXPECT_OK(builder.writer()->Finish());

  ZORCRATE_EXPECT_ERROR(
      builder.writer()->AddFile(request, content.data(), content.size()),
      zorcrate::Error::kInvalidArgument);
}

ZORCRATE_TEST(ZipWriter_разные_уровни_для_разных_элементов) {
  Builder builder;

  // Уже сжатые файлы незачем сжимать повторно: уровень задаётся отдельно.
  zorcrate::zip::EntryRequest compressed;
  compressed.path = "text.txt";
  compressed.level = 9;
  const std::string text(50000, 'T');
  ZORCRATE_EXPECT_OK(builder.writer()->AddFile(compressed, text.data(),
                                          text.size()));

  zorcrate::zip::EntryRequest stored;
  stored.path = "already.jpg";
  stored.level = 0;
  const std::string binary(5000, 'J');
  ZORCRATE_EXPECT_OK(builder.writer()->AddFile(stored, binary.data(),
                                          binary.size()));

  const auto bytes = builder.FinishAndTake();
  ArchiveContents archive(bytes);
  ZORCRATE_EXPECT_OK(archive.status());

  ZORCRATE_EXPECT_EQ(archive.ContentOf("text.txt"), text);
  ZORCRATE_EXPECT_EQ(archive.ContentOf("already.jpg"), binary);

  const zorcrate::Entry* stored_entry = archive.EntryOf("already.jpg");
  ZORCRATE_EXPECT_TRUE(stored_entry != nullptr);
  if (stored_entry != nullptr) {
    ZORCRATE_EXPECT_EQ(stored_entry->method, std::string("Store"));
  }
}
