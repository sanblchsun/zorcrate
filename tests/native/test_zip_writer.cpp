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

#include "zor/format/zip/zip_reader.h"
#include "zor/format/zip/zip_writer.h"
#include "zor/io/stream.h"

namespace {

// Читает архив из памяти и собирает содержимое по именам.
class ArchiveContents {
 public:
  explicit ArchiveContents(const std::vector<uint8_t>& bytes)
      : source_(bytes) {
    auto archive = zor::zip::Open(&source_, zor::OpenOptions());
    status_ = archive.status();
    if (!archive.ok()) return;
    reader_ = std::move(archive.value());

    for (size_t i = 0; i < reader_->EntryCount(); ++i) {
      const zor::Entry& entry = reader_->EntryAt(i);
      paths_.push_back(entry.path);

      if (!entry.has_content()) {
        contents_.emplace_back();
        continue;
      }
      zor::MemoryWriter out;
      const zor::Status result = reader_->ExtractOne(i, &out);
      if (!result.ok()) {
        status_ = result;
        contents_.emplace_back();
        continue;
      }
      contents_.emplace_back(out.data().begin(), out.data().end());
    }
  }

  const zor::Status& status() const { return status_; }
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

  const zor::Entry* EntryOf(const std::string& path) const {
    if (reader_ == nullptr) return nullptr;
    for (size_t i = 0; i < paths_.size(); ++i) {
      if (paths_[i] == path) return &reader_->EntryAt(i);
    }
    return nullptr;
  }

  const std::vector<std::string>& paths() const { return paths_; }

 private:
  zor::MemoryReader source_;
  zor::ArchiveReaderPtr reader_;
  zor::Status status_;
  std::vector<std::string> paths_;
  std::vector<std::string> contents_;
};

// Создаёт архив в памяти и отдаёт его байты.
class Builder {
 public:
  explicit Builder(const zor::zip::WriteOptions& options = {}) {
    auto writer = zor::zip::ZipWriter::Create(&sink_, options);
    status_ = writer.status();
    if (writer.ok()) writer_ = std::move(writer.value());
  }

  zor::zip::ZipWriter* writer() { return writer_.get(); }
  const zor::Status& status() const { return status_; }

  std::vector<uint8_t> FinishAndTake() {
    if (writer_ != nullptr) status_ = writer_->Finish();
    return sink_.TakeData();
  }

 private:
  zor::MemoryWriter sink_;
  std::unique_ptr<zor::zip::ZipWriter> writer_;
  zor::Status status_;
};

}  // namespace

ZOR_TEST(ZipWriter_круговая_проверка_простого_архива) {
  Builder builder;
  zor::zip::EntryRequest request;
  request.path = "hello.txt";

  const std::string content = "Привет, это содержимое файла";
  ZOR_EXPECT_OK(builder.writer()->AddFile(request, content.data(),
                                          content.size()));
  const auto bytes = builder.FinishAndTake();
  ZOR_EXPECT_OK(builder.status());

  ArchiveContents archive(bytes);
  ZOR_EXPECT_OK(archive.status());
  ZOR_EXPECT_EQ(archive.count(), size_t{1});
  ZOR_EXPECT_EQ(archive.ContentOf("hello.txt"), content);
}

ZOR_TEST(ZipWriter_сжимает_повторяющиеся_данные) {
  Builder builder;
  zor::zip::EntryRequest request;
  request.path = "repeat.bin";

  // Данные с высокой избыточностью: архив обязан выйти намного меньше.
  const std::string content(200000, 'A');
  ZOR_EXPECT_OK(builder.writer()->AddFile(request, content.data(),
                                          content.size()));
  const auto bytes = builder.FinishAndTake();

  ZOR_EXPECT_TRUE(bytes.size() < content.size() / 100);

  ArchiveContents archive(bytes);
  ZOR_EXPECT_OK(archive.status());
  ZOR_EXPECT_EQ(archive.ContentOf("repeat.bin"), content);
}

ZOR_TEST(ZipWriter_уровень_ноль_не_сжимает) {
  zor::zip::WriteOptions options;
  options.level = 0;

  Builder builder(options);
  zor::zip::EntryRequest request;
  request.path = "stored.bin";

  const std::string content(10000, 'B');
  ZOR_EXPECT_OK(builder.writer()->AddFile(request, content.data(),
                                          content.size()));
  const auto bytes = builder.FinishAndTake();

  // Без сжатия архив не меньше содержимого.
  ZOR_EXPECT_TRUE(bytes.size() >= content.size());

  ArchiveContents archive(bytes);
  ZOR_EXPECT_OK(archive.status());
  ZOR_EXPECT_EQ(archive.ContentOf("stored.bin"), content);

  const zor::Entry* entry = archive.EntryOf("stored.bin");
  ZOR_EXPECT_TRUE(entry != nullptr);
  if (entry != nullptr) ZOR_EXPECT_EQ(entry->method, std::string("Store"));
}

ZOR_TEST(ZipWriter_несжимаемые_данные_не_раздувает) {
  Builder builder;
  zor::zip::EntryRequest request;
  request.path = "noise.bin";

  // Псевдослучайные данные: сжать их нельзя, но и увеличивать заметно
  // нельзя — упаковщик обязан перейти на блоки без сжатия.
  std::string content(100000, '\0');
  uint32_t state = 12345;
  for (char& c : content) {
    state = state * 1103515245u + 12345u;
    c = static_cast<char>((state >> 16) & 0xFF);
  }

  ZOR_EXPECT_OK(builder.writer()->AddFile(request, content.data(),
                                          content.size()));
  const auto bytes = builder.FinishAndTake();

  // Накладные расходы не должны превышать процента.
  ZOR_EXPECT_TRUE(bytes.size() < content.size() + content.size() / 100 + 200);

  ArchiveContents archive(bytes);
  ZOR_EXPECT_OK(archive.status());
  ZOR_EXPECT_EQ(archive.ContentOf("noise.bin"), content);
}

ZOR_TEST(ZipWriter_пустой_файл) {
  Builder builder;
  zor::zip::EntryRequest request;
  request.path = "empty.txt";

  ZOR_EXPECT_OK(builder.writer()->AddFile(request, nullptr, 0));
  const auto bytes = builder.FinishAndTake();

  ArchiveContents archive(bytes);
  ZOR_EXPECT_OK(archive.status());
  ZOR_EXPECT_EQ(archive.count(), size_t{1});
  ZOR_EXPECT_EQ(archive.ContentOf("empty.txt"), std::string(""));
}

ZOR_TEST(ZipWriter_пустой_архив) {
  Builder builder;
  const auto bytes = builder.FinishAndTake();
  ZOR_EXPECT_OK(builder.status());

  // Архив без файлов — допустимый архив, а не ошибка.
  ArchiveContents archive(bytes);
  ZOR_EXPECT_OK(archive.status());
  ZOR_EXPECT_EQ(archive.count(), size_t{0});
}

ZOR_TEST(ZipWriter_каталоги) {
  Builder builder;
  zor::zip::EntryRequest directory;
  directory.path = "folder";
  directory.kind = zor::EntryKind::kDirectory;
  ZOR_EXPECT_OK(builder.writer()->AddDirectory(directory));

  zor::zip::EntryRequest file;
  file.path = "folder/inside.txt";
  const std::string content = "внутри";
  ZOR_EXPECT_OK(builder.writer()->AddFile(file, content.data(),
                                          content.size()));

  const auto bytes = builder.FinishAndTake();
  ArchiveContents archive(bytes);
  ZOR_EXPECT_OK(archive.status());
  ZOR_EXPECT_EQ(archive.count(), size_t{2});

  const zor::Entry* folder = archive.EntryOf("folder");
  ZOR_EXPECT_TRUE(folder != nullptr);
  if (folder != nullptr) ZOR_EXPECT_TRUE(folder->is_dir());
  ZOR_EXPECT_EQ(archive.ContentOf("folder/inside.txt"), content);
}

ZOR_TEST(ZipWriter_символическая_ссылка) {
  Builder builder;
  zor::zip::EntryRequest request;
  request.path = "link.txt";
  ZOR_EXPECT_OK(builder.writer()->AddSymlink(request, "target.txt"));

  const auto bytes = builder.FinishAndTake();
  ArchiveContents archive(bytes);
  ZOR_EXPECT_OK(archive.status());

  const zor::Entry* entry = archive.EntryOf("link.txt");
  ZOR_EXPECT_TRUE(entry != nullptr);
  if (entry != nullptr) {
    // Ссылка обязана остаться ссылкой, а не превратиться в обычный файл.
    ZOR_EXPECT_TRUE(entry->kind == zor::EntryKind::kSymlink);
  }
}

ZOR_TEST(ZipWriter_имена_на_разных_языках) {
  Builder builder;
  const std::vector<std::string> names = {
      "документы/отчёт 2026.docx",
      "文件/测试.txt",
      "ascii_plain.txt",
      "emoji 😀.bin",
  };

  for (const std::string& name : names) {
    zor::zip::EntryRequest request;
    request.path = name;
    const std::string content = "данные для " + name;
    ZOR_EXPECT_OK(builder.writer()->AddFile(request, content.data(),
                                            content.size()));
  }

  const auto bytes = builder.FinishAndTake();
  ArchiveContents archive(bytes);
  ZOR_EXPECT_OK(archive.status());
  ZOR_EXPECT_EQ(archive.count(), names.size());

  for (const std::string& name : names) {
    ZOR_EXPECT_TRUE(archive.Has(name));
    ZOR_EXPECT_EQ(archive.ContentOf(name), "данные для " + name);
  }
}

ZOR_TEST(ZipWriter_приводит_путь_к_допустимому_виду) {
  Builder builder;

  // Обратные слэши, ведущий слэш и повторные разделители недопустимы
  // в архиве и должны исправляться при записи.
  zor::zip::EntryRequest request;
  request.path = "/dir\\\\sub//file.txt";
  const std::string content = "x";
  ZOR_EXPECT_OK(builder.writer()->AddFile(request, content.data(),
                                          content.size()));

  const auto bytes = builder.FinishAndTake();
  ArchiveContents archive(bytes);
  ZOR_EXPECT_OK(archive.status());
  ZOR_EXPECT_TRUE(archive.Has("dir/sub/file.txt"));
}

ZOR_TEST(ZipWriter_сохраняет_время) {
  Builder builder;
  zor::zip::EntryRequest request;
  request.path = "dated.txt";

  zor::Timestamp stamp;
  stamp.unix_seconds = 1700000000;   // 2023-11-14 22:13:20 UTC
  request.modified = stamp;

  const std::string content = "x";
  ZOR_EXPECT_OK(builder.writer()->AddFile(request, content.data(),
                                          content.size()));

  const auto bytes = builder.FinishAndTake();
  ArchiveContents archive(bytes);
  ZOR_EXPECT_OK(archive.status());

  const zor::Entry* entry = archive.EntryOf("dated.txt");
  ZOR_EXPECT_TRUE(entry != nullptr);
  if (entry != nullptr && entry->modified) {
    // Время пишется и в метку DOS, и в дополнительное поле; читается поле,
    // поэтому значение восстанавливается точно, без округления до двух
    // секунд.
    ZOR_EXPECT_EQ(entry->modified->unix_seconds, int64_t{1700000000});
  }
}

ZOR_TEST(ZipWriter_сохраняет_права_POSIX) {
  Builder builder;
  zor::zip::EntryRequest request;
  request.path = "script.sh";
  request.unix_mode = 0100755u;   // обычный файл с правом запуска

  const std::string content = "#!/bin/sh\n";
  ZOR_EXPECT_OK(builder.writer()->AddFile(request, content.data(),
                                          content.size()));

  const auto bytes = builder.FinishAndTake();
  ArchiveContents archive(bytes);
  ZOR_EXPECT_OK(archive.status());

  const zor::Entry* entry = archive.EntryOf("script.sh");
  ZOR_EXPECT_TRUE(entry != nullptr);
  if (entry != nullptr && entry->unix_mode) {
    // Право запуска нельзя терять: иначе распакованный скрипт не запустится.
    ZOR_EXPECT_EQ(*entry->unix_mode & 0777u, 0755u);
  }
}

ZOR_TEST(ZipWriter_комментарий_архива) {
  zor::zip::WriteOptions options;
  options.comment = "Комментарий к архиву на русском";

  Builder builder(options);
  zor::zip::EntryRequest request;
  request.path = "file.txt";
  const std::string content = "x";
  ZOR_EXPECT_OK(builder.writer()->AddFile(request, content.data(),
                                          content.size()));

  const auto bytes = builder.FinishAndTake();

  zor::MemoryReader source(bytes);
  auto archive = zor::zip::Open(&source, zor::OpenOptions());
  ZOR_EXPECT_TRUE(archive.ok());
  if (archive.ok()) {
    ZOR_EXPECT_EQ(archive.value()->info().comment, options.comment);
  }
}

ZOR_TEST(ZipWriter_комментарий_элемента) {
  Builder builder;
  zor::zip::EntryRequest request;
  request.path = "file.txt";
  request.comment = "пояснение к файлу";
  const std::string content = "x";
  ZOR_EXPECT_OK(builder.writer()->AddFile(request, content.data(),
                                          content.size()));

  const auto bytes = builder.FinishAndTake();
  ArchiveContents archive(bytes);
  ZOR_EXPECT_OK(archive.status());

  const zor::Entry* entry = archive.EntryOf("file.txt");
  ZOR_EXPECT_TRUE(entry != nullptr);
  if (entry != nullptr) {
    ZOR_EXPECT_EQ(entry->comment, std::string("пояснение к файлу"));
  }
}

ZOR_TEST(ZipWriter_много_элементов) {
  Builder builder;
  constexpr size_t kCount = 500;

  for (size_t i = 0; i < kCount; ++i) {
    zor::zip::EntryRequest request;
    request.path = "file" + std::to_string(i) + ".txt";
    const std::string content = "содержимое " + std::to_string(i);
    ZOR_EXPECT_OK(builder.writer()->AddFile(request, content.data(),
                                            content.size()));
  }

  const auto bytes = builder.FinishAndTake();
  ArchiveContents archive(bytes);
  ZOR_EXPECT_OK(archive.status());
  ZOR_EXPECT_EQ(archive.count(), kCount);

  // Выборочно проверяем содержимое: смещения в оглавлении должны вести
  // к правильным данным.
  ZOR_EXPECT_EQ(archive.ContentOf("file0.txt"), std::string("содержимое 0"));
  ZOR_EXPECT_EQ(archive.ContentOf("file250.txt"),
                std::string("содержимое 250"));
  ZOR_EXPECT_EQ(archive.ContentOf("file499.txt"),
                std::string("содержимое 499"));
}

ZOR_TEST(ZipWriter_принудительный_ZIP64) {
  zor::zip::WriteOptions options;
  options.force_zip64 = true;

  Builder builder(options);
  zor::zip::EntryRequest request;
  request.path = "zip64.txt";
  const std::string content = "данные в архиве ZIP64";
  ZOR_EXPECT_OK(builder.writer()->AddFile(request, content.data(),
                                          content.size()));

  const auto bytes = builder.FinishAndTake();
  ArchiveContents archive(bytes);
  ZOR_EXPECT_OK(archive.status());
  ZOR_EXPECT_EQ(archive.ContentOf("zip64.txt"), content);
}

ZOR_TEST(ZipWriter_данные_разных_размеров) {
  // Размеры вокруг границ буферов и окна сжатия.
  for (const size_t size : {size_t{1}, size_t{2}, size_t{3}, size_t{258},
                            size_t{32767}, size_t{32768}, size_t{32769},
                            size_t{65536}, size_t{100000}}) {
    Builder builder;
    zor::zip::EntryRequest request;
    request.path = "data.bin";

    std::string content(size, '\0');
    uint32_t state = static_cast<uint32_t>(size);
    for (char& c : content) {
      state = state * 1103515245u + 12345u;
      c = static_cast<char>((state >> 16) & 0xFF);
    }

    ZOR_EXPECT_OK(builder.writer()->AddFile(request, content.data(),
                                            content.size()));
    const auto bytes = builder.FinishAndTake();

    ArchiveContents archive(bytes);
    ZOR_EXPECT_OK(archive.status());
    ZOR_EXPECT_EQ(archive.ContentOf("data.bin").size(), size);
    ZOR_EXPECT_TRUE(archive.ContentOf("data.bin") == content);
  }
}

ZOR_TEST(ZipWriter_уровень_вне_диапазона_отвергается) {
  zor::MemoryWriter sink;
  zor::zip::WriteOptions options;
  options.level = 15;

  auto writer = zor::zip::ZipWriter::Create(&sink, options);
  ZOR_EXPECT_ERROR(writer.status(), zor::Error::kInvalidArgument);
}

ZOR_TEST(ZipWriter_пустое_имя_отвергается) {
  Builder builder;
  zor::zip::EntryRequest request;
  request.path = "///";   // после приведения ничего не остаётся

  const std::string content = "x";
  ZOR_EXPECT_ERROR(
      builder.writer()->AddFile(request, content.data(), content.size()),
      zor::Error::kInvalidArgument);
}

ZOR_TEST(ZipWriter_после_завершения_не_принимает_элементы) {
  Builder builder;
  zor::zip::EntryRequest request;
  request.path = "file.txt";
  const std::string content = "x";
  ZOR_EXPECT_OK(builder.writer()->AddFile(request, content.data(),
                                          content.size()));
  ZOR_EXPECT_OK(builder.writer()->Finish());

  ZOR_EXPECT_ERROR(
      builder.writer()->AddFile(request, content.data(), content.size()),
      zor::Error::kInvalidArgument);
}

ZOR_TEST(ZipWriter_разные_уровни_для_разных_элементов) {
  Builder builder;

  // Уже сжатые файлы незачем сжимать повторно: уровень задаётся отдельно.
  zor::zip::EntryRequest compressed;
  compressed.path = "text.txt";
  compressed.level = 9;
  const std::string text(50000, 'T');
  ZOR_EXPECT_OK(builder.writer()->AddFile(compressed, text.data(),
                                          text.size()));

  zor::zip::EntryRequest stored;
  stored.path = "already.jpg";
  stored.level = 0;
  const std::string binary(5000, 'J');
  ZOR_EXPECT_OK(builder.writer()->AddFile(stored, binary.data(),
                                          binary.size()));

  const auto bytes = builder.FinishAndTake();
  ArchiveContents archive(bytes);
  ZOR_EXPECT_OK(archive.status());

  ZOR_EXPECT_EQ(archive.ContentOf("text.txt"), text);
  ZOR_EXPECT_EQ(archive.ContentOf("already.jpg"), binary);

  const zor::Entry* stored_entry = archive.EntryOf("already.jpg");
  ZOR_EXPECT_TRUE(stored_entry != nullptr);
  if (stored_entry != nullptr) {
    ZOR_EXPECT_EQ(stored_entry->method, std::string("Store"));
  }
}
