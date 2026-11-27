#include "zip_writer.h"

#include <algorithm>
#include <cstring>
#include <vector>

#include "zorcrate/archive/dos_time.h"
#include "zorcrate/codec/crc32.h"
#include "zorcrate/codec/deflate.h"
#include "zip_crypto.h"
#include "zip_format.h"

namespace zorcrate::zip {
namespace {

// Размер порции при чтении и записи. Крупнее — меньше обращений к системе
// на больших файлах; мельче не даёт выигрыша, а памяти занимает столько же
// на каждый поток.
constexpr size_t kIoBufferSize = 1024 * 1024;

// Запись оглавления, собираемая по ходу добавления элементов.
struct DirectoryEntry {
  std::string path;
  std::string comment;
  uint64_t local_offset = 0;
  uint64_t compressed_size = 0;
  uint64_t uncompressed_size = 0;
  uint32_t crc32 = 0;
  uint16_t method = method::kStore;
  uint16_t flags = 0;
  uint16_t dos_time = 0;
  uint16_t dos_date = 0;
  uint32_t external_attributes = 0;
  uint8_t host_system = host_system::kUnix;
  bool needs_zip64 = false;
  // Время UTC для дополнительного поля: метка DOS хранит его без зоны и
  // с точностью две секунды.
  std::optional<int64_t> unix_time;

  // Шифрование: настоящий метод сжатия уходит в дополнительное поле,
  // а в поле метода записывается метка.
  bool encrypted = false;
  AesStrength aes_strength = AesStrength::kAes256;
  uint16_t real_method = method::kStore;
};

// Приводит путь к виду, допустимому в архиве.
std::string NormalizeArchivePath(const std::string& path, bool is_directory) {
  std::string result = path;

  // Формат предписывает прямой слэш.
  std::replace(result.begin(), result.end(), '\\', '/');

  // Ведущие слэши делают путь абсолютным — в архиве так не пишут.
  size_t start = 0;
  while (start < result.size() && result[start] == '/') ++start;
  result.erase(0, start);

  // Повторные разделители ни к чему.
  std::string compact;
  compact.reserve(result.size());
  bool previous_was_slash = false;
  for (const char c : result) {
    if (c == '/' && previous_was_slash) continue;
    compact.push_back(c);
    previous_was_slash = c == '/';
  }

  // Каталог обозначается завершающим слэшем, файл — нет.
  while (!compact.empty() && compact.back() == '/') compact.pop_back();
  if (is_directory && !compact.empty()) compact.push_back('/');
  return compact;
}

// Поле с временем UTC (0x5455): метка DOS не содержит часового пояса,
// поэтому без этого поля время при распаковке в другом поясе сдвинется.
std::string BuildTimeExtraField(int64_t unix_time) {
  std::string field(9, '\0');
  WriteLe16(reinterpret_cast<uint8_t*>(&field[0]), extra::kUnixExtendedTime);
  WriteLe16(reinterpret_cast<uint8_t*>(&field[2]), 5);
  field[4] = '\x01';   // присутствует только время изменения
  WriteLe32(reinterpret_cast<uint8_t*>(&field[5]),
            static_cast<uint32_t>(unix_time));
  return field;
}

// Поле ZIP64 с размерами: применяется, когда они не вмещаются в 32 бита.
std::string BuildZip64ExtraField(uint64_t uncompressed, uint64_t compressed) {
  std::string field(20, '\0');
  WriteLe16(reinterpret_cast<uint8_t*>(&field[0]), extra::kZip64);
  WriteLe16(reinterpret_cast<uint8_t*>(&field[2]), 16);
  WriteLe64(reinterpret_cast<uint8_t*>(&field[4]), uncompressed);
  WriteLe64(reinterpret_cast<uint8_t*>(&field[12]), compressed);
  return field;
}

// Поле с параметрами шифрования WinZip (0x9901).
std::string BuildAesExtraField(AesStrength strength, uint16_t real_method) {
  std::string field(11, '\0');
  WriteLe16(reinterpret_cast<uint8_t*>(&field[0]), extra::kAes);
  WriteLe16(reinterpret_cast<uint8_t*>(&field[2]), 7);
  // Версия 2 означает, что контрольная сумма может быть нулевой: её роль
  // выполняет код целостности.
  WriteLe16(reinterpret_cast<uint8_t*>(&field[4]), 2);
  field[6] = 'A';
  field[7] = 'E';
  field[8] = static_cast<char>(strength);
  WriteLe16(reinterpret_cast<uint8_t*>(&field[9]), real_method);
  return field;
}

// Сжат ли файл уже по своему устройству.
//
// Видео, фотографии, музыка и готовые архивы сжаты собственными способами,
// заметно более сильными, чем deflate. Повторное сжатие даёт считанные
// проценты, зато тратит время и нагружает процессор — на медленном диске
// это прямо увеличивает время работы.
//
// Расширение — признак ненадёжный, но здесь он и не решает: при сомнении
// данные всё равно пробуются на сжимаемость.
bool LooksAlreadyCompressed(const std::string& path) {
  const size_t dot = path.find_last_of('.');
  if (dot == std::string::npos) return false;

  std::string extension = path.substr(dot + 1);
  for (char& c : extension) {
    if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
  }

  static const char* const kCompressed[] = {
      // Видео
      "mp4", "mkv", "avi", "mov", "wmv", "flv", "webm", "m4v", "mpg", "mpeg",
      "3gp", "ts", "vob",
      // Изображения
      "jpg", "jpeg", "png", "gif", "webp", "heic", "heif", "avif", "jxl",
      // Звук
      "mp3", "aac", "ogg", "opus", "flac", "m4a", "wma", "ape",
      // Архивы и образы
      "zip", "7z", "rar", "gz", "bz2", "xz", "zst", "lz4", "cab", "arj",
      "lzh", "iso", "dmg", "apk", "jar", "war", "whl", "crx", "xpi",
      "docx", "xlsx", "pptx", "odt", "ods", "odp", "epub",
  };

  for (const char* known : kCompressed) {
    if (extension == known) return true;
  }
  return false;
}

// Содержит ли строка байты вне ASCII: от этого зависит признак UTF-8.
bool HasNonAsciiBytes(const std::string& text) {
  return std::any_of(text.begin(), text.end(), [](char c) {
    return static_cast<uint8_t>(c) >= 0x80;
  });
}

}  // namespace

// --------------------------------------------------------------------------

class ZipWriter::Impl {
 public:
  Impl(SeekableWriter* output, const WriteOptions& options)
      : output_(output), options_(options) {}

  Status AddEntry(const EntryRequest& request, Reader* content,
                  const void* inline_data, size_t inline_size,
                  bool is_directory);
  Status Finish();

  size_t entry_count() const { return entries_.size(); }

 private:
  Status WriteLocalHeader(const DirectoryEntry& entry,
                          const std::string& extra_field);
  Status RewriteLocalHeader(const DirectoryEntry& entry);
  Status WriteCentralDirectory();

  // Поток, который попутно считает контрольную сумму и объём.
  class CountingWriter : public Writer {
   public:
    explicit CountingWriter(Writer* target) : target_(target) {}

    Status Write(const void* buffer, size_t size) override {
      written_ += size;
      return target_->Write(buffer, size);
    }

    uint64_t written() const { return written_; }

   private:
    Writer* target_;
    uint64_t written_ = 0;
  };

  SeekableWriter* output_;
  WriteOptions options_;
  std::vector<DirectoryEntry> entries_;
  bool finished_ = false;
};

Status ZipWriter::Impl::WriteLocalHeader(const DirectoryEntry& entry,
                                        const std::string& extra_field) {
  std::vector<uint8_t> header(kLocalHeaderSize);
  WriteLe32(&header[0], kLocalHeaderSignature);
  // Версия, необходимая для распаковки: 4.5 при ZIP64, иначе 2.0.
  WriteLe16(&header[4], entry.needs_zip64 ? 45 : 20);
  WriteLe16(&header[6], entry.flags);
  WriteLe16(&header[8], entry.method);
  WriteLe16(&header[10], entry.dos_time);
  WriteLe16(&header[12], entry.dos_date);
  // Размеры и сумма пока неизвестны: заголовок будет переписан.
  WriteLe32(&header[14], entry.crc32);
  WriteLe32(&header[18], entry.needs_zip64
                             ? kUint32Max
                             : static_cast<uint32_t>(entry.compressed_size));
  WriteLe32(&header[22], entry.needs_zip64
                             ? kUint32Max
                             : static_cast<uint32_t>(entry.uncompressed_size));
  WriteLe16(&header[26], static_cast<uint16_t>(entry.path.size()));
  WriteLe16(&header[28], static_cast<uint16_t>(extra_field.size()));

  ZORCRATE_RETURN_IF_ERROR(output_->Write(header.data(), header.size()));
  ZORCRATE_RETURN_IF_ERROR(output_->Write(entry.path.data(), entry.path.size()));
  if (!extra_field.empty()) {
    ZORCRATE_RETURN_IF_ERROR(
        output_->Write(extra_field.data(), extra_field.size()));
  }
  return Status::Ok();
}

Status ZipWriter::Impl::RewriteLocalHeader(const DirectoryEntry& entry) {
  // Возвращаемся к полям размеров и контрольной суммы и записываем
  // настоящие значения.
  const uint64_t resume_position = output_->Position();

  uint8_t fields[12];
  WriteLe32(&fields[0], entry.crc32);
  if (entry.needs_zip64) {
    // При ZIP64 в заголовке остаются заполнители, а значения лежат в
    // дополнительном поле — его тоже нужно переписать.
    WriteLe32(&fields[4], kUint32Max);
    WriteLe32(&fields[8], kUint32Max);
  } else {
    WriteLe32(&fields[4], static_cast<uint32_t>(entry.compressed_size));
    WriteLe32(&fields[8], static_cast<uint32_t>(entry.uncompressed_size));
  }

  ZORCRATE_RETURN_IF_ERROR(output_->Seek(entry.local_offset + 14));
  ZORCRATE_RETURN_IF_ERROR(output_->Write(fields, sizeof(fields)));

  if (entry.needs_zip64) {
    // Поле ZIP64 идёт сразу за именем и начинается с идентификатора и
    // длины — пропускаем их и пишем сами величины.
    const uint64_t zip64_values =
        entry.local_offset + kLocalHeaderSize + entry.path.size() + 4;
    uint8_t values[16];
    WriteLe64(&values[0], entry.uncompressed_size);
    WriteLe64(&values[8], entry.compressed_size);
    ZORCRATE_RETURN_IF_ERROR(output_->Seek(zip64_values));
    ZORCRATE_RETURN_IF_ERROR(output_->Write(values, sizeof(values)));
  }

  return output_->Seek(resume_position);
}

Status ZipWriter::Impl::AddEntry(const EntryRequest& request, Reader* content,
                                 const void* inline_data, size_t inline_size,
                                 bool is_directory) {
  if (finished_) {
    return Fail(Error::kInvalidArgument,
                "архив уже завершён, добавлять элементы нельзя");
  }

  DirectoryEntry entry;
  entry.path = NormalizeArchivePath(request.path, is_directory);
  if (entry.path.empty()) {
    return Fail(Error::kInvalidArgument,
                "пустое имя элемента архива");
  }
  if (entry.path.size() > kUint16Max) {
    return Fail(Error::kLimitExceeded,
                "имя элемента длиннее, чем допускает формат");
  }

  entry.comment = request.comment;
  entry.local_offset = output_->Position();

  // Признак UTF-8 выставляется только когда он нужен: для имён из ASCII
  // программы, не понимающие признак, ведут себя предсказуемее без него.
  if (HasNonAsciiBytes(entry.path) || HasNonAsciiBytes(entry.comment)) {
    entry.flags |= flag::kUtf8Names;
  }

  if (request.modified) {
    TimestampToDosTime(*request.modified, &entry.dos_date, &entry.dos_time);
    entry.unix_time = request.modified->unix_seconds;
  } else {
    // Без времени формат записал бы 1980 год; оставляем это явным.
    TimestampToDosTime(Timestamp{}, &entry.dos_date, &entry.dos_time);
  }

  // Внешние атрибуты. Для Unix в старшем слове лежат права, для DOS в
  // младшем байте — атрибуты файла.
  if (request.unix_mode) {
    entry.host_system = host_system::kUnix;
    entry.external_attributes = *request.unix_mode << 16;
    if (is_directory) entry.external_attributes |= 0x10;
  } else if (request.windows_attributes) {
    entry.host_system = host_system::kMsDos;
    entry.external_attributes = *request.windows_attributes;
  } else {
    entry.host_system = host_system::kUnix;
    // Разумные права по умолчанию: каталоги исполняемые, файлы нет.
    entry.external_attributes = (is_directory ? 0040755u : 0100644u) << 16;
    if (is_directory) entry.external_attributes |= 0x10;
  }

  int level = request.level.value_or(options_.level);

  // Уже сжатые данные сохраняем как есть, если уровень не задан для этого
  // элемента явно: явное указание пользователя важнее нашей догадки.
  if (options_.skip_compressed && !request.level.has_value() && level > 0 &&
      LooksAlreadyCompressed(entry.path)) {
    level = 0;
  }

  const bool compress = !is_directory && level > 0;
  entry.real_method = compress ? method::kDeflate : method::kStore;

  // Шифруется только содержимое файлов: у каталогов его нет.
  entry.encrypted = !options_.password.empty() && !is_directory;
  entry.aes_strength = options_.aes_strength;

  if (entry.encrypted) {
    // Поле метода занимает метка, настоящий метод уходит в дополнительное
    // поле — так устроено шифрование WinZip.
    entry.method = method::kAesEncrypted;
    entry.flags |= flag::kEncrypted;
  } else {
    entry.method = entry.real_method;
  }

  entry.needs_zip64 = options_.force_zip64;

  // Заголовок с заполнителями: настоящие размеры станут известны после
  // сжатия, и тогда он будет переписан.
  std::string extra_field;
  if (entry.needs_zip64) extra_field += BuildZip64ExtraField(0, 0);
  if (entry.encrypted) {
    extra_field += BuildAesExtraField(entry.aes_strength, entry.real_method);
  }
  if (entry.unix_time) extra_field += BuildTimeExtraField(*entry.unix_time);

  ZORCRATE_RETURN_IF_ERROR(WriteLocalHeader(entry, extra_field));

  if (!is_directory) {
    const uint64_t data_start = output_->Position();
    CountingWriter counter(output_);
    Crc32 crc;

    // Поток, шифрующий данные перед записью. Сжатие идёт до шифрования:
    // зашифрованные данные неотличимы от случайных и не сжимаются.
    class EncryptingWriter : public Writer {
     public:
      EncryptingWriter(Writer* target, AesEncryptor* encryptor)
          : target_(target), encryptor_(encryptor) {}

      Status Write(const void* buffer, size_t size) override {
        if (size == 0) return Status::Ok();
        // Шифрование меняет данные на месте, поэтому работаем с копией.
        buffer_.assign(static_cast<const uint8_t*>(buffer),
                       static_cast<const uint8_t*>(buffer) + size);
        encryptor_->Encrypt(buffer_.data(), buffer_.size());
        return target_->Write(buffer_.data(), buffer_.size());
      }

     private:
      Writer* target_;
      AesEncryptor* encryptor_;
      std::vector<uint8_t> buffer_;
    };

    std::unique_ptr<AesEncryptor> encryptor;
    std::unique_ptr<EncryptingWriter> encrypting;
    Writer* sink = &counter;

    if (entry.encrypted) {
      encryptor = std::make_unique<AesEncryptor>();
      std::vector<uint8_t> salt;
      uint8_t password_check[kAesPasswordCheckSize];
      ZORCRATE_RETURN_IF_ERROR(encryptor->Start(options_.password,
                                           entry.aes_strength, &salt,
                                           password_check));

      // Перед данными записываются соль и два байта для быстрой проверки
      // пароля.
      ZORCRATE_RETURN_IF_ERROR(counter.Write(salt.data(), salt.size()));
      ZORCRATE_RETURN_IF_ERROR(
          counter.Write(password_check, sizeof(password_check)));

      encrypting = std::make_unique<EncryptingWriter>(&counter,
                                                      encryptor.get());
      sink = encrypting.get();
    }

    if (compress) {
      DeflateOptions deflate_options;
      deflate_options.level = level;
      deflate_options.wrapper = DeflateWrapper::kRaw;

      Deflater deflater(sink, deflate_options);
      std::vector<uint8_t> buffer(kIoBufferSize);

      if (content != nullptr) {
        for (;;) {
          Result<size_t> got = content->Read(buffer.data(), buffer.size());
          if (!got.ok()) return got.status();
          if (got.value() == 0) break;
          crc.Update(buffer.data(), got.value());
          entry.uncompressed_size += got.value();
          ZORCRATE_RETURN_IF_ERROR(deflater.Write(buffer.data(), got.value()));
        }
      } else if (inline_size != 0) {
        crc.Update(inline_data, inline_size);
        entry.uncompressed_size = inline_size;
        ZORCRATE_RETURN_IF_ERROR(deflater.Write(inline_data, inline_size));
      }
      ZORCRATE_RETURN_IF_ERROR(deflater.Finish());
    } else {
      std::vector<uint8_t> buffer(kIoBufferSize);
      if (content != nullptr) {
        for (;;) {
          Result<size_t> got = content->Read(buffer.data(), buffer.size());
          if (!got.ok()) return got.status();
          if (got.value() == 0) break;
          crc.Update(buffer.data(), got.value());
          entry.uncompressed_size += got.value();
          ZORCRATE_RETURN_IF_ERROR(sink->Write(buffer.data(), got.value()));
        }
      } else if (inline_size != 0) {
        crc.Update(inline_data, inline_size);
        entry.uncompressed_size = inline_size;
        ZORCRATE_RETURN_IF_ERROR(sink->Write(inline_data, inline_size));
      }
    }

    // Код целостности дописывается после данных: по нему распаковщик
    // окончательно определяет, верен ли пароль.
    if (encryptor != nullptr) {
      uint8_t auth_code[kAesAuthCodeSize];
      encryptor->Finish(auth_code);
      ZORCRATE_RETURN_IF_ERROR(counter.Write(auth_code, sizeof(auth_code)));
    }

    entry.compressed_size = counter.written();
    entry.crc32 = crc.value();
    (void)data_start;

    // Сжатие могло не дать выигрыша: тогда данные уже записаны сжатыми, но
    // для последующих элементов это учитывается выбором уровня.

    // Величины, не вмещающиеся в 32 бита, требуют ZIP64.
    if (entry.uncompressed_size > kUint32Max ||
        entry.compressed_size > kUint32Max) {
      if (!entry.needs_zip64) {
        // Поле ZIP64 в заголовке не зарезервировано, переписать его негде.
        // Такой случай ловится заранее, если размер известен; иначе остаётся
        // сообщить об этом явно.
        return Fail(Error::kLimitExceeded,
                    "элемент \"" + entry.path +
                        "\" превысил 4 ГБ; создайте архив с параметром ZIP64");
      }
    }

    ZORCRATE_RETURN_IF_ERROR(RewriteLocalHeader(entry));
  }

  entries_.push_back(std::move(entry));
  return Status::Ok();
}

Status ZipWriter::Impl::WriteCentralDirectory() {
  const uint64_t directory_offset = output_->Position();

  for (const DirectoryEntry& entry : entries_) {
    std::string extra_field;
    const bool large = entry.uncompressed_size > kUint32Max ||
                       entry.compressed_size > kUint32Max ||
                       entry.local_offset > kUint32Max;
    if (large) {
      // В оглавлении поле ZIP64 содержит ещё и смещение заголовка.
      std::string field(32, '\0');
      WriteLe16(reinterpret_cast<uint8_t*>(&field[0]), extra::kZip64);
      WriteLe16(reinterpret_cast<uint8_t*>(&field[2]), 28);
      WriteLe64(reinterpret_cast<uint8_t*>(&field[4]),
                entry.uncompressed_size);
      WriteLe64(reinterpret_cast<uint8_t*>(&field[12]), entry.compressed_size);
      WriteLe64(reinterpret_cast<uint8_t*>(&field[20]), entry.local_offset);
      WriteLe32(reinterpret_cast<uint8_t*>(&field[28]), 0);  // номер тома
      extra_field += field;
    }
    // Поле с параметрами шифрования обязано быть и здесь: программы читают
    // оглавление, а не локальные заголовки, и без него архив выглядит как
    // несжатый и незашифрованный.
    if (entry.encrypted) {
      extra_field += BuildAesExtraField(entry.aes_strength, entry.real_method);
    }
    if (entry.unix_time) {
      extra_field += BuildTimeExtraField(*entry.unix_time);
    }

    std::vector<uint8_t> record(kCentralHeaderSize);
    WriteLe32(&record[0], kCentralHeaderSignature);
    WriteLe16(&record[4], static_cast<uint16_t>(
                              (static_cast<uint16_t>(entry.host_system) << 8) |
                              (large ? 45 : 20)));
    WriteLe16(&record[6], large ? 45 : 20);
    WriteLe16(&record[8], entry.flags);
    WriteLe16(&record[10], entry.method);
    WriteLe16(&record[12], entry.dos_time);
    WriteLe16(&record[14], entry.dos_date);
    WriteLe32(&record[16], entry.crc32);
    WriteLe32(&record[20],
              large ? kUint32Max
                    : static_cast<uint32_t>(entry.compressed_size));
    WriteLe32(&record[24],
              large ? kUint32Max
                    : static_cast<uint32_t>(entry.uncompressed_size));
    WriteLe16(&record[28], static_cast<uint16_t>(entry.path.size()));
    WriteLe16(&record[30], static_cast<uint16_t>(extra_field.size()));
    WriteLe16(&record[32], static_cast<uint16_t>(entry.comment.size()));
    WriteLe16(&record[34], 0);   // номер тома
    WriteLe16(&record[36], 0);   // внутренние атрибуты
    WriteLe32(&record[38], entry.external_attributes);
    WriteLe32(&record[42],
              large ? kUint32Max
                    : static_cast<uint32_t>(entry.local_offset));

    ZORCRATE_RETURN_IF_ERROR(output_->Write(record.data(), record.size()));
    ZORCRATE_RETURN_IF_ERROR(output_->Write(entry.path.data(), entry.path.size()));
    if (!extra_field.empty()) {
      ZORCRATE_RETURN_IF_ERROR(
          output_->Write(extra_field.data(), extra_field.size()));
    }
    if (!entry.comment.empty()) {
      ZORCRATE_RETURN_IF_ERROR(
          output_->Write(entry.comment.data(), entry.comment.size()));
    }
  }

  const uint64_t directory_size = output_->Position() - directory_offset;

  // Структуры ZIP64 нужны, когда хотя бы одна величина не вмещается в поля
  // исходного формата.
  const bool needs_zip64_end = entries_.size() > kUint16Max ||
                               directory_size > kUint32Max ||
                               directory_offset > kUint32Max;

  if (needs_zip64_end) {
    std::vector<uint8_t> zip64(kZip64EocdSize);
    WriteLe32(&zip64[0], kZip64EndOfCentralDirSig);
    // Размер записи без первых 12 байт.
    WriteLe64(&zip64[4], kZip64EocdSize - 12);
    WriteLe16(&zip64[12], 45);   // версия, которой создано
    WriteLe16(&zip64[14], 45);   // версия для распаковки
    WriteLe32(&zip64[16], 0);    // номер тома
    WriteLe32(&zip64[20], 0);    // том с оглавлением
    WriteLe64(&zip64[24], entries_.size());
    WriteLe64(&zip64[32], entries_.size());
    WriteLe64(&zip64[40], directory_size);
    WriteLe64(&zip64[48], directory_offset);
    ZORCRATE_RETURN_IF_ERROR(output_->Write(zip64.data(), zip64.size()));

    std::vector<uint8_t> locator(kZip64LocatorSize);
    WriteLe32(&locator[0], kZip64LocatorSignature);
    WriteLe32(&locator[4], 0);   // том с записью ZIP64
    WriteLe64(&locator[8], directory_offset + directory_size);
    WriteLe32(&locator[16], 1);  // всего томов
    ZORCRATE_RETURN_IF_ERROR(output_->Write(locator.data(), locator.size()));
  }

  std::vector<uint8_t> end(kEndOfCentralDirSize);
  WriteLe32(&end[0], kEndOfCentralDirSignature);
  WriteLe16(&end[4], 0);   // номер тома
  WriteLe16(&end[6], 0);   // том с оглавлением
  WriteLe16(&end[8], static_cast<uint16_t>(
                         std::min<size_t>(entries_.size(), kUint16Max)));
  WriteLe16(&end[10], static_cast<uint16_t>(
                          std::min<size_t>(entries_.size(), kUint16Max)));
  WriteLe32(&end[12], static_cast<uint32_t>(
                          std::min<uint64_t>(directory_size, kUint32Max)));
  WriteLe32(&end[16], static_cast<uint32_t>(
                          std::min<uint64_t>(directory_offset, kUint32Max)));
  WriteLe16(&end[20], static_cast<uint16_t>(options_.comment.size()));

  ZORCRATE_RETURN_IF_ERROR(output_->Write(end.data(), end.size()));
  if (!options_.comment.empty()) {
    ZORCRATE_RETURN_IF_ERROR(
        output_->Write(options_.comment.data(), options_.comment.size()));
  }
  return output_->Flush();
}

Status ZipWriter::Impl::Finish() {
  if (finished_) return Status::Ok();
  if (options_.comment.size() > kMaxCommentSize) {
    return Fail(Error::kInvalidArgument,
                "комментарий архива длиннее, чем допускает формат");
  }
  ZORCRATE_RETURN_IF_ERROR(WriteCentralDirectory());
  finished_ = true;
  return Status::Ok();
}

// --------------------------------------------------------------------------

ZipWriter::ZipWriter(std::unique_ptr<Impl> impl) : impl_(std::move(impl)) {}
ZipWriter::~ZipWriter() = default;

Result<std::unique_ptr<ZipWriter>> ZipWriter::Create(
    SeekableWriter* output, const WriteOptions& options) {
  if (output == nullptr) {
    return Fail(Error::kInvalidArgument, "поток вывода не задан");
  }
  if (options.level < 0 || options.level > 9) {
    return Fail(Error::kInvalidArgument,
                "уровень сжатия вне диапазона 0-9: " +
                    std::to_string(options.level));
  }
  return std::unique_ptr<ZipWriter>(
      new ZipWriter(std::make_unique<Impl>(output, options)));
}

Status ZipWriter::AddFile(const EntryRequest& request, Reader* content) {
  return impl_->AddEntry(request, content, nullptr, 0, false);
}

Status ZipWriter::AddFile(const EntryRequest& request, const void* data,
                          size_t size) {
  return impl_->AddEntry(request, nullptr, data, size, false);
}

Status ZipWriter::AddDirectory(const EntryRequest& request) {
  return impl_->AddEntry(request, nullptr, nullptr, 0, true);
}

Status ZipWriter::AddSymlink(const EntryRequest& request,
                             const std::string& target) {
  // Ссылка хранится как файл, содержимым которого является её цель, а
  // признаком — тип в правах POSIX.
  EntryRequest link = request;
  link.kind = EntryKind::kSymlink;
  if (!link.unix_mode) link.unix_mode = 0120777u;
  // Сжимать несколько байт пути бессмысленно.
  link.level = 0;
  return impl_->AddEntry(link, nullptr, target.data(), target.size(), false);
}

Status ZipWriter::Finish() { return impl_->Finish(); }

size_t ZipWriter::entry_count() const { return impl_->entry_count(); }

}  // namespace zorcrate::zip
