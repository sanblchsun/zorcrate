// entry.h — описание одного элемента архива, единое для всех форматов.
//
// Форматы хранят метаданные очень по-разному: zip знает атрибуты DOS и время
// с точностью 2 секунды, tar — права POSIX и секунды Unix, 7z — время с
// точностью 100 наносекунд. Поэтому почти всё здесь необязательно: отсутствие
// значения — нормальное состояние, а не ошибка. Интерфейс должен показывать
// прочерк, а не выдуманный ноль.

#pragma once

#include <cstdint>
#include <optional>
#include <string>

namespace zorcrate {

// Момент времени, переносимый между платформами.
//
// FILETIME непригоден: он привязан к Windows. Секунды Unix тоже
// недостаточны — 7z и NTFS хранят более точное время, и при пересжатии
// архива терять его нельзя.
struct Timestamp {
  int64_t unix_seconds = 0;   // может быть отрицательным: файлы до 1970 года
  uint32_t nanoseconds = 0;   // 0..999999999

  // С какой точностью значение было записано в архиве. Нужно, чтобы не
  // показывать пользователю мнимую точность и не портить время при
  // перепаковке.
  enum class Precision : uint8_t {
    kSecond,       // tar, большинство форматов
    kTwoSeconds,   // zip: время DOS
    kMillisecond,
    kMicrosecond,
    kNanosecond,   // 7z, NTFS
  };
  Precision precision = Precision::kSecond;
};

// Чем является элемент. Ссылки важны: архивы Unix их содержат, и молча
// превратить ссылку в обычный файл — значит испортить данные.
enum class EntryKind : uint8_t {
  kFile,
  kDirectory,
  kSymlink,     // цель в symlink_target
  kHardLink,    // цель в symlink_target
  kSpecial,     // устройство, сокет, канал — сохранять нечего
};

struct Entry {
  // Путь внутри архива: UTF-8, разделитель '/', без ведущего слэша.
  // Это ещё НЕ безопасный путь файловой системы: перед записью на диск
  // обязателен SanitizeArchivePath (см. archive/path.h).
  std::string path;

  EntryKind kind = EntryKind::kFile;

  uint64_t size = 0;         // размер после распаковки
  uint64_t packed_size = 0;  // размер в архиве; для solid-блока — оценка

  bool encrypted = false;

  // Контрольная сумма, если формат её хранит. ISO и tar, например, не хранят.
  std::optional<uint32_t> crc32;

  std::optional<Timestamp> modified;
  std::optional<Timestamp> created;
  std::optional<Timestamp> accessed;

  // Атрибуты Windows (FILE_ATTRIBUTE_*), если формат их сохранил.
  std::optional<uint32_t> windows_attributes;

  // Права POSIX (биты st_mode), если формат их сохранил. Для исполняемых
  // файлов из архивов Unix это единственный способ сохранить флаг запуска.
  std::optional<uint32_t> unix_mode;

  // Название метода сжатия для показа пользователю: "Store", "Deflate",
  // "LZMA2", "BZip2".
  std::string method;

  std::string comment;

  // Цель для kSymlink и kHardLink.
  std::string link_target;

  bool is_dir() const { return kind == EntryKind::kDirectory; }

  // Элемент, который имеет смысл записывать как файл с содержимым.
  bool has_content() const { return kind == EntryKind::kFile; }
};

}  // namespace zorcrate
