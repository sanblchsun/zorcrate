#include "iso_reader.h"

#include <algorithm>
#include <cstring>
#include <map>
#include <memory>
#include <set>
#include <vector>

#include "zorcrate/archive/limits.h"
#include "zorcrate/io/stream.h"

namespace zorcrate::iso {
namespace {

constexpr uint32_t kSectorSize = 2048;
constexpr uint64_t kFirstDescriptorOffset = 16 * kSectorSize;   // 32 КБ
constexpr uint8_t kIdentifier[5] = {'C', 'D', '0', '0', '1'};

constexpr uint8_t kDescriptorPrimary = 1;
constexpr uint8_t kDescriptorSupplementary = 2;
constexpr uint8_t kDescriptorTerminator = 255;

constexpr uint8_t kFlagDirectory = 0x02;
constexpr uint8_t kFlagMultiExtent = 0x80;

// Числа записаны дважды — сначала младшим байтом вперёд, потом старшим.
// Так диск читается и на той, и на другой архитектуре без перестановки.
// Берём первую половину: вторая существует для машин, которых давно нет.
uint32_t ReadBoth32(const uint8_t* data) { return ReadLe32(data); }
uint16_t ReadBoth16(const uint8_t* data) { return ReadLe16(data); }

// Дата записи: семь однобайтовых полей, год отсчитывается от 1900.
std::optional<Timestamp> ReadRecordingTime(const uint8_t* data) {
  if (data[0] == 0 && data[1] == 0 && data[2] == 0) return std::nullopt;

  const int year = 1900 + data[0];
  const int month = data[1];
  const int day = data[2];
  const int hour = data[3];
  const int minute = data[4];
  const int second = data[5];
  const int zone = static_cast<int8_t>(data[6]);   // по 15 минут

  if (month < 1 || month > 12 || day < 1 || day > 31) return std::nullopt;

  // Дни от начала эпохи по формуле Говарда Хиннанта: та же, что в dos_time.
  int y = year;
  if (month <= 2) y -= 1;
  const int era = (y >= 0 ? y : y - 399) / 400;
  const unsigned year_of_era = static_cast<unsigned>(y - era * 400);
  const unsigned day_of_year = static_cast<unsigned>(
      (153 * (month + (month > 2 ? -3 : 9)) + 2) / 5 + day - 1);
  const unsigned day_of_era =
      year_of_era * 365 + year_of_era / 4 - year_of_era / 100 + day_of_year;
  const int64_t days =
      static_cast<int64_t>(era) * 146097 + static_cast<int64_t>(day_of_era) -
      719468;

  Timestamp stamp;
  stamp.unix_seconds =
      days * 86400 + hour * 3600 + minute * 60 + second - zone * 15 * 60;
  stamp.precision = Timestamp::Precision::kSecond;
  return stamp;
}

// Длинная форма времени Rock Ridge: семнадцать знаков «ГГГГММДДЧЧММССсс»
// и смещение часового пояса.
std::optional<Timestamp> ReadLongTime(const uint8_t* data) {
  auto digits = [data](size_t offset, size_t count) {
    int value = 0;
    for (size_t i = 0; i < count; ++i) {
      const uint8_t c = data[offset + i];
      if (c < '0' || c > '9') return -1;
      value = value * 10 + (c - '0');
    }
    return value;
  };

  const int year = digits(0, 4);
  const int month = digits(4, 2);
  const int day = digits(6, 2);
  if (year < 0 || month < 1 || month > 12 || day < 1 || day > 31) {
    return std::nullopt;
  }

  uint8_t packed[7];
  packed[0] = static_cast<uint8_t>(year - 1900);
  packed[1] = static_cast<uint8_t>(month);
  packed[2] = static_cast<uint8_t>(day);
  packed[3] = static_cast<uint8_t>(std::max(0, digits(8, 2)));
  packed[4] = static_cast<uint8_t>(std::max(0, digits(10, 2)));
  packed[5] = static_cast<uint8_t>(std::max(0, digits(12, 2)));
  packed[6] = data[16];
  return ReadRecordingTime(packed);
}

std::string Utf16BeToUtf8(const uint8_t* data, size_t size) {
  std::string out;
  out.reserve(size / 2);

  const size_t units = size / 2;
  for (size_t i = 0; i < units; ++i) {
    uint32_t code = (static_cast<uint32_t>(data[i * 2]) << 8) | data[i * 2 + 1];

    if (code >= 0xD800 && code <= 0xDBFF && i + 1 < units) {
      const uint32_t low = (static_cast<uint32_t>(data[(i + 1) * 2]) << 8) |
                           data[(i + 1) * 2 + 1];
      if (low >= 0xDC00 && low <= 0xDFFF) {
        code = 0x10000 + ((code - 0xD800) << 10) + (low - 0xDC00);
        ++i;
      } else {
        code = 0xFFFD;
      }
    } else if (code >= 0xD800 && code <= 0xDFFF) {
      code = 0xFFFD;
    }

    if (code < 0x80) {
      out.push_back(static_cast<char>(code));
    } else if (code < 0x800) {
      out.push_back(static_cast<char>(0xC0 | (code >> 6)));
      out.push_back(static_cast<char>(0x80 | (code & 0x3F)));
    } else if (code < 0x10000) {
      out.push_back(static_cast<char>(0xE0 | (code >> 12)));
      out.push_back(static_cast<char>(0x80 | ((code >> 6) & 0x3F)));
      out.push_back(static_cast<char>(0x80 | (code & 0x3F)));
    } else {
      out.push_back(static_cast<char>(0xF0 | (code >> 18)));
      out.push_back(static_cast<char>(0x80 | ((code >> 12) & 0x3F)));
      out.push_back(static_cast<char>(0x80 | ((code >> 6) & 0x3F)));
      out.push_back(static_cast<char>(0x80 | (code & 0x3F)));
    }
  }
  return out;
}

// Имя по стандарту: «README.TXT;1». Номер версии и точку в конце убираем —
// пользователю они ничего не говорят, а в имени файла мешают.
std::string CleanIsoName(const std::string& raw) {
  std::string name = raw;
  const size_t semicolon = name.rfind(';');
  if (semicolon != std::string::npos) name.resize(semicolon);
  if (!name.empty() && name.back() == '.') name.pop_back();
  return name;
}

// --------------------------------------------------------------------------
// Записи каталога
// --------------------------------------------------------------------------

struct RockRidge {
  std::string name;
  bool name_continues = false;
  std::string symlink;
  bool symlink_continues = false;
  std::optional<uint32_t> mode;
  std::optional<Timestamp> modified;
  std::optional<Timestamp> created;
  std::optional<Timestamp> accessed;
  bool relocated = false;

  // Продолжение области в другом секторе.
  uint32_t continuation_block = 0;
  uint32_t continuation_offset = 0;
  uint32_t continuation_length = 0;
};

struct DirectoryRecord {
  uint32_t extent = 0;
  uint32_t length = 0;
  uint8_t flags = 0;
  std::string name;
  std::optional<Timestamp> recorded;
  RockRidge rock;
  bool has_rock = false;
};

// --------------------------------------------------------------------------
// Разбор расширения Rock Ridge
// --------------------------------------------------------------------------

// Записи SUSP лежат в хвосте записи каталога: двухбуквенный признак,
// длина, версия, дальше содержимое. Неизвестные пропускаются по длине —
// именно для этого длина и стоит в начале.
void ParseSystemUse(const uint8_t* data, size_t size, RockRidge* rock,
                    bool* found) {
  size_t position = 0;
  while (position + 4 <= size) {
    const uint8_t* entry = data + position;
    const size_t length = entry[2];
    if (length < 4 || position + length > size) break;

    const uint8_t* payload = entry + 4;
    const size_t payload_size = length - 4;

    if (entry[0] == 'N' && entry[1] == 'M' && payload_size >= 1) {
      // Имя Unix. Может продолжаться в следующей записи.
      const uint8_t flags = payload[0];
      if ((flags & 0x06) == 0) {   // не «.» и не «..»
        rock->name.append(reinterpret_cast<const char*>(payload + 1),
                          payload_size - 1);
      }
      rock->name_continues = (flags & 0x01) != 0;
      *found = true;
    } else if (entry[0] == 'P' && entry[1] == 'X' && payload_size >= 8) {
      rock->mode = ReadBoth32(payload);
      *found = true;
    } else if (entry[0] == 'S' && entry[1] == 'L' && payload_size >= 1) {
      // Символическая ссылка собирается из частей: каждая часть — это один
      // элемент пути, и «..» или «/» кодируются признаками, а не текстом.
      rock->symlink_continues = (payload[0] & 0x01) != 0;
      size_t offset = 1;
      while (offset + 2 <= payload_size) {
        const uint8_t component_flags = payload[offset];
        const size_t component_length = payload[offset + 1];
        if (offset + 2 + component_length > payload_size) break;

        if ((component_flags & 0x02) != 0) {
          rock->symlink += ".";
        } else if ((component_flags & 0x04) != 0) {
          rock->symlink += "..";
        } else if ((component_flags & 0x08) != 0) {
          rock->symlink += "/";
        } else {
          rock->symlink.append(
              reinterpret_cast<const char*>(payload + offset + 2),
              component_length);
        }
        offset += 2 + component_length;
        // Разделитель ставится между частями, но не после корня.
        if (offset + 2 <= payload_size && (component_flags & 0x01) == 0 &&
            (component_flags & 0x08) == 0) {
          rock->symlink += "/";
        }
      }
      *found = true;
    } else if (entry[0] == 'T' && entry[1] == 'F' && payload_size >= 1) {
      const uint8_t flags = payload[0];
      const bool long_form = (flags & 0x80) != 0;
      const size_t stamp_size = long_form ? 17u : 7u;
      size_t offset = 1;

      // Метки идут подряд в порядке битов признака, и пропускать нужно
      // ровно те, которых нет.
      for (int bit = 0; bit < 7; ++bit) {
        if ((flags & (1u << bit)) == 0) continue;
        if (offset + stamp_size > payload_size) break;

        const uint8_t* stamp = payload + offset;
        auto value = long_form ? ReadLongTime(stamp) : ReadRecordingTime(stamp);
        if (bit == 0) rock->created = value;
        if (bit == 1) rock->modified = value;
        if (bit == 2) rock->accessed = value;
        offset += stamp_size;
      }
      *found = true;
    } else if (entry[0] == 'C' && entry[1] == 'E' && payload_size >= 24) {
      rock->continuation_block = ReadBoth32(payload);
      rock->continuation_offset = ReadBoth32(payload + 8);
      rock->continuation_length = ReadBoth32(payload + 16);
      *found = true;
    } else if (entry[0] == 'R' && entry[1] == 'E') {
      // Каталог перенесён в сторону из-за ограничения на глубину.
      rock->relocated = true;
      *found = true;
    } else if (entry[0] == 'S' && entry[1] == 'T') {
      break;   // конец области
    }

    position += length;
  }
}

// --------------------------------------------------------------------------
// Читатель образа
// --------------------------------------------------------------------------

class IsoReader : public ArchiveReader {
 public:
  IsoReader(SeekableReader* source, const OpenOptions& options)
      : source_(source), options_(options) {}

  Status Load();

  const ArchiveInfo& info() const override { return info_; }
  size_t EntryCount() const override { return entries_.size(); }
  const Entry& EntryAt(size_t index) const override { return entries_[index]; }

  Status Extract(const std::vector<size_t>& indices,
                 ExtractSink* sink) override;

  Result<std::string> ReadLinkTarget(size_t index) override {
    if (index >= entries_.size()) {
      return Fail(Error::kInvalidArgument, "номер элемента за пределами образа");
    }
    return entries_[index].link_target;
  }

 private:
  struct Descriptor {
    std::vector<uint8_t> raw;
    bool joliet = false;
  };

  Status ReadSector(uint32_t block, std::vector<uint8_t>* out,
                    uint32_t count = 1);
  Status ReadDescriptors(Descriptor* primary, Descriptor* joliet,
                         bool* joliet_found);
  Status WalkDirectory(uint32_t extent, uint32_t length,
                       const std::string& prefix, bool joliet, int depth);
  Result<DirectoryRecord> ParseRecord(const uint8_t* data, size_t available,
                                      bool joliet);
  Status FinishRockRidge(DirectoryRecord* record);

  SeekableReader* source_;
  OpenOptions options_;
  ArchiveInfo info_;
  std::vector<Entry> entries_;
  std::vector<std::pair<uint64_t, uint64_t>> locations_;   // смещение, длина

  uint32_t block_size_ = kSectorSize;
  uint64_t image_size_ = 0;
  bool use_rock_ridge_ = false;
  std::set<uint32_t> visited_;   // от петель в дереве каталогов
};

Status IsoReader::ReadSector(uint32_t block, std::vector<uint8_t>* out,
                             uint32_t count) {
  const uint64_t offset = static_cast<uint64_t>(block) * block_size_;
  const uint64_t size = static_cast<uint64_t>(count) * block_size_;
  if (offset + size > image_size_) {
    return Fail(Error::kBadFormat, "сектор за пределами образа");
  }
  out->resize(static_cast<size_t>(size));
  return source_->ReadExactAt(offset, out->data(), out->size());
}

Result<DirectoryRecord> IsoReader::ParseRecord(const uint8_t* data,
                                               size_t available, bool joliet) {
  DirectoryRecord record;
  if (available < 33) {
    return Fail(Error::kBadFormat, "запись каталога обрезана");
  }

  const size_t length = data[0];
  if (length < 33 || length > available) {
    return Fail(Error::kBadFormat, "неверная длина записи каталога");
  }

  record.extent = ReadBoth32(data + 2);
  record.length = ReadBoth32(data + 10);
  record.recorded = ReadRecordingTime(data + 18);
  record.flags = data[25];

  const size_t name_length = data[32];
  if (33 + name_length > length) {
    return Fail(Error::kBadFormat, "имя не умещается в запись каталога");
  }

  if (joliet) {
    record.name = Utf16BeToUtf8(data + 33, name_length);
  } else {
    record.name.assign(reinterpret_cast<const char*>(data + 33), name_length);
  }

  // Область для расширений начинается за именем, выровненным по чётной
  // границе.
  size_t system_use = 33 + name_length;
  if ((system_use & 1) != 0) ++system_use;
  if (system_use < length) {
    ParseSystemUse(data + system_use, length - system_use, &record.rock,
                   &record.has_rock);
  }
  return record;
}

// Если расширение не поместилось, оно продолжается в другом секторе.
Status IsoReader::FinishRockRidge(DirectoryRecord* record) {
  int hops = 0;
  while (record->rock.continuation_length > 0) {
    if (++hops > 8) {
      return Fail(Error::kBadFormat, "слишком длинная цепочка продолжений");
    }

    const uint32_t block = record->rock.continuation_block;
    const uint32_t offset = record->rock.continuation_offset;
    const uint32_t length = record->rock.continuation_length;
    record->rock.continuation_length = 0;

    const uint32_t sectors = (offset + length + block_size_ - 1) / block_size_;
    std::vector<uint8_t> buffer;
    ZORCRATE_RETURN_IF_ERROR(ReadSector(block, &buffer, sectors));
    if (offset + length > buffer.size()) {
      return Fail(Error::kBadFormat, "продолжение за пределами сектора");
    }

    bool found = false;
    ParseSystemUse(buffer.data() + offset, length, &record->rock, &found);
  }
  return Status::Ok();
}

Status IsoReader::WalkDirectory(uint32_t extent, uint32_t length,
                                const std::string& prefix, bool joliet,
                                int depth) {
  // Глубина ограничена: дерево приходит из недоверенного файла, и запись,
  // указывающая на саму себя, иначе увела бы разбор в бесконечность.
  if (depth > 64) {
    return Fail(Error::kLimitExceeded, "слишком глубокое дерево каталогов");
  }
  if (!visited_.insert(extent).second) {
    return Status::Ok();   // этот каталог уже разобран
  }
  if (length == 0) return Status::Ok();

  const uint32_t sectors = (length + block_size_ - 1) / block_size_;
  std::vector<uint8_t> data;
  ZORCRATE_RETURN_IF_ERROR(ReadSector(extent, &data, sectors));

  struct Child {
    std::string name;
    uint32_t extent;
    uint32_t length;
  };
  std::vector<Child> directories;

  size_t position = 0;
  while (position < data.size()) {
    const size_t record_length = data[position];
    if (record_length == 0) {
      // Записи не пересекают границу сектора: остаток забит нулями.
      position = ((position / block_size_) + 1) * block_size_;
      continue;
    }
    if (position + record_length > data.size()) break;

    auto parsed = ParseRecord(data.data() + position, record_length, joliet);
    if (!parsed.ok()) {
      if (!options_.tolerate_errors) return parsed.status();
      info_.warnings.push_back(parsed.status().message());
      position += record_length;
      continue;
    }
    position += record_length;

    DirectoryRecord record = std::move(parsed.value());

    // Первые две записи любого каталога — он сам и родитель.
    if (record.name.size() == 1 &&
        (record.name[0] == '\0' || record.name[0] == '\1')) {
      continue;
    }
    if ((record.flags & kFlagMultiExtent) != 0) {
      info_.warnings.push_back(
          "файл записан несколькими частями, читается только первая: " +
          record.name);
    }

    ZORCRATE_RETURN_IF_ERROR(FinishRockRidge(&record));
    if (record.rock.relocated) continue;   // настоящее место в другой ветке

    std::string name = CleanIsoName(record.name);
    if (use_rock_ridge_ && !record.rock.name.empty()) {
      name = record.rock.name;
    }
    if (name.empty()) continue;
    if (name.find('/') != std::string::npos) {
      info_.warnings.push_back("имя с разделителем пути пропущено: " + name);
      continue;
    }

    const std::string path = prefix.empty() ? name : prefix + "/" + name;
    if (path.size() > options_.limits.max_path_length) {
      return Fail(Error::kLimitExceeded, "слишком длинный путь в образе");
    }
    if (entries_.size() >= options_.limits.max_entries) {
      return Fail(Error::kLimitExceeded, "слишком много элементов в образе");
    }

    Entry entry;
    entry.path = path;
    entry.size = record.length;
    entry.packed_size = record.length;   // сжатия в образе нет
    entry.method = "Store";
    entry.modified = record.rock.modified ? record.rock.modified
                                          : record.recorded;
    entry.created = record.rock.created;
    entry.accessed = record.rock.accessed;
    if (record.rock.mode.has_value()) {
      entry.unix_mode = record.rock.mode.value();
    }

    const bool is_directory = (record.flags & kFlagDirectory) != 0;
    if (is_directory) {
      entry.kind = EntryKind::kDirectory;
      entry.size = 0;
      entry.packed_size = 0;
      directories.push_back({path, record.extent, record.length});
    } else if (!record.rock.symlink.empty()) {
      entry.kind = EntryKind::kSymlink;
      entry.link_target = record.rock.symlink;
      entry.size = 0;
    }

    const uint64_t offset =
        static_cast<uint64_t>(record.extent) * block_size_;
    if (!is_directory && offset + entry.size > image_size_) {
      if (!options_.tolerate_errors) {
        return Fail(Error::kBadFormat, "данные файла за пределами образа: " +
                                           path);
      }
      info_.warnings.push_back("данные за пределами образа: " + path);
      continue;
    }

    locations_.push_back({offset, entry.size});
    entries_.push_back(std::move(entry));
  }

  for (const Child& child : directories) {
    ZORCRATE_RETURN_IF_ERROR(
        WalkDirectory(child.extent, child.length, child.name, joliet,
                      depth + 1));
  }
  return Status::Ok();
}

Status IsoReader::ReadDescriptors(Descriptor* primary, Descriptor* joliet,
                                  bool* joliet_found) {
  *joliet_found = false;

  for (uint32_t index = 0; index < 64; ++index) {
    const uint64_t offset = kFirstDescriptorOffset +
                            static_cast<uint64_t>(index) * kSectorSize;
    if (offset + kSectorSize > image_size_) break;

    std::vector<uint8_t> sector(kSectorSize);
    ZORCRATE_RETURN_IF_ERROR(
        source_->ReadExactAt(offset, sector.data(), sector.size()));

    if (std::memcmp(sector.data() + 1, kIdentifier, sizeof(kIdentifier)) != 0) {
      break;
    }
    const uint8_t type = sector[0];
    if (type == kDescriptorTerminator) break;

    if (type == kDescriptorPrimary && primary->raw.empty()) {
      primary->raw = sector;
    } else if (type == kDescriptorSupplementary) {
      // Joliet отличается от прочих дополнительных описаний escape-
      // последовательностью: именно она говорит, что имена в UCS-2.
      const uint8_t* escape = sector.data() + 88;
      const bool is_joliet =
          escape[0] == 0x25 && escape[1] == 0x2F &&
          (escape[2] == 0x40 || escape[2] == 0x43 || escape[2] == 0x45);
      if (is_joliet && !*joliet_found) {
        joliet->raw = sector;
        joliet->joliet = true;
        *joliet_found = true;
      }
    }
  }

  if (primary->raw.empty()) {
    return Fail(Error::kNotArchive, "в образе нет основного описания тома");
  }
  return Status::Ok();
}

Status IsoReader::Load() {
  image_size_ = source_->Size();
  info_.format_name = "iso";

  Descriptor primary;
  Descriptor joliet;
  bool joliet_found = false;
  ZORCRATE_RETURN_IF_ERROR(ReadDescriptors(&primary, &joliet, &joliet_found));

  const uint16_t declared_block = ReadBoth16(primary.raw.data() + 128);
  if (declared_block == 512 || declared_block == 1024 ||
      declared_block == 2048) {
    block_size_ = declared_block;
  }

  // Название тома пригодится в сведениях об образе.
  std::string label(reinterpret_cast<const char*>(primary.raw.data() + 40), 32);
  while (!label.empty() && (label.back() == ' ' || label.back() == '\0')) {
    label.pop_back();
  }
  info_.comment = label;

  // Какое дерево читать. Rock Ridge предпочтительнее Joliet: он хранит
  // настоящие имена Unix вместе с правами и ссылками, тогда как Joliet —
  // только имена. Проверяем наличие по корневой записи основного дерева.
  const uint8_t* primary_root = primary.raw.data() + 156;
  auto root = ParseRecord(primary_root, 34, false);
  ZORCRATE_RETURN_IF_ERROR(root.status());

  {
    // В корневом каталоге первая запись («точка») несёт признак SUSP.
    std::vector<uint8_t> data;
    const uint32_t sectors =
        (root.value().length + block_size_ - 1) / block_size_;
    if (sectors > 0 && ReadSector(root.value().extent, &data, 1).ok() &&
        data.size() >= 33) {
      auto first = ParseRecord(data.data(), data[0], false);
      if (first.ok() && first.value().has_rock) {
        DirectoryRecord probe = first.value();
        ZORCRATE_UNUSED_OK(FinishRockRidge(&probe));
        use_rock_ridge_ = true;
      }
    }
  }

  const bool read_joliet = joliet_found && !use_rock_ridge_;
  const Descriptor& chosen = read_joliet ? joliet : primary;
  auto chosen_root = ParseRecord(chosen.raw.data() + 156, 34, false);
  ZORCRATE_RETURN_IF_ERROR(chosen_root.status());

  if (use_rock_ridge_) {
    info_.format_name = "iso (Rock Ridge)";
  } else if (read_joliet) {
    info_.format_name = "iso (Joliet)";
  }

  return WalkDirectory(chosen_root.value().extent, chosen_root.value().length,
                       std::string(), read_joliet, 0);
}

Status IsoReader::Extract(const std::vector<size_t>& indices,
                          ExtractSink* sink) {
  if (sink == nullptr) return Fail(Error::kInvalidArgument, "нет приёмника");

  std::vector<size_t> targets = indices.empty() ? AllIndices() : indices;
  std::sort(targets.begin(), targets.end());
  targets.erase(std::unique(targets.begin(), targets.end()), targets.end());

  uint64_t total = 0;
  for (size_t index : targets) {
    if (index >= entries_.size()) {
      return Fail(Error::kInvalidArgument, "номер элемента за пределами образа");
    }
    total += entries_[index].size;
  }

  LimitTracker tracker(options_.limits);
  ZORCRATE_RETURN_IF_ERROR(tracker.AddUnpacked(total));

  std::vector<uint8_t> buffer(256 * 1024);
  uint64_t done = 0;

  for (size_t index : targets) {
    const Entry& entry = entries_[index];
    auto target = sink->BeginEntry(index, entry);
    ZORCRATE_RETURN_IF_ERROR(target.status());
    Writer* out = target.value();

    Status result = Status::Ok();
    if (out != nullptr && entry.has_content()) {
      uint64_t offset = locations_[index].first;
      uint64_t left = locations_[index].second;

      while (left > 0) {
        size_t want = buffer.size();
        if (want > left) want = static_cast<size_t>(left);

        result = source_->ReadExactAt(offset, buffer.data(), want);
        if (!result.ok()) break;
        result = out->Write(buffer.data(), want);
        if (!result.ok()) break;

        offset += want;
        left -= want;
        done += want;
        if (!sink->ReportProgress(done, total)) {
          result = Fail(Error::kCancelled, "операцию прервал пользователь");
          break;
        }
      }
    }

    ZORCRATE_RETURN_IF_ERROR(sink->EndEntry(index, entry, result));
    ZORCRATE_RETURN_IF_ERROR(result);
  }

  return Status::Ok();
}

}  // namespace

// --------------------------------------------------------------------------

bool LooksLikeIso(SeekableReader* source) {
  if (source == nullptr) return false;
  if (source->Size() < kFirstDescriptorOffset + kSectorSize) return false;

  uint8_t identifier[5];
  if (!source->ReadExactAt(kFirstDescriptorOffset + 1, identifier,
                           sizeof(identifier))
           .ok()) {
    return false;
  }
  return std::memcmp(identifier, kIdentifier, sizeof(kIdentifier)) == 0;
}

Result<ArchiveReaderPtr> Open(SeekableReader* source,
                              const OpenOptions& options) {
  if (source == nullptr) return Fail(Error::kInvalidArgument, "нет источника");
  if (!LooksLikeIso(source)) {
    return Fail(Error::kNotArchive, "не образ ISO 9660");
  }

  auto reader = std::make_unique<IsoReader>(source, options);
  ZORCRATE_RETURN_IF_ERROR(reader->Load());
  return ArchiveReaderPtr(std::move(reader));
}

}  // namespace zorcrate::iso
