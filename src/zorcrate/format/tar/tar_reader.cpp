#include "tar_reader.h"

#include <algorithm>
#include <cstring>

#include "zorcrate/archive/path.h"

namespace zorcrate::tar {
namespace {

constexpr size_t kBlockSize = 512;

// Разметка заголовка. Смещения заданы стандартом и одинаковы во всех
// разновидностях формата.
constexpr size_t kOffName     = 0;    constexpr size_t kLenName     = 100;
constexpr size_t kOffMode     = 100;  constexpr size_t kLenMode     = 8;
constexpr size_t kOffUid      = 108;  constexpr size_t kLenUid      = 8;
constexpr size_t kOffGid      = 116;  constexpr size_t kLenGid      = 8;
constexpr size_t kOffSize     = 124;  constexpr size_t kLenSize     = 12;
constexpr size_t kOffMtime    = 136;  constexpr size_t kLenMtime    = 12;
constexpr size_t kOffChecksum = 148;  constexpr size_t kLenChecksum = 8;
constexpr size_t kOffTypeFlag = 156;
constexpr size_t kOffLinkName = 157;  constexpr size_t kLenLinkName = 100;
constexpr size_t kOffMagic    = 257;  constexpr size_t kLenMagic    = 6;
constexpr size_t kOffVersion  = 263;
constexpr size_t kOffUname    = 265;  constexpr size_t kLenUname    = 32;
constexpr size_t kOffGname    = 297;  constexpr size_t kLenGname    = 32;
constexpr size_t kOffPrefix   = 345;  constexpr size_t kLenPrefix   = 155;

// Типы записей.
constexpr char kTypeRegularAlt   = '\0';  // v7 обозначал файл нулём
constexpr char kTypeRegular      = '0';
constexpr char kTypeHardLink     = '1';
constexpr char kTypeSymlink      = '2';
constexpr char kTypeCharDevice   = '3';
constexpr char kTypeBlockDevice  = '4';
constexpr char kTypeDirectory    = '5';
constexpr char kTypeFifo         = '6';
constexpr char kTypeContiguous   = '7';
constexpr char kTypePaxExtended  = 'x';   // относится к следующей записи
constexpr char kTypePaxGlobal    = 'g';   // относится ко всем последующим
constexpr char kTypeGnuLongName  = 'L';
constexpr char kTypeGnuLongLink  = 'K';

// Защита от бесконечного роста служебных записей: длинное имя или набор
// атрибутов PAX в честном архиве не бывает больше нескольких килобайт.
constexpr uint64_t kMaxMetadataRecord = 1024 * 1024;

std::string FieldToString(const uint8_t* header, size_t offset, size_t length) {
  const auto* begin = reinterpret_cast<const char*>(header + offset);
  // Поля дополняются нулями, но старые архиваторы дополняли пробелами.
  size_t actual = 0;
  while (actual < length && begin[actual] != '\0') ++actual;
  while (actual > 0 && begin[actual - 1] == ' ') --actual;
  return std::string(begin, actual);
}

// Числовое поле: восьмеричный текст либо двоичное значение со старшим битом.
Result<uint64_t> ParseNumeric(const uint8_t* header, size_t offset,
                              size_t length) {
  const uint8_t* field = header + offset;

  // GNU base-256: старший бит первого байта означает двоичную запись.
  // Без этого размеры больше 8 ГБ и время после 2242 года не читаются.
  if ((field[0] & 0x80) != 0) {
    // Знак в дополнительном коде; отрицательные значения бывают только у
    // времени, размеры и права всегда положительны.
    const bool negative = (field[0] & 0x40) != 0;
    uint64_t value = negative ? ~uint64_t{0} : 0;
    for (size_t i = 0; i < length; ++i) {
      const uint8_t byte = (i == 0) ? (field[i] & 0x3F) : field[i];
      value = (value << 8) | byte;
    }
    return value;
  }

  // Восьмеричный текст с возможными пробелами и нулями по краям.
  uint64_t value = 0;
  bool any_digit = false;
  for (size_t i = 0; i < length; ++i) {
    const char c = static_cast<char>(field[i]);
    if (c == ' ' || c == '\0') {
      if (any_digit) break;  // хвостовое дополнение
      continue;              // ведущее дополнение
    }
    if (c < '0' || c > '7') {
      return Fail(Error::kBadFormat,
                  std::string("в числовом поле заголовка tar недопустимый "
                              "символ '") + c + "'");
    }
    // Проверка переполнения: поле шириной 12 символов вмещает 36 бит, но
    // повреждённый архив может содержать что угодно.
    if (value > (UINT64_MAX >> 3)) {
      return Fail(Error::kBadFormat, "числовое поле заголовка tar переполнено");
    }
    value = (value << 3) | static_cast<uint64_t>(c - '0');
    any_digit = true;
  }
  return value;
}

// Контрольная сумма заголовка: сумма всех байт, причём поле суммы считается
// заполненным пробелами. Единственный способ отличить заголовок от мусора.
bool ChecksumMatches(const uint8_t* header) {
  uint32_t unsigned_sum = 0;
  int32_t signed_sum = 0;

  for (size_t i = 0; i < kBlockSize; ++i) {
    const uint8_t byte =
        (i >= kOffChecksum && i < kOffChecksum + kLenChecksum) ? ' ' : header[i];
    unsigned_sum += byte;
    signed_sum += static_cast<int8_t>(byte);
  }

  const Result<uint64_t> stored =
      ParseNumeric(header, kOffChecksum, kLenChecksum);
  if (!stored.ok()) return false;

  // Некоторые старые реализации считали сумму со знаком, поэтому принимаем
  // оба варианта.
  return stored.value() == unsigned_sum ||
         stored.value() == static_cast<uint64_t>(signed_sum);
}

bool IsZeroBlock(const uint8_t* block) {
  for (size_t i = 0; i < kBlockSize; ++i) {
    if (block[i] != 0) return false;
  }
  return true;
}

uint64_t RoundUpToBlock(uint64_t size) {
  const uint64_t remainder = size % kBlockSize;
  return remainder == 0 ? size : size + (kBlockSize - remainder);
}

EntryKind KindFromTypeFlag(char type_flag) {
  switch (type_flag) {
    case kTypeDirectory:   return EntryKind::kDirectory;
    case kTypeSymlink:     return EntryKind::kSymlink;
    case kTypeHardLink:    return EntryKind::kHardLink;
    case kTypeCharDevice:
    case kTypeBlockDevice:
    case kTypeFifo:        return EntryKind::kSpecial;
    case kTypeRegular:
    case kTypeRegularAlt:
    case kTypeContiguous:
    default:               return EntryKind::kFile;
  }
}

// Атрибуты из записи PAX. Значения перекрывают поля заголовка.
struct PaxAttributes {
  std::string path;
  std::string link_path;
  std::optional<uint64_t> size;
  std::optional<Timestamp> mtime;
  std::optional<Timestamp> atime;
  std::optional<Timestamp> ctime;
  std::optional<uint32_t> uid;
  std::optional<uint32_t> gid;

  void Clear() { *this = PaxAttributes(); }
  bool empty() const {
    return path.empty() && link_path.empty() && !size && !mtime && !atime &&
           !ctime && !uid && !gid;
  }
};

// Время PAX задаётся десятичным числом секунд с дробной частью:
// "mtime=1700000000.123456789".
Timestamp ParsePaxTime(const std::string& text) {
  Timestamp result;
  const size_t dot = text.find('.');
  const std::string seconds_part = text.substr(0, dot);

  result.unix_seconds = 0;
  bool negative = false;
  size_t i = 0;
  if (!seconds_part.empty() && (seconds_part[0] == '-' || seconds_part[0] == '+')) {
    negative = seconds_part[0] == '-';
    i = 1;
  }
  for (; i < seconds_part.size(); ++i) {
    const char c = seconds_part[i];
    if (c < '0' || c > '9') break;
    result.unix_seconds = result.unix_seconds * 10 + (c - '0');
  }
  if (negative) result.unix_seconds = -result.unix_seconds;

  result.precision = Timestamp::Precision::kSecond;

  if (dot != std::string::npos) {
    // Дробную часть дополняем до девяти знаков, чтобы получить наносекунды.
    std::string fraction = text.substr(dot + 1);
    size_t digits = 0;
    while (digits < fraction.size() && fraction[digits] >= '0' &&
           fraction[digits] <= '9') {
      ++digits;
    }
    fraction.resize(digits);
    if (!fraction.empty()) {
      const size_t significant = fraction.size();
      fraction.resize(9, '0');
      uint32_t nanos = 0;
      for (const char c : fraction) {
        nanos = nanos * 10 + static_cast<uint32_t>(c - '0');
      }
      result.nanoseconds = nanos;
      result.precision = significant > 6 ? Timestamp::Precision::kNanosecond
                       : significant > 3 ? Timestamp::Precision::kMicrosecond
                                         : Timestamp::Precision::kMillisecond;
    }
  }
  return result;
}

// Записи PAX: "<длина> <ключ>=<значение>\n", где длина включает саму себя.
Status ParsePaxRecords(const std::string& data, PaxAttributes* out,
                       std::vector<std::string>* warnings) {
  size_t pos = 0;
  while (pos < data.size()) {
    // Длина записи.
    size_t space = data.find(' ', pos);
    if (space == std::string::npos) {
      return Fail(Error::kBadFormat, "запись PAX без разделителя длины");
    }

    uint64_t record_length = 0;
    for (size_t i = pos; i < space; ++i) {
      const char c = data[i];
      if (c < '0' || c > '9') {
        return Fail(Error::kBadFormat, "нечисловая длина записи PAX");
      }
      record_length = record_length * 10 + static_cast<uint64_t>(c - '0');
      if (record_length > data.size()) break;
    }

    // Длина обязана покрывать хотя бы саму запись и не выходить за данные.
    if (record_length <= space - pos || pos + record_length > data.size()) {
      return Fail(Error::kBadFormat,
                  "длина записи PAX не согласуется с данными");
    }

    const std::string record =
        data.substr(space + 1, pos + record_length - space - 2);
    pos += record_length;

    const size_t eq = record.find('=');
    if (eq == std::string::npos) {
      if (warnings) warnings->push_back("запись PAX без знака равенства");
      continue;
    }

    const std::string key = record.substr(0, eq);
    const std::string value = record.substr(eq + 1);

    if (key == "path") {
      out->path = value;
    } else if (key == "linkpath") {
      out->link_path = value;
    } else if (key == "size") {
      uint64_t size = 0;
      bool valid = !value.empty();
      for (const char c : value) {
        if (c < '0' || c > '9') {
          valid = false;
          break;
        }
        size = size * 10 + static_cast<uint64_t>(c - '0');
      }
      if (valid) out->size = size;
    } else if (key == "mtime") {
      out->mtime = ParsePaxTime(value);
    } else if (key == "atime") {
      out->atime = ParsePaxTime(value);
    } else if (key == "ctime") {
      out->ctime = ParsePaxTime(value);
    }
    // Прочие ключи (uname, gname, SCHILY.*, LIBARCHIVE.*) не нужны для
    // распаковки и пропускаются молча.
  }
  return Status::Ok();
}

// --------------------------------------------------------------------------
// Читатель
// --------------------------------------------------------------------------

class TarReader : public ArchiveReader {
 public:
  TarReader(SeekableReader* source, const OpenOptions& options)
      : source_(source), options_(options), tracker_(options.limits) {}

  Status Scan();

  const ArchiveInfo& info() const override { return info_; }
  size_t EntryCount() const override { return entries_.size(); }
  const Entry& EntryAt(size_t index) const override { return entries_[index]; }

  Status Extract(const std::vector<size_t>& indices,
                 ExtractSink* sink) override;

 private:
  // Смещение данных элемента в архиве.
  struct Location {
    uint64_t data_offset = 0;
    uint64_t data_size = 0;
  };

  Result<std::string> ReadMetadataRecord(uint64_t size);
  Status CopyEntryData(const Location& location, Writer* out,
                       ExtractSink* sink, uint64_t* done, uint64_t total);

  SeekableReader* source_;
  OpenOptions options_;
  LimitTracker tracker_;
  ArchiveInfo info_;
  std::vector<Entry> entries_;
  std::vector<Location> locations_;
};

Result<std::string> TarReader::ReadMetadataRecord(uint64_t size) {
  if (size > kMaxMetadataRecord) {
    return Fail(Error::kBadFormat,
                "служебная запись tar подозрительно велика: " +
                    std::to_string(size) + " байт");
  }
  std::string data(static_cast<size_t>(size), '\0');
  ZORCRATE_RETURN_IF_ERROR(source_->ReadExact(data.data(), data.size()));
  // Данные дополнены до границы блока.
  const uint64_t padding = RoundUpToBlock(size) - size;
  if (padding > 0) ZORCRATE_RETURN_IF_ERROR(source_->Skip(padding));
  return data;
}

Status TarReader::Scan() {
  info_.format_name = "tar";

  uint8_t header[kBlockSize];
  // Длинные имена GNU и атрибуты PAX описывают СЛЕДУЮЩУЮ запись, поэтому
  // переносятся между итерациями.
  std::string pending_long_name;
  std::string pending_long_link;
  PaxAttributes pending_pax;
  PaxAttributes global_pax;

  size_t consecutive_zero_blocks = 0;

  for (;;) {
    const uint64_t header_offset = source_->Position();

    // Конец архива — два нулевых блока, но многие архиваторы дополняют файл
    // нулями до размера записи на ленту, поэтому хвост может быть длиннее.
    if (header_offset + kBlockSize > source_->Size()) {
      const uint64_t tail = source_->Size() - header_offset;
      if (tail != 0) {
        // Неполный блок в конце означает обрыв: место заголовка есть, но
        // данных на него не хватает. Молчать об этом нельзя — пользователь
        // решит, что получил архив целиком.
        const std::string message =
            "архив обрывается: в конце неполный блок (" +
            std::to_string(tail) + " из " + std::to_string(kBlockSize) +
            " байт)";
        if (!options_.tolerate_errors) {
          return Fail(Error::kUnexpectedEnd, message);
        }
        info_.warnings.push_back(message);
      } else if (consecutive_zero_blocks < 2 && !entries_.empty()) {
        // Завершающих нулевых блоков нет. Так бывает у архивов, собранных
        // потоково, поэтому это не ошибка, но стоит упоминания.
        info_.warnings.push_back(
            "архив не завершён нулевыми блоками");
      }
      break;
    }

    Status read_status = source_->ReadExact(header, kBlockSize);
    if (!read_status.ok()) {
      if (options_.tolerate_errors) {
        info_.warnings.push_back("архив обрывается на смещении " +
                                 std::to_string(header_offset));
        break;
      }
      return read_status;
    }

    if (IsZeroBlock(header)) {
      if (++consecutive_zero_blocks >= 2) break;  // корректный конец архива
      continue;
    }
    consecutive_zero_blocks = 0;

    if (!ChecksumMatches(header)) {
      const std::string message =
          "неверная контрольная сумма заголовка tar на смещении " +
          std::to_string(header_offset);
      if (options_.tolerate_errors) {
        info_.warnings.push_back(message);
        break;  // дальше структура неизвестна, продолжать разбор нельзя
      }
      return Fail(Error::kBadFormat, message);
    }

    const char type_flag = static_cast<char>(header[kOffTypeFlag]);

    Result<uint64_t> declared_size = ParseNumeric(header, kOffSize, kLenSize);
    if (!declared_size.ok()) return declared_size.status();
    uint64_t data_size = declared_size.value();

    // Служебные записи: читаем и применяем к следующему элементу.
    if (type_flag == kTypeGnuLongName || type_flag == kTypeGnuLongLink) {
      Result<std::string> record = ReadMetadataRecord(data_size);
      if (!record.ok()) return record.status();
      // Имя записано со завершающим нулём, который в строку не входит.
      std::string name = record.value();
      const size_t nul = name.find('\0');
      if (nul != std::string::npos) name.resize(nul);

      if (type_flag == kTypeGnuLongName) {
        pending_long_name = std::move(name);
      } else {
        pending_long_link = std::move(name);
      }
      continue;
    }

    if (type_flag == kTypePaxExtended || type_flag == kTypePaxGlobal) {
      Result<std::string> record = ReadMetadataRecord(data_size);
      if (!record.ok()) return record.status();

      PaxAttributes parsed;
      Status pax_status =
          ParsePaxRecords(record.value(), &parsed, &info_.warnings);
      if (!pax_status.ok()) {
        if (!options_.tolerate_errors) return pax_status;
        info_.warnings.push_back(pax_status.message());
      } else if (type_flag == kTypePaxGlobal) {
        global_pax = parsed;
      } else {
        pending_pax = parsed;
      }
      continue;
    }

    // Обычная запись.
    Entry entry;
    entry.kind = KindFromTypeFlag(type_flag);

    // Имя: приоритет у PAX, затем длинное имя GNU, затем prefix + name.
    if (!pending_pax.path.empty()) {
      entry.path = pending_pax.path;
    } else if (!pending_long_name.empty()) {
      entry.path = pending_long_name;
    } else {
      const std::string name = FieldToString(header, kOffName, kLenName);
      const std::string magic = FieldToString(header, kOffMagic, kLenMagic);
      // Поле prefix появилось в ustar; в архивах v7 на его месте мусор.
      if (magic == "ustar") {
        const std::string prefix =
            FieldToString(header, kOffPrefix, kLenPrefix);
        entry.path = prefix.empty() ? name : prefix + "/" + name;
      } else {
        entry.path = name;
      }
    }

    if (entry.path.size() > options_.limits.max_path_length) {
      const std::string message = "путь элемента tar длиннее допустимого";
      if (!options_.tolerate_errors) {
        return Fail(Error::kLimitExceeded, message);
      }
      info_.warnings.push_back(message);
      entry.path.resize(options_.limits.max_path_length);
    }

    // Каталог в tar принято записывать с завершающим слэшем.
    if (!entry.path.empty() && entry.path.back() == '/') {
      entry.kind = EntryKind::kDirectory;
      entry.path.pop_back();
    }

    if (!pending_pax.link_path.empty()) {
      entry.link_target = pending_pax.link_path;
    } else if (!pending_long_link.empty()) {
      entry.link_target = pending_long_link;
    } else {
      entry.link_target = FieldToString(header, kOffLinkName, kLenLinkName);
    }

    // Размер из PAX перекрывает поле заголовка: именно так записываются
    // файлы больше 8 ГБ.
    if (pending_pax.size) data_size = *pending_pax.size;

    // У каталогов и ссылок поле размера иногда заполнено мусором, данных за
    // ними нет.
    if (entry.kind == EntryKind::kDirectory ||
        entry.kind == EntryKind::kSymlink ||
        entry.kind == EntryKind::kHardLink ||
        entry.kind == EntryKind::kSpecial) {
      data_size = 0;
    }

    entry.size = data_size;
    entry.packed_size = data_size;  // tar не сжимает
    entry.method = "Store";

    ZORCRATE_RETURN_IF_ERROR(tracker_.CheckEntrySize(entry.size));

    Result<uint64_t> mode = ParseNumeric(header, kOffMode, kLenMode);
    if (mode.ok()) {
      entry.unix_mode = static_cast<uint32_t>(mode.value() & 0xFFFF);
    }

    if (pending_pax.mtime) {
      entry.modified = *pending_pax.mtime;
    } else if (global_pax.mtime) {
      entry.modified = *global_pax.mtime;
    } else {
      Result<uint64_t> mtime = ParseNumeric(header, kOffMtime, kLenMtime);
      if (mtime.ok()) {
        Timestamp stamp;
        stamp.unix_seconds = static_cast<int64_t>(mtime.value());
        stamp.precision = Timestamp::Precision::kSecond;
        entry.modified = stamp;
      }
    }
    if (pending_pax.atime) entry.accessed = *pending_pax.atime;
    if (pending_pax.ctime) entry.created = *pending_pax.ctime;

    const uint64_t data_offset = source_->Position();

    // Заявленный размер не должен выходить за пределы файла.
    if (data_size > source_->Size() - data_offset) {
      const std::string message =
          "элемент \"" + entry.path + "\" объявляет " +
          std::to_string(data_size) + " байт, но до конца архива осталось " +
          std::to_string(source_->Size() - data_offset);
      if (!options_.tolerate_errors) {
        return Fail(Error::kUnexpectedEnd, message);
      }
      info_.warnings.push_back(message);
      data_size = source_->Size() - data_offset;
      entry.size = data_size;
      entry.packed_size = data_size;
    }

    Location location;
    location.data_offset = data_offset;
    location.data_size = data_size;

    entries_.push_back(std::move(entry));
    locations_.push_back(location);

    ZORCRATE_RETURN_IF_ERROR(tracker_.CheckEntryCount(entries_.size()));

    pending_long_name.clear();
    pending_long_link.clear();
    pending_pax.Clear();

    // Данные дополнены нулями до границы блока.
    const uint64_t advance = RoundUpToBlock(data_size);
    if (advance > 0) {
      Status skip_status = source_->Seek(data_offset + advance);
      if (!skip_status.ok()) {
        if (options_.tolerate_errors) {
          info_.warnings.push_back("архив обрывается внутри элемента");
          break;
        }
        return skip_status;
      }
    }
  }

  if (entries_.empty() && info_.warnings.empty()) {
    return Fail(Error::kNotArchive, "в tar не найдено ни одного элемента");
  }
  return Status::Ok();
}

Status TarReader::CopyEntryData(const Location& location, Writer* out,
                                ExtractSink* sink, uint64_t* done,
                                uint64_t total) {
  ZORCRATE_RETURN_IF_ERROR(source_->Seek(location.data_offset));

  std::vector<uint8_t> buffer(64 * 1024);
  uint64_t left = location.data_size;

  while (left > 0) {
    const size_t chunk =
        static_cast<size_t>(std::min<uint64_t>(left, buffer.size()));
    Result<size_t> got = source_->Read(buffer.data(), chunk);
    if (!got.ok()) return got.status();
    if (got.value() == 0) {
      return Fail(Error::kUnexpectedEnd,
                  "данные элемента tar кончились раньше заявленного размера");
    }

    if (out != nullptr) {
      ZORCRATE_RETURN_IF_ERROR(out->Write(buffer.data(), got.value()));
    }

    left -= got.value();
    *done += got.value();
    ZORCRATE_RETURN_IF_ERROR(tracker_.AddUnpacked(got.value()));

    if (sink != nullptr && !sink->ReportProgress(*done, total)) {
      return Fail(Error::kCancelled, "операция прервана");
    }
  }
  return Status::Ok();
}

Status TarReader::Extract(const std::vector<size_t>& indices,
                          ExtractSink* sink) {
  if (sink == nullptr) return Fail(Error::kInvalidArgument, "приёмник не задан");

  const std::vector<size_t> targets = indices.empty() ? AllIndices() : indices;
  const uint64_t total = TotalUnpackedSize(targets);
  uint64_t done = 0;

  for (const size_t index : targets) {
    if (index >= entries_.size()) {
      return Fail(Error::kInvalidArgument,
                  "элемент " + std::to_string(index) + " вне архива");
    }

    const Entry& entry = entries_[index];

    Result<Writer*> writer = sink->BeginEntry(index, entry);
    if (!writer.ok()) return writer.status();

    Status result = Status::Ok();
    if (entry.has_content() && writer.value() != nullptr) {
      result = CopyEntryData(locations_[index], writer.value(), sink, &done,
                             total);
    } else if (entry.has_content()) {
      // Элемент пропущен приёмником: данные всё равно нужно засчитать в
      // прогресс, но читать их незачем.
      done += entry.size;
      if (!sink->ReportProgress(done, total)) {
        return Fail(Error::kCancelled, "операция прервана");
      }
    }

    ZORCRATE_RETURN_IF_ERROR(sink->EndEntry(index, entry, result));

    // Ошибка на одном элементе не обязана прекращать всю распаковку: это
    // решает приёмник, возвращая ошибку из EndEntry.
    if (!result.ok() && !options_.tolerate_errors) return result;
  }
  return Status::Ok();
}

}  // namespace

bool LooksLikeTar(const uint8_t* data, size_t size) {
  if (data == nullptr || size < kBlockSize) return false;

  // Метка ustar — надёжный признак, но архивы v7 её не имеют, поэтому
  // дополнительно принимаем верную контрольную сумму заголовка.
  const std::string magic = FieldToString(data, kOffMagic, kLenMagic);
  if (magic == "ustar") return true;

  return ChecksumMatches(data);
}

Result<ArchiveReaderPtr> Open(SeekableReader* source,
                              const OpenOptions& options) {
  if (source == nullptr) {
    return Fail(Error::kInvalidArgument, "источник данных не задан");
  }

  auto reader = std::make_unique<TarReader>(source, options);
  ZORCRATE_RETURN_IF_ERROR(source->Seek(0));
  ZORCRATE_RETURN_IF_ERROR(reader->Scan());
  return ArchiveReaderPtr(std::move(reader));
}

}  // namespace zorcrate::tar
