#include "zip_reader.h"

#include <algorithm>
#include <cstring>
#include <vector>

#include "zorcrate/archive/dos_time.h"
#include "zorcrate/codec/bzip2.h"
#include "zorcrate/codec/crc32.h"
#include "zorcrate/codec/inflate.h"
#if ZORCRATE_HAVE_LZMA
#include "zorcrate/codec/lzma.h"
#endif
#include "zip_crypto.h"
#include "zip_format.h"

namespace zorcrate::zip {
namespace {

// Перекачивает ровно столько, сколько обещало оглавление.
//
// Распаковщики, которым размер известен заранее, останавливаются сами,
// но поток может оборваться раньше — и тогда архив повреждён, а не
// просто короток.
Status CopyExactly(Reader* source, Writer* target, uint64_t expected,
                   const std::string& path) {
  std::vector<uint8_t> buffer(256 * 1024);
  uint64_t left = expected;
  while (left > 0) {
    const size_t chunk =
        static_cast<size_t>(std::min<uint64_t>(left, buffer.size()));
    Result<size_t> got = source->Read(buffer.data(), chunk);
    if (!got.ok()) return got.status();
    if (got.value() == 0) {
      return Fail(Error::kUnexpectedEnd,
                  "данные элемента \"" + path + "\" кончились раньше "
                  "объявленного размера");
    }
    ZORCRATE_RETURN_IF_ERROR(target->Write(buffer.data(), got.value()));
    left -= got.value();
  }
  return Status::Ok();
}

// --------------------------------------------------------------------------
// Разобранная запись оглавления
// --------------------------------------------------------------------------

struct EntryRecord {
  Entry entry;                  // то, что видит пользователь

  uint64_t local_offset = 0;    // где лежит локальный заголовок
  uint64_t compressed_size = 0;
  uint16_t method = method::kStore;
  uint16_t flags = 0;
  uint32_t crc32 = 0;
  bool has_crc = false;
  uint16_t dos_time = 0;

  // Настоящий метод при шифровании WinZip: поле метода занято меткой.
  uint16_t aes_method = method::kStore;

  // Способ шифрования, определённый по флагам и дополнительным полям.
  enum class Encryption { kNone, kLegacy, kAes } encryption = Encryption::kNone;
  AesStrength aes_strength = AesStrength::kAes256;
};

// --------------------------------------------------------------------------
// Чтение дополнительных полей
// --------------------------------------------------------------------------

// Время NTFS: сотни наносекунд от 1601 года.
Timestamp FileTimeToTimestamp(uint64_t filetime) {
  // Разница между эпохами 1601 и 1970 годов в сотнях наносекунд.
  constexpr uint64_t kEpochDifference = 116444736000000000ull;

  Timestamp stamp;
  stamp.precision = Timestamp::Precision::kNanosecond;

  if (filetime >= kEpochDifference) {
    const uint64_t since_unix = filetime - kEpochDifference;
    stamp.unix_seconds = static_cast<int64_t>(since_unix / 10000000ull);
    stamp.nanoseconds =
        static_cast<uint32_t>((since_unix % 10000000ull) * 100ull);
  } else {
    // Дата до 1970 года: остаток должен оставаться положительным.
    const uint64_t before_unix = kEpochDifference - filetime;
    stamp.unix_seconds = -static_cast<int64_t>((before_unix + 9999999ull) /
                                               10000000ull);
    const uint64_t remainder = (10000000ull - (before_unix % 10000000ull)) %
                               10000000ull;
    stamp.nanoseconds = static_cast<uint32_t>(remainder * 100ull);
  }
  return stamp;
}

// Значения, которые дополнительные поля могут уточнить или добавить.
struct ExtraData {
  // Величины ZIP64 читаются только для полей, где стоял заполнитель.
  bool has_zip64_uncompressed = false;
  bool has_zip64_compressed = false;
  bool has_zip64_offset = false;
  uint64_t zip64_uncompressed = 0;
  uint64_t zip64_compressed = 0;
  uint64_t zip64_offset = 0;

  bool has_modified = false;
  bool has_accessed = false;
  bool has_created = false;
  Timestamp modified;
  Timestamp accessed;
  Timestamp created;

  // Имя в UTF-8 из поля Info-ZIP, если оно есть.
  std::string unicode_path;
  bool has_unicode_path = false;
  uint32_t unicode_path_name_crc = 0;

  bool has_aes = false;
  uint16_t aes_method = method::kStore;
  uint8_t aes_strength = 0;
};

// Разбирает цепочку дополнительных полей: пары «идентификатор, длина» и
// данные. Повреждённое поле прекращает разбор, но прочитанное сохраняется:
// от этих полей зависит удобство, а не возможность распаковки.
void ParseExtraFields(const uint8_t* data, size_t size,
                      bool uncompressed_is_placeholder,
                      bool compressed_is_placeholder,
                      bool offset_is_placeholder, ExtraData* out) {
  size_t position = 0;

  while (position + 4 <= size) {
    const uint16_t field_id = ReadLe16(data + position);
    const uint16_t field_size = ReadLe16(data + position + 2);
    position += 4;

    if (position + field_size > size) break;  // объявленная длина не влезает

    const uint8_t* field = data + position;

    switch (field_id) {
      case extra::kZip64: {
        // Значения идут подряд, но присутствуют только для тех полей
        // записи, где стоял заполнитель. Порядок задан стандартом.
        size_t offset = 0;
        if (uncompressed_is_placeholder && offset + 8 <= field_size) {
          out->zip64_uncompressed = ReadLe64(field + offset);
          out->has_zip64_uncompressed = true;
          offset += 8;
        }
        if (compressed_is_placeholder && offset + 8 <= field_size) {
          out->zip64_compressed = ReadLe64(field + offset);
          out->has_zip64_compressed = true;
          offset += 8;
        }
        if (offset_is_placeholder && offset + 8 <= field_size) {
          out->zip64_offset = ReadLe64(field + offset);
          out->has_zip64_offset = true;
          offset += 8;
        }
        break;
      }

      case extra::kUnixExtendedTime: {
        // Байт признаков, затем по четыре байта на каждое указанное время.
        if (field_size < 1) break;
        const uint8_t present = field[0];
        size_t offset = 1;

        const auto take = [&](bool wanted, bool* has, Timestamp* stamp) {
          if (!wanted || offset + 4 > field_size) return;
          stamp->unix_seconds =
              static_cast<int32_t>(ReadLe32(field + offset));
          stamp->nanoseconds = 0;
          stamp->precision = Timestamp::Precision::kSecond;
          *has = true;
          offset += 4;
        };

        take((present & 0x01) != 0, &out->has_modified, &out->modified);
        take((present & 0x02) != 0, &out->has_accessed, &out->accessed);
        take((present & 0x04) != 0, &out->has_created, &out->created);
        break;
      }

      case extra::kNtfs: {
        // Четыре зарезервированных байта, затем помеченные блоки.
        size_t offset = 4;
        while (offset + 4 <= field_size) {
          const uint16_t tag = ReadLe16(field + offset);
          const uint16_t tag_size = ReadLe16(field + offset + 2);
          offset += 4;
          if (offset + tag_size > field_size) break;

          if (tag == 1 && tag_size >= 24) {
            out->modified = FileTimeToTimestamp(ReadLe64(field + offset));
            out->accessed = FileTimeToTimestamp(ReadLe64(field + offset + 8));
            out->created = FileTimeToTimestamp(ReadLe64(field + offset + 16));
            out->has_modified = out->has_accessed = out->has_created = true;
          }
          offset += tag_size;
        }
        break;
      }

      case extra::kUnicodePath: {
        // Версия, контрольная сумма однобайтового имени, затем имя в UTF-8.
        // Сумма нужна, чтобы отличить устаревшее поле от действующего:
        // если имя в записи изменили, а поле нет, им пользоваться нельзя.
        if (field_size < 5) break;
        if (field[0] != 1) break;  // версия поля
        out->unicode_path_name_crc = ReadLe32(field + 1);
        out->unicode_path.assign(reinterpret_cast<const char*>(field + 5),
                                 field_size - 5);
        out->has_unicode_path = true;
        break;
      }

      case extra::kAes: {
        // Версия, метка производителя, стойкость и настоящий метод сжатия.
        if (field_size < 7) break;
        out->aes_strength = field[4];
        out->aes_method = ReadLe16(field + 5);
        out->has_aes = true;
        break;
      }

      default:
        break;  // остальные поля для распаковки не нужны
    }

    position += field_size;
  }
}

// --------------------------------------------------------------------------
// Поиск конца архива
// --------------------------------------------------------------------------

struct EndOfCentralDir {
  uint64_t entry_count = 0;
  uint64_t directory_size = 0;
  uint64_t directory_offset = 0;   // как записано в архиве
  uint64_t record_position = 0;    // где найдена сама запись
  std::string comment;
  bool zip64 = false;
};

// Запись конца лежит в последних байтах файла, но за ней может идти
// комментарий до 64 КБ, поэтому её приходится искать перебором назад.
Result<EndOfCentralDir> FindEndOfCentralDir(SeekableReader* source) {
  const uint64_t file_size = source->Size();
  if (file_size < kEndOfCentralDirSize) {
    return Fail(Error::kNotArchive,
                "файл слишком мал для архива ZIP: " +
                    std::to_string(file_size) + " байт");
  }

  const uint64_t search_size = std::min<uint64_t>(
      file_size, kEndOfCentralDirSize + kMaxCommentSize);
  const uint64_t search_start = file_size - search_size;

  std::vector<uint8_t> tail(static_cast<size_t>(search_size));
  ZORCRATE_RETURN_IF_ERROR(
      source->ReadExactAt(search_start, tail.data(), tail.size()));

  // Ищем с конца: при вложенных архивах так находится внешний.
  for (size_t offset = tail.size() - kEndOfCentralDirSize + 1; offset-- > 0;) {
    if (ReadLe32(&tail[offset]) != kEndOfCentralDirSignature) continue;

    const uint16_t comment_size = ReadLe16(&tail[offset + 20]);
    // Проверка согласованности: объявленная длина комментария должна в
    // точности доводить запись до конца файла. Иначе это случайное
    // совпадение байт внутри сжатых данных.
    if (offset + kEndOfCentralDirSize + comment_size != tail.size()) continue;

    EndOfCentralDir eocd;
    eocd.record_position = search_start + offset;
    eocd.entry_count = ReadLe16(&tail[offset + 10]);
    eocd.directory_size = ReadLe32(&tail[offset + 12]);
    eocd.directory_offset = ReadLe32(&tail[offset + 16]);
    if (comment_size != 0) {
      eocd.comment.assign(
          reinterpret_cast<const char*>(&tail[offset + kEndOfCentralDirSize]),
          comment_size);
    }

    // Признак ZIP64: поля заполнены единицами, настоящие значения лежат в
    // отдельной записи, на которую указывает указатель перед этой.
    const bool needs_zip64 =
        ReadLe16(&tail[offset + 8]) == kUint16Max ||
        ReadLe16(&tail[offset + 10]) == kUint16Max ||
        ReadLe32(&tail[offset + 12]) == kUint32Max ||
        ReadLe32(&tail[offset + 16]) == kUint32Max;

    if (!needs_zip64) return eocd;

    if (eocd.record_position < kZip64LocatorSize) {
      return Fail(Error::kBadFormat,
                  "архив объявляет ZIP64, но указателя на его запись нет");
    }

    uint8_t locator[kZip64LocatorSize];
    ZORCRATE_RETURN_IF_ERROR(source->ReadExactAt(
        eocd.record_position - kZip64LocatorSize, locator, sizeof(locator)));

    if (ReadLe32(locator) != kZip64LocatorSignature) {
      return Fail(Error::kBadFormat,
                  "указатель на запись ZIP64 не найден на своём месте");
    }

    const uint64_t zip64_position = ReadLe64(locator + 8);
    if (zip64_position + kZip64EocdSize > file_size) {
      return Fail(Error::kBadFormat,
                  "запись ZIP64 указывает за пределы файла");
    }

    uint8_t zip64[kZip64EocdSize];
    ZORCRATE_RETURN_IF_ERROR(
        source->ReadExactAt(zip64_position, zip64, sizeof(zip64)));

    if (ReadLe32(zip64) != kZip64EndOfCentralDirSig) {
      return Fail(Error::kBadFormat, "запись ZIP64 повреждена");
    }

    eocd.zip64 = true;
    eocd.entry_count = ReadLe64(zip64 + 32);
    eocd.directory_size = ReadLe64(zip64 + 40);
    eocd.directory_offset = ReadLe64(zip64 + 48);
    eocd.record_position = zip64_position;
    return eocd;
  }

  return Fail(Error::kNotArchive,
              "запись конца архива ZIP не найдена: это не ZIP либо файл "
              "повреждён");
}

// --------------------------------------------------------------------------
// Читатель
// --------------------------------------------------------------------------

class ZipReader : public ArchiveReader {
 public:
  ZipReader(SeekableReader* source, const ZipOpenOptions& options)
      : source_(source), options_(options), tracker_(options.common.limits) {}

  Status Load();

  const ArchiveInfo& info() const override { return info_; }
  size_t EntryCount() const override { return records_.size(); }
  const Entry& EntryAt(size_t index) const override {
    return records_[index].entry;
  }

  Status Extract(const std::vector<size_t>& indices,
                 ExtractSink* sink) override;

  Result<std::string> ReadLinkTarget(size_t index) override;

 private:
  Status ReadCentralDirectory(const EndOfCentralDir& eocd);
  Result<size_t> ParseCentralEntry(const uint8_t* data, size_t available);
  Status ExtractOneEntry(size_t index, Writer* out, ExtractSink* sink,
                         uint64_t* done, uint64_t total);
  Result<uint64_t> FindEntryData(const EntryRecord& record);

  std::string DecodeName(const std::string& raw, uint16_t flags,
                         const ExtraData& extra) const;

  SeekableReader* source_;
  ZipOpenOptions options_;
  LimitTracker tracker_;
  ArchiveInfo info_;
  std::vector<EntryRecord> records_;

  // Сдвиг между смещениями, записанными в архиве, и настоящими. Отличен от
  // нуля у самораспаковывающихся архивов, где перед данными ZIP лежит
  // программа, и у архивов, вырезанных из большего файла.
  int64_t offset_shift_ = 0;
};

std::string ZipReader::DecodeName(const std::string& raw, uint16_t flags,
                                 const ExtraData& extra) const {
  // Поле Info-ZIP с именем в UTF-8 надёжнее всего, но действительно лишь
  // когда однобайтовое имя не менялось после его записи — это и проверяет
  // хранящаяся в поле контрольная сумма.
  if (extra.has_unicode_path) {
    const uint32_t actual = ComputeCrc32(raw.data(), raw.size());
    if (actual == extra.unicode_path_name_crc &&
        IsValidUtf8(extra.unicode_path)) {
      return extra.unicode_path;
    }
  }

  if ((flags & flag::kUtf8Names) != 0) return raw;

  // Программы под Unix часто пишут UTF-8, не выставляя признак. Если имя
  // является допустимым UTF-8 и содержит байты старше ASCII, трактовать его
  // как однобайтовое — значит исказить его наверняка.
  if (options_.detect_utf8) {
    const bool has_high_bytes =
        std::any_of(raw.begin(), raw.end(), [](char c) {
          return static_cast<uint8_t>(c) >= 0x80;
        });
    if (has_high_bytes && IsValidUtf8(raw)) return raw;
  }

  return DecodeToUtf8(raw, options_.fallback_charset);
}

Result<size_t> ZipReader::ParseCentralEntry(const uint8_t* data,
                                           size_t available) {
  if (available < kCentralHeaderSize) {
    return Fail(Error::kUnexpectedEnd, "запись оглавления обрывается");
  }
  if (ReadLe32(data) != kCentralHeaderSignature) {
    return Fail(Error::kBadFormat,
                "в оглавлении нет сигнатуры записи на ожидаемом месте");
  }

  const uint16_t made_by = ReadLe16(data + 4);
  const uint16_t flags = ReadLe16(data + 8);
  const uint16_t compression = ReadLe16(data + 10);
  const uint16_t dos_time = ReadLe16(data + 12);
  const uint16_t dos_date = ReadLe16(data + 14);
  const uint32_t stored_crc = ReadLe32(data + 16);
  const uint32_t compressed32 = ReadLe32(data + 20);
  const uint32_t uncompressed32 = ReadLe32(data + 24);
  const uint16_t name_size = ReadLe16(data + 28);
  const uint16_t extra_size = ReadLe16(data + 30);
  const uint16_t comment_size = ReadLe16(data + 32);
  const uint32_t external_attributes = ReadLe32(data + 38);
  const uint32_t local_offset32 = ReadLe32(data + 42);

  const size_t total_size =
      kCentralHeaderSize + name_size + extra_size + comment_size;
  if (available < total_size) {
    return Fail(Error::kUnexpectedEnd,
                "запись оглавления объявляет больше данных, чем осталось");
  }

  if (name_size > options_.common.limits.max_path_length) {
    return Fail(Error::kLimitExceeded, "имя в архиве длиннее допустимого");
  }

  const std::string raw_name(
      reinterpret_cast<const char*>(data + kCentralHeaderSize), name_size);

  ExtraData extra;
  ParseExtraFields(data + kCentralHeaderSize + name_size, extra_size,
                   uncompressed32 == kUint32Max, compressed32 == kUint32Max,
                   local_offset32 == kUint32Max, &extra);

  EntryRecord record;
  record.flags = flags;
  record.method = compression;
  record.crc32 = stored_crc;
  record.has_crc = stored_crc != 0 || uncompressed32 == 0;
  record.dos_time = dos_time;
  record.compressed_size =
      extra.has_zip64_compressed ? extra.zip64_compressed : compressed32;
  record.local_offset =
      extra.has_zip64_offset ? extra.zip64_offset : local_offset32;
  record.aes_method = extra.has_aes ? extra.aes_method : compression;

  // Способ шифрования: метка AES в дополнительном поле надёжнее флага,
  // потому что при ней поле метода занято и настоящий метод лежит рядом.
  if (extra.has_aes) {
    record.encryption = EntryRecord::Encryption::kAes;
    record.aes_strength = static_cast<AesStrength>(
        extra.aes_strength >= 1 && extra.aes_strength <= 3
            ? extra.aes_strength
            : 3);
  } else if ((flags & flag::kEncrypted) != 0) {
    record.encryption = EntryRecord::Encryption::kLegacy;
  }

  Entry& entry = record.entry;
  entry.path = DecodeName(raw_name, flags, extra);
  // Разделитель в ZIP всегда прямой слэш, но архиваторы под Windows иногда
  // пишут обратный.
  std::replace(entry.path.begin(), entry.path.end(), '\\', '/');

  entry.size =
      extra.has_zip64_uncompressed ? extra.zip64_uncompressed : uncompressed32;
  entry.packed_size = record.compressed_size;
  entry.encrypted = (flags & (flag::kEncrypted | flag::kStrongEncryption)) != 0;
  entry.method = MethodName(record.aes_method);
  if (extra.has_aes) {
    entry.method = std::string(MethodName(record.aes_method)) + " + AES-" +
                   std::to_string(extra.aes_strength == 1   ? 128
                                  : extra.aes_strength == 2 ? 192
                                                            : 256);
  }

  if (record.has_crc) entry.crc32 = stored_crc;

  // Время: дополнительные поля точнее метки DOS, потому что содержат зону.
  if (extra.has_modified) {
    entry.modified = extra.modified;
  } else {
    entry.modified = DosTimeToTimestamp(dos_date, dos_time);
  }
  if (extra.has_accessed) entry.accessed = extra.accessed;
  if (extra.has_created) entry.created = extra.created;

  // Каталог распознаётся по завершающему слэшу; у архивов из DOS ещё и по
  // атрибуту.
  const bool trailing_slash = !entry.path.empty() && entry.path.back() == '/';
  const uint8_t host = static_cast<uint8_t>(made_by >> 8);

  if (trailing_slash) {
    entry.path.pop_back();
    entry.kind = EntryKind::kDirectory;
  } else if (host == host_system::kMsDos &&
             (external_attributes & 0x10) != 0) {
    entry.kind = EntryKind::kDirectory;
  }

  // Внешние атрибуты: у систем Unix в старшем слове лежат права, у DOS в
  // младшем байте — атрибуты файла.
  if (host == host_system::kUnix || host == host_system::kOsx) {
    const uint32_t mode = external_attributes >> 16;
    if (mode != 0) {
      entry.unix_mode = mode;
      // Тип файла закодирован старшими битами режима.
      constexpr uint32_t kFormatMask = 0xF000;
      constexpr uint32_t kSymlink = 0xA000;
      constexpr uint32_t kDirectory = 0x4000;
      if ((mode & kFormatMask) == kSymlink) {
        entry.kind = EntryKind::kSymlink;
      } else if ((mode & kFormatMask) == kDirectory) {
        entry.kind = EntryKind::kDirectory;
      }
    }
  } else {
    entry.windows_attributes = external_attributes & 0xFF;
  }

  if (comment_size != 0) {
    entry.comment.assign(
        reinterpret_cast<const char*>(data + kCentralHeaderSize + name_size +
                                      extra_size),
        comment_size);
  }

  if (entry.is_dir()) {
    entry.size = 0;
    entry.packed_size = 0;
  }

  ZORCRATE_RETURN_IF_ERROR(tracker_.CheckEntrySize(entry.size));
  records_.push_back(std::move(record));
  return total_size;
}

Status ZipReader::ReadCentralDirectory(const EndOfCentralDir& eocd) {
  ZORCRATE_RETURN_IF_ERROR(tracker_.CheckEntryCount(eocd.entry_count));

  const uint64_t file_size = source_->Size();
  if (eocd.directory_size > file_size) {
    return Fail(Error::kBadFormat,
                "оглавление объявляет размер больше файла");
  }

  // Настоящее положение оглавления: у самораспаковывающегося архива перед
  // данными ZIP лежит программа, и записанные смещения отсчитываются не от
  // начала файла. Сдвиг вычисляется как разница между тем, где оглавление
  // лежит на самом деле, и тем, где оно объявлено.
  uint64_t actual_offset = eocd.directory_offset;
  const uint64_t expected_position = eocd.record_position;

  if (eocd.directory_size <= expected_position) {
    const uint64_t derived = expected_position - eocd.directory_size;
    if (derived != eocd.directory_offset) {
      // Доверяем вычисленному положению: оно опирается на фактический
      // размер файла, а не на возможно устаревшее поле.
      uint8_t probe[4] = {};
      if (source_->ReadExactAt(derived, probe, sizeof(probe)).ok() &&
          ReadLe32(probe) == kCentralHeaderSignature) {
        offset_shift_ = static_cast<int64_t>(derived) -
                        static_cast<int64_t>(eocd.directory_offset);
        actual_offset = derived;
        if (offset_shift_ != 0) {
          info_.warnings.push_back(
              "смещения в архиве сдвинуты на " +
              std::to_string(offset_shift_) +
              " байт: перед данными ZIP есть посторонние данные");
        }
      }
    }
  }

  if (actual_offset + eocd.directory_size > file_size) {
    return Fail(Error::kBadFormat,
                "оглавление выходит за пределы файла");
  }

  std::vector<uint8_t> directory(static_cast<size_t>(eocd.directory_size));
  ZORCRATE_RETURN_IF_ERROR(
      source_->ReadExactAt(actual_offset, directory.data(), directory.size()));

  records_.reserve(static_cast<size_t>(
      std::min<uint64_t>(eocd.entry_count, 1u << 20)));

  size_t position = 0;
  while (position < directory.size()) {
    // Оглавление может завершаться записью ZIP64 или мусором; сигнатура
    // служит признаком того, что записи кончились.
    if (position + 4 <= directory.size() &&
        ReadLe32(&directory[position]) != kCentralHeaderSignature) {
      break;
    }

    Result<size_t> consumed =
        ParseCentralEntry(&directory[position], directory.size() - position);
    if (!consumed.ok()) {
      if (!options_.common.tolerate_errors) return consumed.status();
      info_.warnings.push_back(consumed.status().message());
      break;
    }
    position += consumed.value();
  }

  if (records_.size() != eocd.entry_count) {
    const std::string message =
        "в оглавлении прочитано " + std::to_string(records_.size()) +
        " записей, а объявлено " + std::to_string(eocd.entry_count);
    if (!options_.common.tolerate_errors && records_.empty()) {
      return Fail(Error::kBadFormat, message);
    }
    info_.warnings.push_back(message);
  }

  return Status::Ok();
}

Status ZipReader::Load() {
  info_.format_name = "zip";

  Result<EndOfCentralDir> eocd = FindEndOfCentralDir(source_);
  if (!eocd.ok()) return eocd.status();

  info_.comment = eocd.value().comment;
  ZORCRATE_RETURN_IF_ERROR(ReadCentralDirectory(eocd.value()));

  for (const EntryRecord& record : records_) {
    if (record.entry.encrypted) {
      info_.encrypted_names = false;  // в ZIP оглавление не шифруется
      break;
    }
  }
  return Status::Ok();
}

// Находит начало сжатых данных элемента: сразу за его локальным заголовком.
Result<uint64_t> ZipReader::FindEntryData(const EntryRecord& record) {
  const int64_t shifted =
      static_cast<int64_t>(record.local_offset) + offset_shift_;
  if (shifted < 0 ||
      static_cast<uint64_t>(shifted) + kLocalHeaderSize > source_->Size()) {
    return Fail(Error::kBadFormat,
                "локальный заголовок элемента \"" + record.entry.path +
                    "\" указывает за пределы файла");
  }

  const uint64_t header_position = static_cast<uint64_t>(shifted);
  uint8_t header[kLocalHeaderSize];
  ZORCRATE_RETURN_IF_ERROR(
      source_->ReadExactAt(header_position, header, sizeof(header)));

  if (ReadLe32(header) != kLocalHeaderSignature) {
    return Fail(Error::kBadFormat,
                "на месте локального заголовка элемента \"" +
                    record.entry.path + "\" нет его сигнатуры");
  }

  // Длины имени и дополнительных полей в локальном заголовке могут
  // отличаться от оглавления, поэтому берём их отсюда.
  const uint16_t name_size = ReadLe16(header + 26);
  const uint16_t extra_size = ReadLe16(header + 28);

  const uint64_t data_position =
      header_position + kLocalHeaderSize + name_size + extra_size;
  if (data_position + record.compressed_size > source_->Size()) {
    return Fail(Error::kUnexpectedEnd,
                "данные элемента \"" + record.entry.path +
                    "\" выходят за пределы файла");
  }
  return data_position;
}

Status ZipReader::ExtractOneEntry(size_t index, Writer* out,
                                  ExtractSink* sink, uint64_t* done,
                                  uint64_t total) {
  const EntryRecord& record = records_[index];
  const Entry& entry = record.entry;

  // При шифровании WinZip поле метода занято меткой, а настоящий метод
  // указан в дополнительном поле.
  const uint16_t actual_method =
      record.encryption == EntryRecord::Encryption::kAes ? record.aes_method
                                                         : record.method;
  if (!IsMethodSupported(actual_method)) {
    return Fail(Error::kUnsupportedMethod,
                "элемент \"" + entry.path + "\" сжат методом " +
                    MethodName(actual_method) +
                    ", который пока не поддерживается");
  }

  Result<uint64_t> data_position = FindEntryData(record);
  if (!data_position.ok()) return data_position.status();

  ZORCRATE_RETURN_IF_ERROR(source_->Seek(data_position.value()));

  // Проверка отношения сжатия: защита от архивов-бомб.
  ZORCRATE_RETURN_IF_ERROR(
      tracker_.CheckRatio(entry.size, record.compressed_size));

  // Поток, который попутно считает контрольную сумму и следит за прогрессом.
  class CountingWriter : public Writer {
   public:
    CountingWriter(Writer* target, ExtractSink* sink, uint64_t* done,
                   uint64_t total, LimitTracker* tracker)
        : target_(target), sink_(sink), done_(done), total_(total),
          tracker_(tracker) {}

    Status Write(const void* buffer, size_t size) override {
      crc_.Update(buffer, size);
      written_ += size;
      ZORCRATE_RETURN_IF_ERROR(tracker_->AddUnpacked(size));
      if (target_ != nullptr) {
        ZORCRATE_RETURN_IF_ERROR(target_->Write(buffer, size));
      }
      *done_ += size;
      if (sink_ != nullptr && !sink_->ReportProgress(*done_, total_)) {
        return Fail(Error::kCancelled, "операция прервана");
      }
      return Status::Ok();
    }

    uint32_t crc() const { return crc_.value(); }
    uint64_t written() const { return written_; }

   private:
    Writer* target_;
    ExtractSink* sink_;
    uint64_t* done_;
    uint64_t total_;
    LimitTracker* tracker_;
    Crc32 crc_;
    uint64_t written_ = 0;
  };

  CountingWriter counter(out, sink, done, total, &tracker_);

  // Сколько байт данных элемента занимает служебная часть шифрования.
  uint64_t crypto_overhead = 0;
  std::unique_ptr<LegacyDecryptor> legacy;
  std::unique_ptr<AesDecryptor> aes;

  if (record.encryption != EntryRecord::Encryption::kNone) {
    if (options_.common.password == nullptr) {
      return Fail(Error::kPasswordRequired,
                  "элемент \"" + entry.path + "\" зашифрован, нужен пароль");
    }
    Result<std::string> password =
        options_.common.password->RequestPassword(entry.path);
    if (!password.ok()) return password.status();
    if (password.value().empty()) {
      return Fail(Error::kPasswordRequired, "пароль не задан");
    }

    if (record.encryption == EntryRecord::Encryption::kLegacy) {
      uint8_t header[LegacyDecryptor::kHeaderSize];
      ZORCRATE_RETURN_IF_ERROR(source_->ReadExact(header, sizeof(header)));
      crypto_overhead = sizeof(header);

      // Последний байт заголовка сверяется со старшим байтом контрольной
      // суммы, а когда размеры вынесены в описатель — со старшим байтом
      // времени: контрольной суммы в заголовке тогда ещё нет.
      const uint8_t check =
          (record.flags & flag::kDataDescriptor) != 0
              ? static_cast<uint8_t>(record.dos_time >> 8)
              : static_cast<uint8_t>(record.crc32 >> 24);

      legacy = std::make_unique<LegacyDecryptor>(password.value());
      ZORCRATE_RETURN_IF_ERROR(legacy->Start(header, check));
    } else {
      const size_t salt_size = AesSaltSize(record.aes_strength);
      std::vector<uint8_t> salt(salt_size);
      uint8_t password_check[kAesPasswordCheckSize];
      ZORCRATE_RETURN_IF_ERROR(source_->ReadExact(salt.data(), salt.size()));
      ZORCRATE_RETURN_IF_ERROR(
          source_->ReadExact(password_check, sizeof(password_check)));
      crypto_overhead = salt_size + kAesPasswordCheckSize + kAesAuthCodeSize;

      aes = std::make_unique<AesDecryptor>();
      ZORCRATE_RETURN_IF_ERROR(aes->Start(password.value(), record.aes_strength,
                                     salt.data(), password_check));
    }
  }

  if (record.compressed_size < crypto_overhead) {
    return Fail(Error::kBadFormat,
                "элемент \"" + entry.path +
                    "\" короче, чем требует его шифрование");
  }

  // Поток расшифровки оборачивает чтение: распаковщик получает уже
  // открытые данные и о шифровании не знает.
  class DecryptingReader : public Reader {
   public:
    DecryptingReader(Reader* source, LegacyDecryptor* legacy,
                     AesDecryptor* aes)
        : source_(source), legacy_(legacy), aes_(aes) {}

    Result<size_t> Read(void* buffer, size_t size) override {
      Result<size_t> got = source_->Read(buffer, size);
      if (!got.ok() || got.value() == 0) return got;

      auto* data = static_cast<uint8_t*>(buffer);
      if (legacy_ != nullptr) legacy_->Decrypt(data, got.value());
      if (aes_ != nullptr) aes_->Decrypt(data, got.value());
      return got;
    }

   private:
    Reader* source_;
    LegacyDecryptor* legacy_;
    AesDecryptor* aes_;
  };

  LimitedReader raw(source_, record.compressed_size - crypto_overhead);
  DecryptingReader decrypting(&raw, legacy.get(), aes.get());

  // Распаковщик читает либо напрямую, либо через расшифровку.
  Reader& limited = (record.encryption == EntryRecord::Encryption::kNone)
                        ? static_cast<Reader&>(raw)
                        : static_cast<Reader&>(decrypting);

  if (actual_method == method::kStore) {
    // Без сжатия размеры обязаны совпадать — с поправкой на служебные
    // байты шифрования, которые входят в сжатый размер.
    if (record.compressed_size - crypto_overhead != entry.size) {
      return Fail(Error::kBadFormat,
                  "элемент \"" + entry.path +
                      "\" хранится без сжатия, но его размеры не совпадают");
    }
    std::vector<uint8_t> buffer(1024 * 1024);
    uint64_t left = entry.size;
    while (left > 0) {
      const size_t chunk =
          static_cast<size_t>(std::min<uint64_t>(left, buffer.size()));
      Result<size_t> got = limited.Read(buffer.data(), chunk);
      if (!got.ok()) return got.status();
      if (got.value() == 0) {
        return Fail(Error::kUnexpectedEnd,
                    "данные элемента \"" + entry.path + "\" кончились");
      }
      ZORCRATE_RETURN_IF_ERROR(counter.Write(buffer.data(), got.value()));
      left -= got.value();
    }
  } else if (actual_method == method::kDeflate ||
             actual_method == method::kDeflate64) {
    InflateOptions inflate_options;
    inflate_options.wrapper = DeflateWrapper::kRaw;
    // Deflate64 — не надстройка: один и тот же поток в двух режимах даёт
    // разное, поэтому режим задаётся полем метода, а не угадывается.
    inflate_options.deflate64 = actual_method == method::kDeflate64;
    // Предел вывода: заявленный размер. Так распаковка остановится, если
    // данные пытаются развернуться в большее, чем обещано в оглавлении.
    inflate_options.output_limit = entry.size;

    Result<InflateStats> stats = Inflate(&limited, &counter, inflate_options);
    if (!stats.ok()) return stats.status();
  } else if (actual_method == method::kBzip2) {
    auto decoder = Bzip2Decoder::Create(&limited);
    if (!decoder.ok()) return decoder.status();
    ZORCRATE_RETURN_IF_ERROR(CopyExactly(decoder.value().get(), &counter,
                                    entry.size, entry.path));
#if ZORCRATE_HAVE_LZMA
  } else if (actual_method == method::kLzma) {
    // В zip перед потоком LZMA лежит свой заголовок: две версии
    // упаковщика и длина свойств. Сами свойства — те же пять байт, что и
    // везде.
    uint8_t header[4] = {};
    ZORCRATE_RETURN_IF_ERROR(limited.ReadExact(header, sizeof(header)));
    const size_t properties_size =
        static_cast<size_t>(header[2]) | (static_cast<size_t>(header[3]) << 8);
    if (properties_size == 0 || properties_size > 32) {
      return Fail(Error::kBadFormat,
                  "элемент \"" + entry.path +
                      "\": в заголовке LZMA неправдоподобная длина свойств");
    }
    std::vector<uint8_t> properties(properties_size);
    ZORCRATE_RETURN_IF_ERROR(limited.ReadExact(properties.data(), properties_size));

    auto decoder = LzmaDecoder::Create(
        &limited, LzmaDecoder::Variant::kLzma, properties.data(),
        properties.size(), entry.size, options_.common.limits.max_dictionary_size);
    if (!decoder.ok()) return decoder.status();
    ZORCRATE_RETURN_IF_ERROR(CopyExactly(decoder.value().get(), &counter,
                                    entry.size, entry.path));
#endif
  } else {
    return Fail(Error::kUnsupportedMethod,
                "элемент \"" + entry.path + "\" сжат методом " +
                    MethodName(actual_method) +
                    ", который пока не поддерживается");
  }

  // Код целостности AES: единственная настоящая проверка пароля. Двух
  // байтов в начале хватает лишь на отсев явно неверных.
  if (aes != nullptr) {
    uint8_t stored_code[kAesAuthCodeSize];
    ZORCRATE_RETURN_IF_ERROR(source_->ReadExact(stored_code, sizeof(stored_code)));
    ZORCRATE_RETURN_IF_ERROR(aes->Verify(stored_code));
  }

  if (counter.written() != entry.size) {
    return Fail(Error::kBadFormat,
                "элемент \"" + entry.path + "\": распаковано " +
                    std::to_string(counter.written()) +
                    " байт вместо объявленных " +
                    std::to_string(entry.size));
  }

  // При шифровании WinZip контрольная сумма может быть нулевой: её роль
  // выполняет код целостности, уже проверенный выше.
  const bool crc_meaningful =
      record.has_crc &&
      !(aes != nullptr && record.crc32 == 0);
  if (crc_meaningful && counter.crc() != record.crc32) {
    return Fail(Error::kCrcMismatch,
                "элемент \"" + entry.path +
                    "\" повреждён: контрольная сумма не совпадает");
  }

  return Status::Ok();
}

Result<std::string> ZipReader::ReadLinkTarget(size_t index) {
  if (index >= records_.size()) {
    return Fail(Error::kInvalidArgument,
                "элемент " + std::to_string(index) + " вне архива");
  }

  const Entry& entry = records_[index].entry;
  if (entry.kind != EntryKind::kSymlink &&
      entry.kind != EntryKind::kHardLink) {
    return std::string();
  }

  // Путь не бывает длиннее предела файловой системы; большее значение
  // означает, что это не ссылка, а что-то другое.
  constexpr uint64_t kMaxLinkLength = 64 * 1024;
  if (entry.size > kMaxLinkLength) {
    return Fail(Error::kBadFormat,
                "цель ссылки \"" + entry.path + "\" неправдоподобно велика");
  }

  MemoryWriter out;
  uint64_t done = 0;
  ZORCRATE_RETURN_IF_ERROR(ExtractOneEntry(index, &out, nullptr, &done, entry.size));

  const std::vector<uint8_t>& bytes = out.data();
  return std::string(bytes.begin(), bytes.end());
}

Status ZipReader::Extract(const std::vector<size_t>& indices,
                          ExtractSink* sink) {
  if (sink == nullptr) return Fail(Error::kInvalidArgument, "приёмник не задан");

  std::vector<size_t> targets = indices.empty() ? AllIndices() : indices;

  // Распаковка по возрастанию смещения: так чтение идёт по файлу вперёд, что
  // существенно быстрее на механических дисках и при чтении по сети.
  std::sort(targets.begin(), targets.end(),
            [this](size_t left, size_t right) {
              return records_[left].local_offset < records_[right].local_offset;
            });

  const uint64_t total = TotalUnpackedSize(targets);
  uint64_t done = 0;

  for (const size_t index : targets) {
    if (index >= records_.size()) {
      return Fail(Error::kInvalidArgument,
                  "элемент " + std::to_string(index) + " вне архива");
    }

    const Entry& entry = records_[index].entry;

    Result<Writer*> writer = sink->BeginEntry(index, entry);
    if (!writer.ok()) return writer.status();

    Status result = Status::Ok();
    if (entry.has_content()) {
      if (writer.value() != nullptr) {
        result = ExtractOneEntry(index, writer.value(), sink, &done, total);
      } else {
        // Элемент пропущен приёмником: в ZIP файлы не связаны между собой,
        // поэтому его данные можно просто не читать.
        done += entry.size;
        if (!sink->ReportProgress(done, total)) {
          return Fail(Error::kCancelled, "операция прервана");
        }
      }
    }

    ZORCRATE_RETURN_IF_ERROR(sink->EndEntry(index, entry, result));

    if (!result.ok() && !options_.common.tolerate_errors) return result;
  }
  return Status::Ok();
}

}  // namespace

// --------------------------------------------------------------------------

const char* MethodName(uint16_t method_id) {
  switch (method_id) {
    case method::kStore:      return "Store";
    case method::kShrink:     return "Shrink";
    case method::kReduce1:
    case method::kReduce2:
    case method::kReduce3:
    case method::kReduce4:    return "Reduce";
    case method::kImplode:    return "Implode";
    case method::kDeflate:    return "Deflate";
    case method::kDeflate64:  return "Deflate64";
    case method::kDclImplode: return "DCL Implode";
    case method::kBzip2:      return "BZip2";
    case method::kLzma:       return "LZMA";
    case method::kIbmTerse:   return "TERSE";
    case method::kIbmLz77:    return "LZ77";
    case method::kZstdDeprecated:
    case method::kZstd:       return "Zstandard";
    case method::kMp3:        return "MP3";
    case method::kXz:         return "XZ";
    case method::kJpeg:       return "JPEG";
    case method::kWavPack:    return "WavPack";
    case method::kPpmd:       return "PPMd";
    case method::kAesEncrypted: return "AES";
    default:                  return "неизвестный";
  }
}

bool IsMethodSupported(uint16_t method_id) {
  switch (method_id) {
    case method::kStore:
    case method::kDeflate:
    case method::kDeflate64:
    case method::kBzip2:
      return true;
#if ZORCRATE_HAVE_LZMA
    case method::kLzma:
      return true;
#endif
    default:
      return false;
  }
}

bool LooksLikeZip(const uint8_t* data, size_t size) {
  if (data == nullptr || size < 4) return false;
  const uint32_t signature = ReadLe32(data);
  // Пустой архив начинается прямо с записи конца.
  return signature == kLocalHeaderSignature ||
         signature == kEndOfCentralDirSignature ||
         signature == kCentralHeaderSignature;
}

Result<ArchiveReaderPtr> Open(SeekableReader* source,
                              const ZipOpenOptions& options) {
  if (source == nullptr) {
    return Fail(Error::kInvalidArgument, "источник данных не задан");
  }

  auto reader = std::make_unique<ZipReader>(source, options);
  ZORCRATE_RETURN_IF_ERROR(reader->Load());
  return ArchiveReaderPtr(std::move(reader));
}

Result<ArchiveReaderPtr> Open(SeekableReader* source,
                              const OpenOptions& options) {
  ZipOpenOptions zip_options;
  zip_options.common = options;
  return Open(source, zip_options);
}

}  // namespace zorcrate::zip
