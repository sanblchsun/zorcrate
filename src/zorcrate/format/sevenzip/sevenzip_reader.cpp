#include "sevenzip_reader.h"

#include <algorithm>
#include <cstring>
#include <memory>
#include <string>
#include <vector>

#include "sevenzip_crypto.h"
#include "sevenzip_format.h"
#include "zorcrate/archive/limits.h"
#include "zorcrate/codec/bcj2.h"
#include "zorcrate/codec/bzip2.h"
#include "zorcrate/codec/charset.h"
#include "zorcrate/codec/crc32.h"
#include "zorcrate/codec/filter.h"
#include "zorcrate/codec/inflate.h"
#include "zorcrate/io/stream.h"

#ifdef ZORCRATE_HAVE_LZMA
#include "zorcrate/codec/lzma.h"
#include "zorcrate/codec/ppmd.h"
#endif

namespace zorcrate::sevenzip {
namespace {

// --------------------------------------------------------------------------
// Чтение оглавления из памяти
// --------------------------------------------------------------------------

// Оглавление 7z небольшое и читается целиком в память: оно нужно всё сразу,
// а разбор по кусочкам из потока усложнил бы код без выигрыша.
class HeaderReader {
 public:
  HeaderReader(const uint8_t* data, size_t size) : data_(data), size_(size) {}

  bool Done() const { return position_ >= size_; }
  size_t position() const { return position_; }

  Result<uint8_t> ReadByte() {
    if (position_ >= size_) {
      return Fail(Error::kUnexpectedEnd, "оглавление 7z оборвано");
    }
    return data_[position_++];
  }

  Status ReadBytes(void* out, size_t size) {
    if (size > size_ - position_) {
      return Fail(Error::kUnexpectedEnd, "оглавление 7z оборвано");
    }
    std::memcpy(out, data_ + position_, size);
    position_ += size;
    return Status::Ok();
  }

  Status Skip(uint64_t size) {
    if (size > size_ - position_) {
      return Fail(Error::kUnexpectedEnd, "оглавление 7z оборвано");
    }
    position_ += static_cast<size_t>(size);
    return Status::Ok();
  }

  // Число переменной длины: старшие биты первого байта говорят, сколько
  // байтов идёт следом. Так мелкие значения занимают один байт, а большие
  // остаются представимыми.
  Result<uint64_t> ReadNumber() {
    auto first = ReadByte();
    ZORCRATE_RETURN_IF_ERROR(first.status());

    uint8_t mask = 0x80;
    uint64_t value = 0;
    for (int i = 0; i < 8; ++i) {
      if ((first.value() & mask) == 0) {
        const uint64_t high = first.value() & (mask - 1);
        return value | (high << (8 * i));
      }
      auto next = ReadByte();
      ZORCRATE_RETURN_IF_ERROR(next.status());
      value |= static_cast<uint64_t>(next.value()) << (8 * i);
      mask >>= 1;
    }
    return value;
  }

  // Число, которым индексируют массивы. Отдельная проверка нужна потому,
  // что в заголовке оно задаётся произвольным, а мы по нему выделяем память.
  Result<size_t> ReadCount(uint64_t limit, const char* what) {
    auto value = ReadNumber();
    ZORCRATE_RETURN_IF_ERROR(value.status());
    if (value.value() > limit) {
      return Fail(Error::kLimitExceeded,
                  std::string(what) + ": заявлено " +
                      std::to_string(value.value()) + ", предел " +
                      std::to_string(limit));
    }
    return static_cast<size_t>(value.value());
  }

  Result<uint32_t> ReadUint32() {
    // Обнуление не для порядка: без него сборка с оптимизацией не может
    // доказать, что успешное чтение заполнило весь массив, и предупреждает
    // о неинициализированных данных. Ложное предупреждение в разборе
    // недоверенных заголовков скрывало бы настоящие.
    uint8_t bytes[4] = {};
    ZORCRATE_RETURN_IF_ERROR(ReadBytes(bytes, sizeof(bytes)));
    return static_cast<uint32_t>(bytes[0]) |
           (static_cast<uint32_t>(bytes[1]) << 8) |
           (static_cast<uint32_t>(bytes[2]) << 16) |
           (static_cast<uint32_t>(bytes[3]) << 24);
  }

  Result<uint64_t> ReadUint64() {
    uint8_t bytes[8] = {};
    ZORCRATE_RETURN_IF_ERROR(ReadBytes(bytes, sizeof(bytes)));
    uint64_t value = 0;
    for (int i = 7; i >= 0; --i) {
      value = (value << 8) | bytes[i];
    }
    return value;
  }

  // Вектор бит, старшим битом вперёд.
  Result<std::vector<bool>> ReadBitVector(size_t count) {
    std::vector<bool> bits(count, false);
    uint8_t current = 0;
    uint8_t mask = 0;
    for (size_t i = 0; i < count; ++i) {
      if (mask == 0) {
        auto byte = ReadByte();
        ZORCRATE_RETURN_IF_ERROR(byte.status());
        current = byte.value();
        mask = 0x80;
      }
      bits[i] = (current & mask) != 0;
      mask >>= 1;
    }
    return bits;
  }

  // Вектор бит с сокращением «все заданы».
  Result<std::vector<bool>> ReadDefinedVector(size_t count) {
    auto all = ReadByte();
    ZORCRATE_RETURN_IF_ERROR(all.status());
    if (all.value() != 0) return std::vector<bool>(count, true);
    return ReadBitVector(count);
  }

 private:
  const uint8_t* data_;
  size_t size_;
  size_t position_ = 0;
};

// --------------------------------------------------------------------------
// Описание сжатых данных
// --------------------------------------------------------------------------

struct Coder {
  uint64_t method = 0;
  uint64_t in_streams = 1;
  uint64_t out_streams = 1;
  std::vector<uint8_t> properties;
};

struct BindPair {
  uint64_t in_index = 0;
  uint64_t out_index = 0;
};

// Папка — непрерывный поток, в который сжаты данные одного или нескольких
// файлов. Внутри неё может стоять цепочка кодеков: например, фильтр
// переходов, а за ним LZMA.
struct Folder {
  std::vector<Coder> coders;
  std::vector<BindPair> bind_pairs;
  std::vector<uint64_t> packed_indices;   // какие входы берутся из архива
  std::vector<uint64_t> unpacked_sizes;   // по одному на каждый выход
  bool has_crc = false;
  uint32_t crc = 0;

  uint64_t first_pack_stream = 0;         // заполняется при разборе
  uint64_t pack_stream_count = 0;

  bool encrypted() const {
    for (const Coder& coder : coders) {
      if (coder.method == kMethodAes256Sha256) return true;
    }
    return false;
  }

  uint64_t TotalInStreams() const {
    uint64_t total = 0;
    for (const Coder& coder : coders) total += coder.in_streams;
    return total;
  }

  uint64_t TotalOutStreams() const {
    uint64_t total = 0;
    for (const Coder& coder : coders) total += coder.out_streams;
    return total;
  }

  bool OutputIsBound(uint64_t out_index) const {
    for (const BindPair& pair : bind_pairs) {
      if (pair.out_index == out_index) return true;
    }
    return false;
  }

  // Главный выход — тот, что не уходит на вход другому кодеку. Именно он и
  // есть распакованное содержимое папки.
  Result<uint64_t> MainOutput() const {
    const uint64_t total = TotalOutStreams();
    for (uint64_t i = 0; i < total; ++i) {
      if (!OutputIsBound(i)) return i;
    }
    return Fail(Error::kBadFormat, "в папке 7z нет свободного выхода");
  }

  Result<uint64_t> UnpackedSize() const {
    auto main = MainOutput();
    ZORCRATE_RETURN_IF_ERROR(main.status());
    if (main.value() >= unpacked_sizes.size()) {
      return Fail(Error::kBadFormat, "нет размера для выхода папки 7z");
    }
    return unpacked_sizes[static_cast<size_t>(main.value())];
  }
};

struct StreamsInfo {
  uint64_t pack_position = 0;
  std::vector<uint64_t> pack_sizes;
  std::vector<Folder> folders;

  // Подпотоки: несколько файлов в одной папке.
  std::vector<uint64_t> substream_counts;
  std::vector<uint64_t> substream_sizes;
  std::vector<bool> substream_crc_defined;
  std::vector<uint32_t> substream_crcs;
};

// --------------------------------------------------------------------------
// Разбор разделов оглавления
// --------------------------------------------------------------------------

Status ReadDigests(HeaderReader& reader, size_t count,
                   std::vector<bool>* defined, std::vector<uint32_t>* values) {
  auto flags = reader.ReadDefinedVector(count);
  ZORCRATE_RETURN_IF_ERROR(flags.status());
  *defined = flags.value();
  values->assign(count, 0);
  for (size_t i = 0; i < count; ++i) {
    if (!(*defined)[i]) continue;
    auto crc = reader.ReadUint32();
    ZORCRATE_RETURN_IF_ERROR(crc.status());
    (*values)[i] = crc.value();
  }
  return Status::Ok();
}

Status ReadPackInfo(HeaderReader& reader, const Limits& limits,
                    StreamsInfo* info) {
  auto position = reader.ReadNumber();
  ZORCRATE_RETURN_IF_ERROR(position.status());
  info->pack_position = position.value();

  auto count = reader.ReadCount(limits.max_entries, "число сжатых потоков 7z");
  ZORCRATE_RETURN_IF_ERROR(count.status());

  for (;;) {
    auto id = reader.ReadByte();
    ZORCRATE_RETURN_IF_ERROR(id.status());

    if (id.value() == kEnd) break;

    if (id.value() == kSize) {
      info->pack_sizes.resize(count.value());
      for (size_t i = 0; i < count.value(); ++i) {
        auto size = reader.ReadNumber();
        ZORCRATE_RETURN_IF_ERROR(size.status());
        info->pack_sizes[i] = size.value();
      }
      continue;
    }

    if (id.value() == kCrc) {
      std::vector<bool> defined;
      std::vector<uint32_t> values;
      ZORCRATE_RETURN_IF_ERROR(
          ReadDigests(reader, count.value(), &defined, &values));
      continue;   // контрольные суммы сжатых потоков нам не нужны
    }

    return Fail(Error::kBadFormat,
                "неожиданный раздел в PackInfo: " +
                    std::to_string(id.value()));
  }

  if (info->pack_sizes.size() != count.value()) {
    return Fail(Error::kBadFormat, "в PackInfo нет размеров потоков");
  }
  return Status::Ok();
}

Status ReadFolder(HeaderReader& reader, const Limits& limits, Folder* folder) {
  auto coder_count = reader.ReadCount(64, "число кодеков в папке 7z");
  ZORCRATE_RETURN_IF_ERROR(coder_count.status());
  if (coder_count.value() == 0) {
    return Fail(Error::kBadFormat, "папка 7z без кодеков");
  }

  folder->coders.resize(coder_count.value());
  for (Coder& coder : folder->coders) {
    auto flags = reader.ReadByte();
    ZORCRATE_RETURN_IF_ERROR(flags.status());

    const size_t id_size = flags.value() & 0x0F;
    const bool is_complex = (flags.value() & 0x10) != 0;
    const bool has_attributes = (flags.value() & 0x20) != 0;
    if ((flags.value() & 0x80) != 0) {
      return Fail(Error::kUnsupported,
                  "в папке 7z объявлены запасные методы");
    }
    if (id_size > 8) {
      return Fail(Error::kBadFormat, "слишком длинный номер метода 7z");
    }

    uint8_t id_bytes[8] = {};
    ZORCRATE_RETURN_IF_ERROR(reader.ReadBytes(id_bytes, id_size));
    coder.method = 0;
    for (size_t i = 0; i < id_size; ++i) {
      coder.method = (coder.method << 8) | id_bytes[i];
    }

    if (is_complex) {
      auto in_streams = reader.ReadCount(64, "число входов кодека 7z");
      ZORCRATE_RETURN_IF_ERROR(in_streams.status());
      auto out_streams = reader.ReadCount(64, "число выходов кодека 7z");
      ZORCRATE_RETURN_IF_ERROR(out_streams.status());
      coder.in_streams = in_streams.value();
      coder.out_streams = out_streams.value();
      if (coder.in_streams == 0 || coder.out_streams == 0) {
        return Fail(Error::kBadFormat, "кодек 7z без входа или выхода");
      }
    }

    if (has_attributes) {
      auto size = reader.ReadCount(1 << 20, "размер свойств кодека 7z");
      ZORCRATE_RETURN_IF_ERROR(size.status());
      coder.properties.resize(size.value());
      ZORCRATE_RETURN_IF_ERROR(
          reader.ReadBytes(coder.properties.data(), coder.properties.size()));
    }
  }

  const uint64_t total_in = folder->TotalInStreams();
  const uint64_t total_out = folder->TotalOutStreams();
  if (total_out == 0) {
    return Fail(Error::kBadFormat, "папка 7z без выходов");
  }

  // Связок всегда на одну меньше, чем выходов: оставшийся выход и есть
  // содержимое папки.
  const uint64_t bind_count = total_out - 1;
  folder->bind_pairs.resize(static_cast<size_t>(bind_count));
  for (BindPair& pair : folder->bind_pairs) {
    auto in_index = reader.ReadNumber();
    ZORCRATE_RETURN_IF_ERROR(in_index.status());
    auto out_index = reader.ReadNumber();
    ZORCRATE_RETURN_IF_ERROR(out_index.status());
    if (in_index.value() >= total_in || out_index.value() >= total_out) {
      return Fail(Error::kBadFormat, "связка в папке 7z указывает в пустоту");
    }
    pair.in_index = in_index.value();
    pair.out_index = out_index.value();
  }

  if (bind_count >= total_in) {
    return Fail(Error::kBadFormat, "в папке 7z не осталось сжатых потоков");
  }
  const uint64_t packed_count = total_in - bind_count;
  folder->packed_indices.resize(static_cast<size_t>(packed_count));

  if (packed_count == 1) {
    // Единственный сжатый поток не перечисляют: это тот вход, который не
    // связан ни с одним выходом.
    uint64_t found = total_in;
    for (uint64_t i = 0; i < total_in; ++i) {
      bool bound = false;
      for (const BindPair& pair : folder->bind_pairs) {
        if (pair.in_index == i) {
          bound = true;
          break;
        }
      }
      if (!bound) {
        found = i;
        break;
      }
    }
    if (found == total_in) {
      return Fail(Error::kBadFormat, "в папке 7z не найден сжатый поток");
    }
    folder->packed_indices[0] = found;
  } else {
    for (uint64_t& index : folder->packed_indices) {
      auto value = reader.ReadNumber();
      ZORCRATE_RETURN_IF_ERROR(value.status());
      if (value.value() >= total_in) {
        return Fail(Error::kBadFormat, "сжатый поток 7z указывает в пустоту");
      }
      index = value.value();
    }
  }

  (void)limits;
  return Status::Ok();
}

Status ReadUnpackInfo(HeaderReader& reader, const Limits& limits,
                      StreamsInfo* info) {
  auto id = reader.ReadByte();
  ZORCRATE_RETURN_IF_ERROR(id.status());
  if (id.value() != kFolder) {
    return Fail(Error::kBadFormat, "в UnpackInfo нет раздела папок");
  }

  auto folder_count = reader.ReadCount(limits.max_entries, "число папок 7z");
  ZORCRATE_RETURN_IF_ERROR(folder_count.status());

  auto external = reader.ReadByte();
  ZORCRATE_RETURN_IF_ERROR(external.status());
  if (external.value() != 0) {
    return Fail(Error::kUnsupported,
                "папки 7z вынесены в отдельный поток: не поддержано");
  }

  info->folders.resize(folder_count.value());
  for (Folder& folder : info->folders) {
    ZORCRATE_RETURN_IF_ERROR(ReadFolder(reader, limits, &folder));
  }

  auto sizes_id = reader.ReadByte();
  ZORCRATE_RETURN_IF_ERROR(sizes_id.status());
  if (sizes_id.value() != kCodersUnpackSize) {
    return Fail(Error::kBadFormat, "в UnpackInfo нет размеров выходов");
  }
  for (Folder& folder : info->folders) {
    const uint64_t outputs = folder.TotalOutStreams();
    folder.unpacked_sizes.resize(static_cast<size_t>(outputs));
    for (uint64_t& size : folder.unpacked_sizes) {
      auto value = reader.ReadNumber();
      ZORCRATE_RETURN_IF_ERROR(value.status());
      size = value.value();
    }
  }

  for (;;) {
    auto next = reader.ReadByte();
    ZORCRATE_RETURN_IF_ERROR(next.status());
    if (next.value() == kEnd) break;

    if (next.value() == kCrc) {
      std::vector<bool> defined;
      std::vector<uint32_t> values;
      ZORCRATE_RETURN_IF_ERROR(
          ReadDigests(reader, info->folders.size(), &defined, &values));
      for (size_t i = 0; i < info->folders.size(); ++i) {
        info->folders[i].has_crc = defined[i];
        info->folders[i].crc = values[i];
      }
      continue;
    }

    return Fail(Error::kBadFormat,
                "неожиданный раздел в UnpackInfo: " +
                    std::to_string(next.value()));
  }

  // Каждой папке — её сжатые потоки, подряд.
  uint64_t pack_index = 0;
  for (Folder& folder : info->folders) {
    folder.first_pack_stream = pack_index;
    folder.pack_stream_count = folder.packed_indices.size();
    pack_index += folder.pack_stream_count;
  }
  if (pack_index > info->pack_sizes.size()) {
    return Fail(Error::kBadFormat,
                "папкам 7z нужно больше сжатых потоков, чем объявлено");
  }
  return Status::Ok();
}

Status ReadSubStreamsInfo(HeaderReader& reader, const Limits& limits,
                          StreamsInfo* info) {
  info->substream_counts.assign(info->folders.size(), 1);

  uint8_t id = kEnd;
  for (;;) {
    auto next = reader.ReadByte();
    ZORCRATE_RETURN_IF_ERROR(next.status());
    id = next.value();

    if (id == kNumUnpackStream) {
      uint64_t total = 0;
      for (size_t i = 0; i < info->folders.size(); ++i) {
        auto count = reader.ReadNumber();
        ZORCRATE_RETURN_IF_ERROR(count.status());
        total += count.value();
        if (total > limits.max_entries) {
          return Fail(Error::kLimitExceeded,
                      "слишком много подпотоков в архиве 7z");
        }
        info->substream_counts[i] = count.value();
      }
      continue;
    }
    break;
  }

  // Размеры: последний подпоток каждой папки не записывают — он равен
  // остатку, и так формат экономит на самом частом случае.
  for (size_t i = 0; i < info->folders.size(); ++i) {
    const uint64_t count = info->substream_counts[i];
    if (count == 0) continue;

    auto folder_size = info->folders[i].UnpackedSize();
    ZORCRATE_RETURN_IF_ERROR(folder_size.status());

    if (count == 1) {
      info->substream_sizes.push_back(folder_size.value());
      continue;
    }

    uint64_t sum = 0;
    for (uint64_t k = 1; k < count; ++k) {
      if (id != kSize) {
        return Fail(Error::kBadFormat,
                    "в SubStreamsInfo нет размеров подпотоков");
      }
      auto size = reader.ReadNumber();
      ZORCRATE_RETURN_IF_ERROR(size.status());
      if (size.value() > folder_size.value() - sum) {
        return Fail(Error::kBadFormat,
                    "подпотоки 7z не умещаются в папку");
      }
      sum += size.value();
      info->substream_sizes.push_back(size.value());
    }
    info->substream_sizes.push_back(folder_size.value() - sum);
  }

  if (id == kSize) {
    auto next = reader.ReadByte();
    ZORCRATE_RETURN_IF_ERROR(next.status());
    id = next.value();
  }

  // Контрольные суммы хранятся только для тех подпотоков, у которых их ещё
  // нет: у папки из одного файла сумма уже записана в UnpackInfo.
  size_t unknown = 0;
  for (size_t i = 0; i < info->folders.size(); ++i) {
    if (info->substream_counts[i] == 1 && info->folders[i].has_crc) continue;
    unknown += static_cast<size_t>(info->substream_counts[i]);
  }

  info->substream_crc_defined.assign(info->substream_sizes.size(), false);
  info->substream_crcs.assign(info->substream_sizes.size(), 0);

  for (;;) {
    if (id == kEnd) break;

    if (id == kCrc) {
      std::vector<bool> defined;
      std::vector<uint32_t> values;
      ZORCRATE_RETURN_IF_ERROR(ReadDigests(reader, unknown, &defined, &values));

      size_t taken = 0;
      size_t stream = 0;
      for (size_t i = 0; i < info->folders.size(); ++i) {
        const uint64_t count = info->substream_counts[i];
        if (count == 1 && info->folders[i].has_crc) {
          info->substream_crc_defined[stream] = true;
          info->substream_crcs[stream] = info->folders[i].crc;
          ++stream;
          continue;
        }
        for (uint64_t k = 0; k < count; ++k) {
          info->substream_crc_defined[stream] = defined[taken];
          info->substream_crcs[stream] = values[taken];
          ++taken;
          ++stream;
        }
      }
    } else {
      auto size = reader.ReadNumber();
      ZORCRATE_RETURN_IF_ERROR(size.status());
      ZORCRATE_RETURN_IF_ERROR(reader.Skip(size.value()));
    }

    auto next = reader.ReadByte();
    ZORCRATE_RETURN_IF_ERROR(next.status());
    id = next.value();
  }

  return Status::Ok();
}

Status ReadStreamsInfo(HeaderReader& reader, const Limits& limits,
                       StreamsInfo* info) {
  for (;;) {
    auto id = reader.ReadByte();
    ZORCRATE_RETURN_IF_ERROR(id.status());

    switch (id.value()) {
      case kEnd:
        if (info->substream_counts.empty()) {
          // Раздела подпотоков не было: в каждой папке ровно один файл.
          info->substream_counts.assign(info->folders.size(), 1);
          for (const Folder& folder : info->folders) {
            auto size = folder.UnpackedSize();
            ZORCRATE_RETURN_IF_ERROR(size.status());
            info->substream_sizes.push_back(size.value());
            info->substream_crc_defined.push_back(folder.has_crc);
            info->substream_crcs.push_back(folder.crc);
          }
        }
        return Status::Ok();

      case kPackInfo:
        ZORCRATE_RETURN_IF_ERROR(ReadPackInfo(reader, limits, info));
        break;

      case kUnpackInfo:
        ZORCRATE_RETURN_IF_ERROR(ReadUnpackInfo(reader, limits, info));
        break;

      case kSubStreamsInfo:
        ZORCRATE_RETURN_IF_ERROR(ReadSubStreamsInfo(reader, limits, info));
        break;

      default:
        return Fail(Error::kBadFormat,
                    "неожиданный раздел StreamsInfo: " +
                        std::to_string(id.value()));
    }
  }
}

// --------------------------------------------------------------------------
// Разбор списка файлов
// --------------------------------------------------------------------------

// Время Windows: сотни наносекунд от 1601 года.
Timestamp FromFileTime(uint64_t value) {
  constexpr int64_t kTicksPerSecond = 10'000'000;
  constexpr int64_t kSecondsTo1970 = 11'644'473'600;

  const int64_t ticks = static_cast<int64_t>(value);
  int64_t seconds = ticks / kTicksPerSecond - kSecondsTo1970;
  int64_t remainder = ticks % kTicksPerSecond;
  if (remainder < 0) {
    remainder += kTicksPerSecond;
    seconds -= 1;
  }

  Timestamp stamp;
  stamp.unix_seconds = seconds;
  stamp.nanoseconds = static_cast<uint32_t>(remainder * 100);
  stamp.precision = Timestamp::Precision::kNanosecond;
  return stamp;
}

struct FileRecord {
  std::string name;
  bool empty_stream = false;
  bool empty_file = false;
  bool anti = false;
  std::optional<Timestamp> created;
  std::optional<Timestamp> accessed;
  std::optional<Timestamp> modified;
  std::optional<uint32_t> attributes;
};

Status ReadTimes(HeaderReader& reader, size_t count, uint64_t data_size,
                 std::vector<std::optional<Timestamp>>* out) {
  const size_t start = reader.position();

  auto defined = reader.ReadDefinedVector(count);
  ZORCRATE_RETURN_IF_ERROR(defined.status());

  auto external = reader.ReadByte();
  ZORCRATE_RETURN_IF_ERROR(external.status());
  if (external.value() != 0) {
    // Значения вынесены в отдельный поток — такого 7-Zip не пишет.
    return reader.Skip(data_size - (reader.position() - start));
  }

  out->assign(count, std::nullopt);
  for (size_t i = 0; i < count; ++i) {
    if (!defined.value()[i]) continue;
    auto value = reader.ReadUint64();
    ZORCRATE_RETURN_IF_ERROR(value.status());
    (*out)[i] = FromFileTime(value.value());
  }
  return Status::Ok();
}

Status ReadNames(HeaderReader& reader, size_t count, uint64_t data_size,
                 const Limits& limits, std::vector<std::string>* names) {
  const size_t start = reader.position();

  auto external = reader.ReadByte();
  ZORCRATE_RETURN_IF_ERROR(external.status());
  if (external.value() != 0) {
    return Fail(Error::kUnsupported,
                "имена 7z вынесены в отдельный поток: не поддержано");
  }

  const uint64_t used = reader.position() - start;
  if (data_size < used) {
    return Fail(Error::kBadFormat, "неверный размер раздела имён 7z");
  }
  std::vector<uint8_t> blob(static_cast<size_t>(data_size - used));
  ZORCRATE_RETURN_IF_ERROR(reader.ReadBytes(blob.data(), blob.size()));

  names->clear();
  names->reserve(count);

  size_t begin = 0;
  for (size_t i = 0; i + 1 < blob.size(); i += 2) {
    if (blob[i] != 0 || blob[i + 1] != 0) continue;

    const std::string name = zorcrate::Utf16LeToUtf8(blob.data() + begin, i - begin);
    if (name.size() > limits.max_path_length) {
      return Fail(Error::kLimitExceeded, "слишком длинное имя в архиве 7z");
    }
    names->push_back(name);
    begin = i + 2;
    if (names->size() == count) break;
  }

  if (names->size() != count) {
    return Fail(Error::kBadFormat,
                "в архиве 7z имён " + std::to_string(names->size()) +
                    ", а файлов " + std::to_string(count));
  }
  return Status::Ok();
}

Status ReadFilesInfo(HeaderReader& reader, const Limits& limits,
                     std::vector<FileRecord>* files) {
  auto count = reader.ReadCount(limits.max_entries, "число файлов в 7z");
  ZORCRATE_RETURN_IF_ERROR(count.status());

  files->assign(count.value(), FileRecord());

  std::vector<bool> empty_streams(count.value(), false);
  size_t empty_count = 0;

  for (;;) {
    auto id = reader.ReadByte();
    ZORCRATE_RETURN_IF_ERROR(id.status());
    if (id.value() == kEnd) break;

    auto size = reader.ReadNumber();
    ZORCRATE_RETURN_IF_ERROR(size.status());

    const size_t section_start = reader.position();

    switch (id.value()) {
      case kEmptyStream: {
        auto bits = reader.ReadBitVector(count.value());
        ZORCRATE_RETURN_IF_ERROR(bits.status());
        empty_streams = bits.value();
        empty_count = 0;
        for (size_t i = 0; i < count.value(); ++i) {
          (*files)[i].empty_stream = empty_streams[i];
          if (empty_streams[i]) ++empty_count;
        }
        break;
      }

      case kEmptyFile: {
        auto bits = reader.ReadBitVector(empty_count);
        ZORCRATE_RETURN_IF_ERROR(bits.status());
        size_t k = 0;
        for (size_t i = 0; i < count.value(); ++i) {
          if (!empty_streams[i]) continue;
          (*files)[i].empty_file = bits.value()[k++];
        }
        break;
      }

      case kAnti: {
        auto bits = reader.ReadBitVector(empty_count);
        ZORCRATE_RETURN_IF_ERROR(bits.status());
        size_t k = 0;
        for (size_t i = 0; i < count.value(); ++i) {
          if (!empty_streams[i]) continue;
          (*files)[i].anti = bits.value()[k++];
        }
        break;
      }

      case kName: {
        std::vector<std::string> names;
        ZORCRATE_RETURN_IF_ERROR(
            ReadNames(reader, count.value(), size.value(), limits, &names));
        for (size_t i = 0; i < count.value(); ++i) {
          (*files)[i].name = names[i];
        }
        break;
      }

      case kCreationTime:
      case kAccessTime:
      case kModifiedTime: {
        std::vector<std::optional<Timestamp>> times;
        ZORCRATE_RETURN_IF_ERROR(
            ReadTimes(reader, count.value(), size.value(), &times));
        if (times.empty()) break;
        for (size_t i = 0; i < count.value(); ++i) {
          if (id.value() == kCreationTime) (*files)[i].created = times[i];
          if (id.value() == kAccessTime) (*files)[i].accessed = times[i];
          if (id.value() == kModifiedTime) (*files)[i].modified = times[i];
        }
        break;
      }

      case kWinAttributes: {
        auto defined = reader.ReadDefinedVector(count.value());
        ZORCRATE_RETURN_IF_ERROR(defined.status());
        auto external = reader.ReadByte();
        ZORCRATE_RETURN_IF_ERROR(external.status());
        if (external.value() == 0) {
          for (size_t i = 0; i < count.value(); ++i) {
            if (!defined.value()[i]) continue;
            auto value = reader.ReadUint32();
            ZORCRATE_RETURN_IF_ERROR(value.status());
            (*files)[i].attributes = value.value();
          }
        }
        break;
      }

      default:
        break;   // неизвестный раздел: пропускаем по его размеру
    }

    // Независимо от того, разобрали мы раздел или нет, переходим точно к
    // его концу: так неизвестные разделы не сбивают разбор остальных.
    const size_t consumed = reader.position() - section_start;
    if (consumed > size.value()) {
      return Fail(Error::kBadFormat, "раздел списка файлов 7z прочитан за край");
    }
    ZORCRATE_RETURN_IF_ERROR(reader.Skip(size.value() - consumed));
  }

  return Status::Ok();
}

// --------------------------------------------------------------------------
// Чтение сжатых данных
// --------------------------------------------------------------------------

// Кусок файла архива с собственным положением: сжатые потоки одной папки
// могут читаться одновременно, поэтому общий указатель не годится.
class SectionReader : public Reader {
 public:
  SectionReader(SeekableReader* source, uint64_t offset, uint64_t size)
      : source_(source), position_(offset), remaining_(size) {}

  Result<size_t> Read(void* buffer, size_t size) override {
    if (remaining_ == 0 || size == 0) return size_t{0};
    size_t want = size;
    if (want > remaining_) want = static_cast<size_t>(remaining_);
    ZORCRATE_RETURN_IF_ERROR(source_->ReadExactAt(position_, buffer, want));
    position_ += want;
    remaining_ -= want;
    return want;
  }

 private:
  SeekableReader* source_;
  uint64_t position_;
  uint64_t remaining_;
};

std::string MethodName(uint64_t method) {
  switch (method) {
    case kMethodCopy:          return "Store";
    case kMethodLzma:          return "LZMA";
    case kMethodLzma2:         return "LZMA2";
    case kMethodDeflate:       return "Deflate";
    case kMethodDeflate64:     return "Deflate64";
    case kMethodBzip2:         return "BZip2";
    case kMethodPpmd:          return "PPMd";
    case kMethodDelta:         return "Delta";
    case kMethodSwap2:         return "Swap2";
    case kMethodSwap4:         return "Swap4";
    case kMethodBcj2:          return "BCJ2";
    case kMethodBcjX86:
    case kMethodBcjX86New:     return "BCJ";
    case kMethodArm:
    case kMethodArmOld:        return "ARM";
    case kMethodArm64:         return "ARM64";
    case kMethodArmThumb:
    case kMethodArmThumbOld:   return "ARMT";
    case kMethodPpc:
    case kMethodPpcOld:        return "PPC";
    case kMethodSparc:
    case kMethodSparcOld:      return "SPARC";
    case kMethodIa64:
    case kMethodIa64Old:       return "IA64";
    case kMethodRiscV:         return "RISCV";
    case kMethodAes256Sha256:  return "AES-256";
    default: {
      // Неизвестный метод называем его номером в том же виде, в каком он
      // записан в архиве и в DOC/Methods.txt: по байтам, шестнадцатерично.
      // Десятичное число там не найти.
      std::string text;
      for (int shift = 56; shift >= 0; shift -= 8) {
        const unsigned byte = static_cast<unsigned>((method >> shift) & 0xFF);
        if (text.empty() && byte == 0 && shift != 0) continue;
        const char digits[] = "0123456789ABCDEF";
        if (!text.empty()) text += ' ';
        text += digits[byte >> 4];
        text += digits[byte & 0x0F];
      }
      return text;
    }
  }
}

bool IsFilter(uint64_t method, FilterReader::Kind* kind) {
  switch (method) {
    case kMethodDelta:        *kind = FilterReader::Kind::kDelta; return true;
    case kMethodBcjX86:
    case kMethodBcjX86New:    *kind = FilterReader::Kind::kX86; return true;
    case kMethodArm:
    case kMethodArmOld:       *kind = FilterReader::Kind::kArm; return true;
    case kMethodArmThumb:
    case kMethodArmThumbOld:  *kind = FilterReader::Kind::kArmThumb; return true;
    case kMethodArm64:        *kind = FilterReader::Kind::kArm64; return true;
    case kMethodPpc:
    case kMethodPpcOld:       *kind = FilterReader::Kind::kPowerPc; return true;
    case kMethodSparc:
    case kMethodSparcOld:     *kind = FilterReader::Kind::kSparc; return true;
    case kMethodIa64:
    case kMethodIa64Old:      *kind = FilterReader::Kind::kIa64; return true;
    case kMethodRiscV:        *kind = FilterReader::Kind::kRiscV; return true;
    case kMethodSwap2:        *kind = FilterReader::Kind::kSwap2; return true;
    case kMethodSwap4:        *kind = FilterReader::Kind::kSwap4; return true;
    default:                  return false;
  }
}

// Собранная цепочка кодеков одной папки. Владеет всеми промежуточными
// потоками: распаковщик верхнего уровня читает из нижних по мере надобности.
class FolderDecoder {
 public:
  FolderDecoder(SeekableReader* source, const StreamsInfo& info,
                const std::vector<uint64_t>& pack_offsets,
                const OpenOptions& options)
      : source_(source), info_(info), pack_offsets_(pack_offsets),
        options_(options) {}

  Result<Reader*> Build(size_t folder_index) {
    folder_ = &info_.folders[folder_index];
    auto main = folder_->MainOutput();
    ZORCRATE_RETURN_IF_ERROR(main.status());
    return BuildOutput(main.value(), 0);
  }

 private:
  // Какому кодеку принадлежит выход и какой у него номер входа.
  Status LocateOutput(uint64_t out_index, size_t* coder_index,
                      uint64_t* in_base) const {
    uint64_t out_seen = 0;
    uint64_t in_seen = 0;
    for (size_t i = 0; i < folder_->coders.size(); ++i) {
      const Coder& coder = folder_->coders[i];
      if (out_index < out_seen + coder.out_streams) {
        *coder_index = i;
        *in_base = in_seen;
        return Status::Ok();
      }
      out_seen += coder.out_streams;
      in_seen += coder.in_streams;
    }
    return Fail(Error::kBadFormat, "выход папки 7z не принадлежит кодеку");
  }

  Result<Reader*> BuildInput(uint64_t in_index, int depth) {
    for (const BindPair& pair : folder_->bind_pairs) {
      if (pair.in_index == in_index) return BuildOutput(pair.out_index, depth);
    }

    // Вход не связан — значит он читается прямо из архива.
    for (size_t k = 0; k < folder_->packed_indices.size(); ++k) {
      if (folder_->packed_indices[k] != in_index) continue;
      const size_t stream = static_cast<size_t>(folder_->first_pack_stream + k);
      if (stream >= info_.pack_sizes.size()) {
        return Fail(Error::kBadFormat, "сжатый поток 7z за пределами архива");
      }
      owned_.push_back(std::make_unique<SectionReader>(
          source_, pack_offsets_[stream], info_.pack_sizes[stream]));
      return owned_.back().get();
    }

    return Fail(Error::kBadFormat, "вход кодека 7z никуда не ведёт");
  }

  Result<Reader*> BuildOutput(uint64_t out_index, int depth) {
    // Цепочка кодеков задаётся архивом, поэтому в ней возможна петля.
    if (depth > 16) {
      return Fail(Error::kBadFormat, "слишком длинная цепочка кодеков 7z");
    }

    size_t coder_index = 0;
    uint64_t in_base = 0;
    ZORCRATE_RETURN_IF_ERROR(LocateOutput(out_index, &coder_index, &in_base));

    const Coder& coder = folder_->coders[coder_index];
    if (out_index >= folder_->unpacked_sizes.size()) {
      return Fail(Error::kBadFormat, "нет размера выхода кодека 7z");
    }
    const uint64_t output_size =
        folder_->unpacked_sizes[static_cast<size_t>(out_index)];

    // BCJ2 — единственный кодек формата с несколькими входами: адреса
    // вызовов и переходов он держит в отдельных потоках.
    if (coder.method == kMethodBcj2) {
      if (coder.in_streams != 4) {
        return Fail(Error::kBadFormat,
                    "у BCJ2 должно быть четыре входа, а их " +
                        std::to_string(coder.in_streams));
      }
      Reader* streams[4] = {};
      for (unsigned k = 0; k < 4; ++k) {
        auto input = BuildInput(in_base + k, depth + 1);
        ZORCRATE_RETURN_IF_ERROR(input.status());
        streams[k] = input.value();
      }
      auto decoder = Bcj2Decoder::Create(streams[0], streams[1], streams[2],
                                         streams[3], output_size);
      ZORCRATE_RETURN_IF_ERROR(decoder.status());
      owned_.push_back(std::move(decoder.value()));
      return owned_.back().get();
    }

    if (coder.in_streams != 1) {
      return Fail(Error::kUnsupportedMethod,
                  "метод " + MethodName(coder.method) +
                      " с несколькими входами пока не поддержан");
    }

    auto input = BuildInput(in_base, depth + 1);
    ZORCRATE_RETURN_IF_ERROR(input.status());

    if (coder.method == kMethodCopy) {
      return input.value();
    }

    FilterReader::Kind kind;
    if (IsFilter(coder.method, &kind)) {
      auto filter = FilterReader::Create(input.value(), kind,
                                         coder.properties.data(),
                                         coder.properties.size());
      ZORCRATE_RETURN_IF_ERROR(filter.status());
      owned_.push_back(std::move(filter.value()));
      return owned_.back().get();
    }

    if (coder.method == kMethodDeflate ||
        coder.method == kMethodDeflate64) {
      InflateOptions options;
      options.wrapper = DeflateWrapper::kRaw;
      options.deflate64 = coder.method == kMethodDeflate64;
      // Предел вывода заодно страхует от потока, который выдаёт больше
      // объявленного в оглавлении.
      options.output_limit = output_size;
      auto decoder = InflateReader::Create(input.value(), options);
      ZORCRATE_RETURN_IF_ERROR(decoder.status());
      owned_.push_back(std::move(decoder.value()));
      return owned_.back().get();
    }

    if (coder.method == kMethodBzip2) {
      // Размер выхода bzip2 не нужен: он сам знает, где кончаются блоки.
      auto decoder = Bzip2Decoder::Create(input.value());
      ZORCRATE_RETURN_IF_ERROR(decoder.status());
      owned_.push_back(std::move(decoder.value()));
      return owned_.back().get();
    }

#ifdef ZORCRATE_HAVE_LZMA
    if (coder.method == kMethodPpmd) {
      auto decoder = PpmdDecoder::Create(
          input.value(), coder.properties.data(), coder.properties.size(),
          output_size, options_.limits.max_dictionary_size);
      ZORCRATE_RETURN_IF_ERROR(decoder.status());
      owned_.push_back(std::move(decoder.value()));
      return owned_.back().get();
    }

    if (coder.method == kMethodLzma || coder.method == kMethodLzma2) {
      const auto variant = coder.method == kMethodLzma
                               ? LzmaDecoder::Variant::kLzma
                               : LzmaDecoder::Variant::kLzma2;
      auto decoder = LzmaDecoder::Create(
          input.value(), variant, coder.properties.data(),
          coder.properties.size(), output_size,
          options_.limits.max_dictionary_size);
      ZORCRATE_RETURN_IF_ERROR(decoder.status());
      owned_.push_back(std::move(decoder.value()));
      return owned_.back().get();
    }
#endif

    if (coder.method == kMethodAes256Sha256) {
      auto properties = ParseAesProperties(coder.properties.data(),
                                           coder.properties.size());
      ZORCRATE_RETURN_IF_ERROR(properties.status());

      if (!password_known_) {
        if (options_.password == nullptr) {
          return Fail(Error::kPasswordRequired,
                      "архив зашифрован, нужен пароль");
        }
        auto asked = options_.password->RequestPassword(std::string());
        ZORCRATE_RETURN_IF_ERROR(asked.status());
        if (asked.value().empty()) {
          return Fail(Error::kPasswordRequired, "пароль не задан");
        }
        password_ = asked.value();
        password_known_ = true;
      }

      auto key = DeriveAesKey(password_, properties.value());
      ZORCRATE_RETURN_IF_ERROR(key.status());

      auto decrypted =
          CreateAesReader(input.value(), properties.value(), key.value());
      ZORCRATE_RETURN_IF_ERROR(decrypted.status());
      owned_.push_back(std::move(decrypted.value()));
      return owned_.back().get();
    }

    return Fail(Error::kUnsupportedMethod,
                "метод " + MethodName(coder.method) +
                    " в архивах 7z пока не поддержан");
  }

  SeekableReader* source_;
  const StreamsInfo& info_;
  const std::vector<uint64_t>& pack_offsets_;
  const OpenOptions& options_;
  const Folder* folder_ = nullptr;
  std::vector<std::unique_ptr<Reader>> owned_;

  // Пароль спрашивается один раз на архив: в зашифрованном архиве из
  // тысячи файлов спрашивать на каждый недопустимо.
  std::string password_;
  bool password_known_ = false;
};

// --------------------------------------------------------------------------
// Читатель архива
// --------------------------------------------------------------------------

// В 7z нет проверочного значения пароля: неверный ключ даёт на выходе
// мусор, который распаковщик видит как повреждённые данные. Отличить одно
// от другого нельзя, но молчать об этом нельзя тем более — человек решит,
// что архив испорчен, и не станет пробовать пароль заново.
Status ExplainEncryptedFailure(const Status& status, bool encrypted) {
  if (status.ok() || !encrypted) return status;

  switch (status.code()) {
    case Error::kDataError:
    case Error::kCrcMismatch:
    case Error::kUnexpectedEnd:
    case Error::kUnsupportedMethod:
      return Fail(Error::kWrongPassword,
                  "данные не расшифровались — скорее всего, неверный пароль "
                  "(возможна и порча архива: 7z не хранит признака, по "
                  "которому их можно различить)");
    default:
      return status;
  }
}

class SevenZipReader : public ArchiveReader {
 public:
  SevenZipReader(SeekableReader* source, const OpenOptions& options)
      : source_(source), options_(options) {}

  Status Load(uint64_t base_offset);

  const ArchiveInfo& info() const override { return info_; }
  size_t EntryCount() const override { return entries_.size(); }
  const Entry& EntryAt(size_t index) const override { return entries_[index]; }

  Status Extract(const std::vector<size_t>& indices,
                 ExtractSink* sink) override;

 private:
  // Где лежит содержимое элемента: номер папки и номер подпотока в ней.
  struct Location {
    bool has_content = false;
    size_t folder = 0;
    size_t substream = 0;
  };

  Status ExtractFolder(size_t folder_index,
                       const std::vector<size_t>& wanted,
                       ExtractSink* sink, uint64_t* done, uint64_t total);

  SeekableReader* source_;
  OpenOptions options_;
  ArchiveInfo info_;
  StreamsInfo streams_;
  std::vector<uint64_t> pack_offsets_;
  std::vector<Entry> entries_;
  std::vector<Location> locations_;
  std::vector<std::vector<size_t>> folder_entries_;   // по папкам, по порядку
};

Status SevenZipReader::Load(uint64_t base_offset) {
  uint8_t header[kSignatureHeaderSize];
  ZORCRATE_RETURN_IF_ERROR(source_->ReadExactAt(base_offset, header,
                                           sizeof(header)));

  const uint32_t start_crc = ReadLe32(header + 8);
  const uint32_t computed = ComputeCrc32(header + 12, 20);
  if (start_crc != computed) {
    return Fail(Error::kBadFormat,
                "подпись архива 7z повреждена: контрольная сумма заголовка "
                "не совпала");
  }

  const uint64_t next_offset = ReadLe64(header + 12);
  const uint64_t next_size = ReadLe64(header + 20);
  const uint32_t next_crc = ReadLe32(header + 28);

  info_.format_name = "7z";
  info_.solid = true;

  if (next_size == 0) {
    return Status::Ok();   // пустой архив
  }
  if (next_size > (1ull << 32)) {
    return Fail(Error::kLimitExceeded, "оглавление 7z неправдоподобно велико");
  }

  // Оглавление лежит в конце архива. Если его там нет, причин две, и
  // человеку надо назвать обе: 7z разбивают на части побайтно, без
  // отдельных заголовков у частей, поэтому .7z.001 выглядит в точности
  // как усечённый архив.
  const uint64_t header_end =
      base_offset + kSignatureHeaderSize + next_offset + next_size;
  if (header_end > source_->Size()) {
    return Fail(Error::kUnsupported,
                "оглавление 7z лежит за концом файла: либо это часть "
                "многотомного архива (.001, .002 и так далее) — такие пока "
                "не поддержаны, — либо файл скачан не до конца");
  }

  std::vector<uint8_t> blob(static_cast<size_t>(next_size));
  ZORCRATE_RETURN_IF_ERROR(source_->ReadExactAt(
      base_offset + kSignatureHeaderSize + next_offset, blob.data(),
      blob.size()));
  if (ComputeCrc32(blob.data(), blob.size()) != next_crc) {
    return Fail(Error::kBadFormat, "оглавление 7z повреждено");
  }

  // Оглавление может быть сжато — тогда вместо него лежит описание потока,
  // который надо распаковать, чтобы получить настоящее оглавление.
  std::vector<uint8_t> decoded;
  {
    HeaderReader probe(blob.data(), blob.size());
    auto id = probe.ReadByte();
    ZORCRATE_RETURN_IF_ERROR(id.status());

    if (id.value() == kEncodedHeader) {
      StreamsInfo header_streams;
      ZORCRATE_RETURN_IF_ERROR(
          ReadStreamsInfo(probe, options_.limits, &header_streams));
      if (header_streams.folders.size() != 1) {
        return Fail(Error::kBadFormat,
                    "сжатое оглавление 7z должно быть одной папкой");
      }

      std::vector<uint64_t> offsets(header_streams.pack_sizes.size(), 0);
      uint64_t position =
          base_offset + kSignatureHeaderSize + header_streams.pack_position;
      for (size_t i = 0; i < header_streams.pack_sizes.size(); ++i) {
        offsets[i] = position;
        position += header_streams.pack_sizes[i];
      }

      auto size = header_streams.folders[0].UnpackedSize();
      ZORCRATE_RETURN_IF_ERROR(size.status());
      if (size.value() > (1ull << 32)) {
        return Fail(Error::kLimitExceeded,
                    "распакованное оглавление 7z неправдоподобно велико");
      }

      FolderDecoder decoder(source_, header_streams, offsets, options_);
      const bool header_encrypted = header_streams.folders[0].encrypted();
      info_.encrypted_names = header_encrypted;

      // Ошибка возможна уже при сборке цепочки кодеков: распаковщики,
      // читающие начало своего потока сразу, на неверном пароле видят
      // мусор ещё до первого байта данных.
      auto stream = decoder.Build(0);
      ZORCRATE_RETURN_IF_ERROR(
          ExplainEncryptedFailure(stream.status(), header_encrypted));

      decoded.resize(static_cast<size_t>(size.value()));

      Status unpacked = stream.value()->ReadExact(decoded.data(),
                                                  decoded.size());
      if (unpacked.ok() && header_streams.folders[0].has_crc &&
          ComputeCrc32(decoded.data(), decoded.size()) !=
              header_streams.folders[0].crc) {
        unpacked = Fail(Error::kCrcMismatch,
                        "распакованное оглавление 7z не сошлось по сумме");
      }
      ZORCRATE_RETURN_IF_ERROR(
          ExplainEncryptedFailure(unpacked, header_encrypted));
      blob.swap(decoded);
    }
  }

  // Разбор настоящего оглавления.
  HeaderReader reader(blob.data(), blob.size());
  auto id = reader.ReadByte();
  ZORCRATE_RETURN_IF_ERROR(id.status());
  if (id.value() != kHeader) {
    return Fail(Error::kBadFormat,
                "в оглавлении 7z ожидался заголовок, а стоит " +
                    std::to_string(id.value()));
  }

  std::vector<FileRecord> files;
  for (;;) {
    auto section = reader.ReadByte();
    ZORCRATE_RETURN_IF_ERROR(section.status());
    if (section.value() == kEnd) break;

    switch (section.value()) {
      case kArchiveProperties: {
        for (;;) {
          auto type = reader.ReadByte();
          ZORCRATE_RETURN_IF_ERROR(type.status());
          if (type.value() == kEnd) break;
          auto size = reader.ReadNumber();
          ZORCRATE_RETURN_IF_ERROR(size.status());
          ZORCRATE_RETURN_IF_ERROR(reader.Skip(size.value()));
        }
        break;
      }

      case kAdditionalStreamsInfo:
        return Fail(Error::kUnsupported,
                    "дополнительные потоки 7z не поддержаны");

      case kMainStreamsInfo:
        ZORCRATE_RETURN_IF_ERROR(
            ReadStreamsInfo(reader, options_.limits, &streams_));
        break;

      case kFilesInfo:
        ZORCRATE_RETURN_IF_ERROR(ReadFilesInfo(reader, options_.limits, &files));
        break;

      default:
        return Fail(Error::kBadFormat,
                    "неожиданный раздел оглавления 7z: " +
                        std::to_string(section.value()));
    }
  }

  // Смещения сжатых потоков: они лежат подряд, начиная с объявленного места.
  pack_offsets_.resize(streams_.pack_sizes.size());
  uint64_t position =
      base_offset + kSignatureHeaderSize + streams_.pack_position;
  for (size_t i = 0; i < streams_.pack_sizes.size(); ++i) {
    pack_offsets_[i] = position;
    position += streams_.pack_sizes[i];
  }

  // Сопоставление файлов с подпотоками: у файлов без содержимого его нет,
  // остальные идут подряд в том же порядке, что и подпотоки.
  folder_entries_.assign(streams_.folders.size(), {});
  entries_.reserve(files.size());
  locations_.reserve(files.size());

  size_t folder = 0;
  size_t in_folder = 0;
  size_t stream = 0;

  for (const FileRecord& file : files) {
    Entry entry;
    entry.path = file.name;
    // Разделитель внутри архива — косая черта, а 7z хранит обратную.
    std::replace(entry.path.begin(), entry.path.end(), '\\', '/');
    entry.modified = file.modified;
    entry.created = file.created;
    entry.accessed = file.accessed;
    entry.windows_attributes = file.attributes;

    if (file.attributes.has_value()) {
      // 7-Zip кладёт права POSIX в старшие биты, пометив их флагом.
      if ((file.attributes.value() & 0x8000) != 0) {
        entry.unix_mode = file.attributes.value() >> 16;
      }
      if ((file.attributes.value() & 0x10) != 0) {
        entry.kind = EntryKind::kDirectory;
      }
    }

    Location location;
    if (file.empty_stream) {
      // Пустой поток — это каталог, если не помечен как пустой файл.
      if (!file.empty_file && !file.anti) entry.kind = EntryKind::kDirectory;
      entry.size = 0;
      entry.packed_size = 0;
    } else {
      if (folder >= streams_.folders.size()) {
        return Fail(Error::kBadFormat, "в архиве 7z больше файлов, чем данных");
      }
      while (folder < streams_.folders.size() &&
             in_folder >= streams_.substream_counts[folder]) {
        ++folder;
        in_folder = 0;
      }
      if (folder >= streams_.folders.size() ||
          stream >= streams_.substream_sizes.size()) {
        return Fail(Error::kBadFormat, "в архиве 7z больше файлов, чем данных");
      }

      entry.size = streams_.substream_sizes[stream];
      if (streams_.substream_crc_defined[stream]) {
        entry.crc32 = streams_.substream_crcs[stream];
      }

      // В солид-блоке у отдельного файла своего сжатого размера нет: все
      // файлы папки сжаты одним потоком. Показываем долю, пропорциональную
      // распакованному размеру — это оценка, но она хотя бы складывается в
      // настоящий размер папки, а ноль выглядел бы ошибкой.
      {
        uint64_t folder_packed = 0;
        const Folder& current = streams_.folders[folder];
        for (uint64_t k = 0; k < current.pack_stream_count; ++k) {
          const size_t index = static_cast<size_t>(current.first_pack_stream + k);
          if (index < streams_.pack_sizes.size()) {
            folder_packed += streams_.pack_sizes[index];
          }
        }
        auto folder_unpacked = current.UnpackedSize();
        if (folder_unpacked.ok() && folder_unpacked.value() > 0) {
          entry.packed_size = static_cast<uint64_t>(
              static_cast<double>(folder_packed) *
              (static_cast<double>(entry.size) /
               static_cast<double>(folder_unpacked.value())));
        } else {
          entry.packed_size = folder_packed;
        }
      }
      entry.encrypted = streams_.folders[folder].encrypted();
      entry.method = MethodName(
          streams_.folders[folder].coders.back().method);
      for (size_t i = streams_.folders[folder].coders.size(); i-- > 1;) {
        entry.method += " + " +
                        MethodName(streams_.folders[folder].coders[i - 1].method);
      }

      location.has_content = true;
      location.folder = folder;
      location.substream = in_folder;
      folder_entries_[folder].push_back(entries_.size());

      ++in_folder;
      ++stream;
    }

    locations_.push_back(location);
    entries_.push_back(std::move(entry));
  }

  return Status::Ok();
}

Status SevenZipReader::ExtractFolder(size_t folder_index,
                                     const std::vector<size_t>& wanted,
                                     ExtractSink* sink, uint64_t* done,
                                     uint64_t total) {
  FolderDecoder decoder(source_, streams_, pack_offsets_, options_);
  auto stream = decoder.Build(folder_index);
  ZORCRATE_RETURN_IF_ERROR(ExplainEncryptedFailure(
      stream.status(), streams_.folders[folder_index].encrypted()));

  // Подпотоки лежат подряд: чтобы добраться до нужного, предыдущие
  // приходится прочитать. Это свойство формата, а не нашего кода.
  std::vector<uint8_t> buffer(256 * 1024);
  size_t next_wanted = 0;

  for (size_t entry_index : folder_entries_[folder_index]) {
    const Entry& entry = entries_[entry_index];
    const bool needed = next_wanted < wanted.size() &&
                        wanted[next_wanted] == entry_index;

    Writer* out = nullptr;
    if (needed) {
      auto target = sink->BeginEntry(entry_index, entry);
      ZORCRATE_RETURN_IF_ERROR(target.status());
      out = target.value();
      ++next_wanted;
    }

    Crc32 crc;
    uint64_t left = entry.size;
    Status result = Status::Ok();

    while (left > 0) {
      size_t want = buffer.size();
      if (want > left) want = static_cast<size_t>(left);

      auto got = stream.value()->Read(buffer.data(), want);
      if (!got.ok()) {
        result = got.status();
        break;
      }
      if (got.value() == 0) {
        result = Fail(Error::kUnexpectedEnd,
                      "данные папки 7z кончились раньше срока");
        break;
      }

      crc.Update(buffer.data(), got.value());
      if (out != nullptr) {
        result = out->Write(buffer.data(), got.value());
        if (!result.ok()) break;
      }

      left -= got.value();
      if (needed) {
        *done += got.value();
        if (!sink->ReportProgress(*done, total)) {
          result = Fail(Error::kCancelled, "операцию прервал пользователь");
          break;
        }
      }
    }

    if (result.ok() && entry.crc32.has_value() &&
        crc.value() != entry.crc32.value()) {
      result = Fail(Error::kCrcMismatch,
                    "контрольная сумма не совпала: " + entry.path);
    }
    result = ExplainEncryptedFailure(
        result, streams_.folders[folder_index].encrypted());

    if (needed) {
      ZORCRATE_RETURN_IF_ERROR(sink->EndEntry(entry_index, entry, result));
    }
    ZORCRATE_RETURN_IF_ERROR(result);

    if (next_wanted >= wanted.size()) break;   // дальше в этой папке не нужно
  }

  return Status::Ok();
}

Status SevenZipReader::Extract(const std::vector<size_t>& indices,
                               ExtractSink* sink) {
  if (sink == nullptr) return Fail(Error::kInvalidArgument, "нет приёмника");

  std::vector<size_t> targets = indices.empty() ? AllIndices() : indices;
  std::sort(targets.begin(), targets.end());
  targets.erase(std::unique(targets.begin(), targets.end()), targets.end());

  uint64_t total = 0;
  for (size_t index : targets) {
    if (index >= entries_.size()) {
      return Fail(Error::kInvalidArgument, "номер элемента за пределами архива");
    }
    total += entries_[index].size;
  }

  LimitTracker tracker(options_.limits);
  ZORCRATE_RETURN_IF_ERROR(tracker.AddUnpacked(total));

  // Элементы без содержимого отдаём сразу: каталоги и пустые файлы.
  std::vector<std::vector<size_t>> by_folder(streams_.folders.size());
  for (size_t index : targets) {
    const Location& location = locations_[index];
    if (!location.has_content) {
      auto target = sink->BeginEntry(index, entries_[index]);
      ZORCRATE_RETURN_IF_ERROR(target.status());
      ZORCRATE_RETURN_IF_ERROR(
          sink->EndEntry(index, entries_[index], Status::Ok()));
      continue;
    }
    by_folder[location.folder].push_back(index);
  }

  uint64_t done = 0;
  for (size_t folder = 0; folder < by_folder.size(); ++folder) {
    if (by_folder[folder].empty()) continue;
    ZORCRATE_RETURN_IF_ERROR(
        ExtractFolder(folder, by_folder[folder], sink, &done, total));
  }

  return Status::Ok();
}

}  // namespace

// --------------------------------------------------------------------------

bool LooksLikeSevenZip(const uint8_t* data, size_t size) {
  return size >= sizeof(kSignature) &&
         std::memcmp(data, kSignature, sizeof(kSignature)) == 0;
}

Result<ArchiveReaderPtr> Open(SeekableReader* source,
                              const OpenOptions& options) {
  if (source == nullptr) return Fail(Error::kInvalidArgument, "нет источника");
  if (source->Size() < kSignatureHeaderSize) {
    return Fail(Error::kNotArchive, "файл слишком мал для архива 7z");
  }

  uint8_t signature[sizeof(kSignature)];
  ZORCRATE_RETURN_IF_ERROR(source->ReadExactAt(0, signature, sizeof(signature)));
  if (!LooksLikeSevenZip(signature, sizeof(signature))) {
    return Fail(Error::kNotArchive, "не архив 7z");
  }

  auto reader = std::make_unique<SevenZipReader>(source, options);
  ZORCRATE_RETURN_IF_ERROR(reader->Load(0));
  return ArchiveReaderPtr(std::move(reader));
}

}  // namespace zorcrate::sevenzip
