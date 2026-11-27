#include "sevenzip_writer.h"

#include <algorithm>
#include <cstring>
#include <optional>
#include <vector>

#include "sevenzip_format.h"
#include "zorcrate/codec/charset.h"
#include "zorcrate/codec/crc32.h"
#include "zorcrate/codec/lzma_encoder.h"
#include "zorcrate/io/stream.h"

namespace zorcrate::sevenzip {
namespace {

// Сколько читать за раз из добавляемого файла.
constexpr size_t kReadChunk = 256 * 1024;

// Приводит путь к виду, принятому в 7z. В отличие от ZIP, каталог здесь
// не помечается завершающим слэшем: для этого есть признак в оглавлении.
std::string NormalizePath(const std::string& path) {
  std::string result = path;
  std::replace(result.begin(), result.end(), '\\', '/');

  // Ведущие слэши сделали бы путь абсолютным — в архиве так не пишут.
  size_t start = 0;
  while (start < result.size() && result[start] == '/') ++start;
  result.erase(0, start);

  // Повторные разделители и части «.» ни к чему: 7-Zip их не пишет, а
  // путь вида «./файл» в архиве выглядит ошибкой.
  std::string compact;
  compact.reserve(result.size());
  size_t position = 0;
  while (position < result.size()) {
    size_t end = result.find('/', position);
    if (end == std::string::npos) end = result.size();
    const std::string part = result.substr(position, end - position);
    if (!part.empty() && part != ".") {
      if (!compact.empty()) compact.push_back('/');
      compact += part;
    }
    position = end + 1;
  }
  return compact;
}

// Время Windows: сотни наносекунд от 1601 года. Обратное к FromFileTime
// в читателе.
uint64_t ToFileTime(const Timestamp& stamp) {
  constexpr int64_t kTicksPerSecond = 10'000'000;
  constexpr int64_t kSecondsTo1970 = 11'644'473'600;

  const int64_t seconds = stamp.unix_seconds + kSecondsTo1970;
  int64_t ticks = seconds * kTicksPerSecond +
                  static_cast<int64_t>(stamp.nanoseconds / 100);
  if (ticks < 0) ticks = 0;   // до 1601 года время в этом формате не выразить
  return static_cast<uint64_t>(ticks);
}

// --------------------------------------------------------------------------
// Сборка оглавления
// --------------------------------------------------------------------------

class HeaderBuilder {
 public:
  void Byte(uint8_t value) { data_.push_back(value); }

  void Bytes(const void* data, size_t size) {
    const auto* bytes = static_cast<const uint8_t*>(data);
    data_.insert(data_.end(), bytes, bytes + size);
  }

  // Число переменной длины: старшие биты первого байта говорят, сколько
  // байт идёт за ним, остаток первого байта — старшая часть значения.
  void Number(uint64_t value) {
    uint8_t first = 0;
    uint8_t mask = 0x80;
    int following = 0;
    for (; following < 8; ++following) {
      if (value < (uint64_t{1} << (7 * (following + 1)))) {
        first |= static_cast<uint8_t>(value >> (8 * following));
        break;
      }
      first |= mask;
      mask >>= 1;
    }
    data_.push_back(first);
    for (; following > 0; --following) {
      data_.push_back(static_cast<uint8_t>(value));
      value >>= 8;
    }
  }

  void Uint32(uint32_t value) {
    uint8_t bytes[4];
    WriteLe32(bytes, value);
    Bytes(bytes, sizeof(bytes));
  }

  void Uint64(uint64_t value) {
    uint8_t bytes[8];
    WriteLe64(bytes, value);
    Bytes(bytes, sizeof(bytes));
  }

  // Биты идут от старшего к младшему внутри байта.
  void BitVector(const std::vector<bool>& bits) {
    uint8_t byte = 0;
    uint8_t mask = 0x80;
    for (bool bit : bits) {
      if (bit) byte |= mask;
      mask >>= 1;
      if (mask == 0) {
        data_.push_back(byte);
        byte = 0;
        mask = 0x80;
      }
    }
    if (mask != 0x80) data_.push_back(byte);
  }

  static size_t BitVectorSize(size_t count) { return (count + 7) / 8; }

  const std::vector<uint8_t>& data() const { return data_; }

 private:
  std::vector<uint8_t> data_;
};

// --------------------------------------------------------------------------
// Вспомогательные потоки
// --------------------------------------------------------------------------

// Отдаёт сначала накопленный в памяти кусок, потом остаток источника.
// Нужен файлу, который больше сплошного блока: его начало уже прочитано,
// но держать в памяти весь файл нельзя.
class PrefixedReader : public Reader {
 public:
  PrefixedReader(std::vector<uint8_t> prefix, Reader* rest)
      : prefix_(std::move(prefix)), rest_(rest) {}

  Result<size_t> Read(void* buffer, size_t size) override {
    if (position_ < prefix_.size()) {
      const size_t take = std::min(size, prefix_.size() - position_);
      std::memcpy(buffer, prefix_.data() + position_, take);
      position_ += take;
      return take;
    }
    return rest_->Read(buffer, size);
  }

 private:
  std::vector<uint8_t> prefix_;
  Reader* rest_;
  size_t position_ = 0;
};

// Считает размер и контрольную сумму всего, что через него проходит.
class MeasuringReader : public Reader {
 public:
  explicit MeasuringReader(Reader* source) : source_(source) {}

  Result<size_t> Read(void* buffer, size_t size) override {
    auto got = source_->Read(buffer, size);
    if (!got.ok()) return got.status();
    crc_.Update(buffer, got.value());
    total_ += got.value();
    return got.value();
  }

  uint64_t total() const { return total_; }
  uint32_t crc() const { return crc_.value(); }

 private:
  Reader* source_;
  Crc32 crc_;
  uint64_t total_ = 0;
};

}  // namespace

// --------------------------------------------------------------------------
// Внутреннее устройство
// --------------------------------------------------------------------------

class SevenZipWriter::Impl {
 public:
  Impl(SeekableWriter* output, const WriteOptions& options)
      : output_(output), options_(options) {}

  // Пишет место под подпись: её значения известны только в конце.
  Status Begin() {
    uint8_t placeholder[kSignatureHeaderSize] = {};
    std::memcpy(placeholder, kSignature, sizeof(kSignature));
    placeholder[6] = 0;
    placeholder[7] = 4;
    return output_->Write(placeholder, sizeof(placeholder));
  }

  Status AddFile(const EntryRequest& request, Reader* content);
  Status AddDirectory(const EntryRequest& request);
  Status Finish();

  size_t entry_count() const { return records_.size(); }

 private:
  struct Record {
    std::string path;
    bool is_directory = false;
    bool has_stream = false;
    std::optional<Timestamp> modified;
    std::optional<uint32_t> attributes;
  };

  struct FolderInfo {
    bool copy = false;            // метод копирования вместо LZMA2
    uint8_t properties = 0;       // байт свойств LZMA2
    uint64_t packed = 0;
    uint64_t unpacked = 0;
    std::vector<uint64_t> sizes;  // размеры подпотоков
    std::vector<uint32_t> crcs;
  };

  Record MakeRecord(const EntryRequest& request, bool is_directory) const;
  Status FlushBlock();
  Status EncodeFolder(Reader* source, uint64_t expected, FolderInfo* folder);
  std::vector<uint8_t> BuildHeader() const;
  Status WriteSignature(uint64_t offset, uint64_t size, uint32_t crc);

  SeekableWriter* output_;
  WriteOptions options_;

  std::vector<Record> records_;
  std::vector<FolderInfo> folders_;

  // Накапливаемый сплошной блок и сведения о его подпотоках.
  std::vector<uint8_t> block_;
  std::vector<uint64_t> block_sizes_;
  std::vector<uint32_t> block_crcs_;

  uint64_t packed_total_ = 0;   // байт данных после подписи
};

SevenZipWriter::Impl::Record SevenZipWriter::Impl::MakeRecord(
    const EntryRequest& request, bool is_directory) const {
  Record record;
  record.path = NormalizePath(request.path);
  record.is_directory = is_directory;
  record.modified = request.modified;

  if (request.windows_attributes.has_value()) {
    record.attributes = request.windows_attributes.value();
  }
  if (is_directory) {
    record.attributes = record.attributes.value_or(0) | 0x10;
  }
  if (request.unix_mode.has_value()) {
    // Права POSIX 7-Zip кладёт в старшие биты, пометив их флагом 0x8000.
    record.attributes = (record.attributes.value_or(0) | 0x8000) |
                        (request.unix_mode.value() << 16);
  }
  return record;
}

Status SevenZipWriter::Impl::EncodeFolder(Reader* source, uint64_t expected,
                                          FolderInfo* folder) {
  if (options_.level == 0) {
    // Без сжатия данные переписываются как есть.
    std::vector<uint8_t> chunk(kReadChunk);
    uint64_t total = 0;
    while (true) {
      auto got = source->Read(chunk.data(), chunk.size());
      ZORCRATE_RETURN_IF_ERROR(got.status());
      if (got.value() == 0) break;
      ZORCRATE_RETURN_IF_ERROR(output_->Write(chunk.data(), got.value()));
      total += got.value();
    }
    folder->copy = true;
    folder->packed = total;
    folder->unpacked = total;
    return Status::Ok();
  }

  Lzma2EncodeOptions encode;
  encode.level = options_.level;
  encode.dictionary_size = options_.dictionary_size;
  encode.expected_size = expected;

  auto result = EncodeLzma2(source, output_, encode);
  ZORCRATE_RETURN_IF_ERROR(result.status());
  folder->copy = false;
  folder->properties = result.value().properties;
  folder->packed = result.value().packed;
  folder->unpacked = result.value().unpacked;
  return Status::Ok();
}

Status SevenZipWriter::Impl::FlushBlock() {
  if (block_sizes_.empty()) return Status::Ok();

  MemoryReader source(block_);
  FolderInfo folder;
  ZORCRATE_RETURN_IF_ERROR(EncodeFolder(&source, block_.size(), &folder));

  folder.sizes = std::move(block_sizes_);
  folder.crcs = std::move(block_crcs_);
  packed_total_ += folder.packed;
  folders_.push_back(std::move(folder));

  block_.clear();
  block_sizes_.clear();
  block_crcs_.clear();
  return Status::Ok();
}

Status SevenZipWriter::Impl::AddFile(const EntryRequest& request,
                                     Reader* content) {
  if (content == nullptr) {
    return Fail(Error::kInvalidArgument, "нет содержимого файла");
  }
  Record record = MakeRecord(request, false);

  const size_t start = block_.size();
  Crc32 crc;
  uint64_t size = 0;
  bool exhausted = false;

  // Читаем в блок, пока файл не кончится или пока блок не упрётся в предел.
  std::vector<uint8_t> chunk(kReadChunk);
  while (true) {
    const uint64_t room = options_.solid_block_size > block_.size()
                              ? options_.solid_block_size - block_.size()
                              : 0;
    if (room == 0) break;

    size_t want = chunk.size();
    if (want > room) want = static_cast<size_t>(room);
    auto got = content->Read(chunk.data(), want);
    ZORCRATE_RETURN_IF_ERROR(got.status());
    if (got.value() == 0) {
      exhausted = true;
      break;
    }
    crc.Update(chunk.data(), got.value());
    size += got.value();
    block_.insert(block_.end(), chunk.data(), chunk.data() + got.value());
  }

  if (exhausted) {
    if (size > 0) {
      record.has_stream = true;
      block_sizes_.push_back(size);
      block_crcs_.push_back(crc.value());
    }
    records_.push_back(std::move(record));
    if (block_.size() >= options_.solid_block_size) {
      ZORCRATE_RETURN_IF_ERROR(FlushBlock());
    }
    return Status::Ok();
  }

  // Файл не вместился в блок. Начало его уже прочитано, но держать в
  // памяти весь файл нельзя: он сжимается отдельной папкой, потоком.
  std::vector<uint8_t> prefix(block_.begin() + static_cast<ptrdiff_t>(start),
                              block_.end());
  block_.resize(start);
  ZORCRATE_RETURN_IF_ERROR(FlushBlock());   // предыдущие файлы — своей папкой

  PrefixedReader whole(std::move(prefix), content);
  MeasuringReader measured(&whole);
  FolderInfo folder;
  ZORCRATE_RETURN_IF_ERROR(EncodeFolder(&measured, 0, &folder));

  folder.sizes.push_back(measured.total());
  folder.crcs.push_back(measured.crc());
  packed_total_ += folder.packed;
  folders_.push_back(std::move(folder));

  record.has_stream = true;
  records_.push_back(std::move(record));
  return Status::Ok();
}

Status SevenZipWriter::Impl::AddDirectory(const EntryRequest& request) {
  records_.push_back(MakeRecord(request, true));
  return Status::Ok();
}

std::vector<uint8_t> SevenZipWriter::Impl::BuildHeader() const {
  HeaderBuilder h;
  h.Byte(kHeader);

  if (!folders_.empty()) {
    h.Byte(kMainStreamsInfo);

    // Сжатые потоки: по одному на папку, подряд сразу за подписью.
    h.Byte(kPackInfo);
    h.Number(0);
    h.Number(folders_.size());
    h.Byte(kSize);
    for (const FolderInfo& folder : folders_) h.Number(folder.packed);
    h.Byte(kEnd);

    // Кодеки.
    h.Byte(kUnpackInfo);
    h.Byte(kFolder);
    h.Number(folders_.size());
    h.Byte(0);   // описания лежат здесь же, а не в отдельном потоке
    for (const FolderInfo& folder : folders_) {
      h.Number(1);   // один кодек на папку
      if (folder.copy) {
        h.Byte(0x01);             // номер метода в один байт, свойств нет
        h.Byte(kMethodCopy);
      } else {
        h.Byte(0x21);             // номер в один байт, свойства есть
        h.Byte(kMethodLzma2);
        h.Number(1);
        h.Byte(folder.properties);
      }
    }
    h.Byte(kCodersUnpackSize);
    for (const FolderInfo& folder : folders_) h.Number(folder.unpacked);
    h.Byte(kEnd);

    // Подпотоки: какие файлы лежат в каких папках.
    h.Byte(kSubStreamsInfo);

    bool uneven = false;
    bool need_sizes = false;
    for (const FolderInfo& folder : folders_) {
      if (folder.sizes.size() != 1) uneven = true;
      if (folder.sizes.size() > 1) need_sizes = true;
    }
    if (uneven) {
      h.Byte(kNumUnpackStream);
      for (const FolderInfo& folder : folders_) h.Number(folder.sizes.size());
    }
    if (need_sizes) {
      // Последний подпоток папки не записывают: он равен остатку.
      h.Byte(kSize);
      for (const FolderInfo& folder : folders_) {
        for (size_t i = 0; i + 1 < folder.sizes.size(); ++i) {
          h.Number(folder.sizes[i]);
        }
      }
    }
    h.Byte(kCrc);
    h.Byte(1);   // суммы есть у всех подпотоков
    for (const FolderInfo& folder : folders_) {
      for (uint32_t value : folder.crcs) h.Uint32(value);
    }
    h.Byte(kEnd);

    h.Byte(kEnd);   // конец MainStreamsInfo
  }

  if (!records_.empty()) {
    h.Byte(kFilesInfo);
    h.Number(records_.size());

    // Элементы без потока данных: каталоги и пустые файлы.
    std::vector<bool> empty_stream;
    std::vector<bool> empty_file;
    bool has_empty_stream = false;
    bool has_empty_file = false;
    for (const Record& record : records_) {
      empty_stream.push_back(!record.has_stream);
      if (!record.has_stream) {
        has_empty_stream = true;
        empty_file.push_back(!record.is_directory);
        if (!record.is_directory) has_empty_file = true;
      }
    }

    if (has_empty_stream) {
      h.Byte(kEmptyStream);
      h.Number(HeaderBuilder::BitVectorSize(empty_stream.size()));
      h.BitVector(empty_stream);

      if (has_empty_file) {
        h.Byte(kEmptyFile);
        h.Number(HeaderBuilder::BitVectorSize(empty_file.size()));
        h.BitVector(empty_file);
      }
    }

    // Имена: UTF-16 младшим байтом вперёд, каждое с нулём на конце.
    std::vector<uint8_t> names;
    for (const Record& record : records_) {
      const std::vector<uint8_t> utf16 = Utf8ToUtf16Le(record.path);
      names.insert(names.end(), utf16.begin(), utf16.end());
      names.push_back(0);
      names.push_back(0);
    }
    h.Byte(kName);
    h.Number(1 + names.size());
    h.Byte(0);   // имена лежат здесь же
    h.Bytes(names.data(), names.size());

    // Время изменения.
    std::vector<bool> time_defined;
    size_t times = 0;
    for (const Record& record : records_) {
      time_defined.push_back(record.modified.has_value());
      if (record.modified.has_value()) ++times;
    }
    if (times > 0) {
      const bool all = times == records_.size();
      size_t size = 1 + 1 + 8 * times;
      if (!all) size += HeaderBuilder::BitVectorSize(time_defined.size());

      h.Byte(kModifiedTime);
      h.Number(size);
      h.Byte(all ? 1 : 0);
      if (!all) h.BitVector(time_defined);
      h.Byte(0);
      for (const Record& record : records_) {
        if (record.modified.has_value()) {
          h.Uint64(ToFileTime(record.modified.value()));
        }
      }
    }

    // Атрибуты Windows, в них же права POSIX.
    std::vector<bool> attribute_defined;
    size_t attributes = 0;
    for (const Record& record : records_) {
      attribute_defined.push_back(record.attributes.has_value());
      if (record.attributes.has_value()) ++attributes;
    }
    if (attributes > 0) {
      const bool all = attributes == records_.size();
      size_t size = 1 + 1 + 4 * attributes;
      if (!all) size += HeaderBuilder::BitVectorSize(attribute_defined.size());

      h.Byte(kWinAttributes);
      h.Number(size);
      h.Byte(all ? 1 : 0);
      if (!all) h.BitVector(attribute_defined);
      h.Byte(0);
      for (const Record& record : records_) {
        if (record.attributes.has_value()) h.Uint32(record.attributes.value());
      }
    }

    h.Byte(kEnd);   // конец FilesInfo
  }

  h.Byte(kEnd);   // конец Header
  return h.data();
}

Status SevenZipWriter::Impl::WriteSignature(uint64_t offset, uint64_t size,
                                            uint32_t crc) {
  uint8_t header[kSignatureHeaderSize] = {};
  std::memcpy(header, kSignature, sizeof(kSignature));
  header[6] = 0;
  header[7] = 4;
  WriteLe64(header + 12, offset);
  WriteLe64(header + 20, size);
  WriteLe32(header + 28, crc);
  WriteLe32(header + 8, ComputeCrc32(header + 12, 20));

  ZORCRATE_RETURN_IF_ERROR(output_->Seek(0));
  return output_->Write(header, sizeof(header));
}

Status SevenZipWriter::Impl::Finish() {
  ZORCRATE_RETURN_IF_ERROR(FlushBlock());

  const std::vector<uint8_t> header = BuildHeader();

  // Пустой архив — одна подпись и ничего больше.
  if (records_.empty()) {
    return WriteSignature(0, 0, 0);
  }

  std::vector<uint8_t> tail = header;
  uint64_t tail_offset = packed_total_;

  if (options_.compress_header && header.size() > 64) {
    // Сжатое оглавление: сначала в файл идут сжатые байты, а в конце —
    // короткое описание того, как их распаковать.
    const uint64_t data_offset = packed_total_;
    MemoryReader source(header);
    FolderInfo folder;
    ZORCRATE_RETURN_IF_ERROR(EncodeFolder(&source, header.size(), &folder));
    packed_total_ += folder.packed;

    HeaderBuilder h;
    h.Byte(kEncodedHeader);
    h.Byte(kPackInfo);
    h.Number(data_offset);
    h.Number(1);
    h.Byte(kSize);
    h.Number(folder.packed);
    h.Byte(kEnd);
    h.Byte(kUnpackInfo);
    h.Byte(kFolder);
    h.Number(1);
    h.Byte(0);
    h.Number(1);
    if (folder.copy) {
      h.Byte(0x01);
      h.Byte(kMethodCopy);
    } else {
      h.Byte(0x21);
      h.Byte(kMethodLzma2);
      h.Number(1);
      h.Byte(folder.properties);
    }
    h.Byte(kCodersUnpackSize);
    h.Number(folder.unpacked);
    h.Byte(kCrc);
    h.Byte(1);
    h.Uint32(ComputeCrc32(header.data(), header.size()));
    h.Byte(kEnd);
    h.Byte(kEnd);

    tail = h.data();
    tail_offset = packed_total_;
  }

  ZORCRATE_RETURN_IF_ERROR(output_->Write(tail.data(), tail.size()));
  return WriteSignature(tail_offset, tail.size(),
                        ComputeCrc32(tail.data(), tail.size()));
}

// --------------------------------------------------------------------------

SevenZipWriter::SevenZipWriter(std::unique_ptr<Impl> impl)
    : impl_(std::move(impl)) {}

SevenZipWriter::~SevenZipWriter() = default;

Result<std::unique_ptr<SevenZipWriter>> SevenZipWriter::Create(
    SeekableWriter* output, const WriteOptions& options) {
  if (output == nullptr) {
    return Fail(Error::kInvalidArgument, "нет приёмника");
  }
  if (options.level < 0 || options.level > 9) {
    return Fail(Error::kInvalidArgument,
                "уровень сжатия вне диапазона 0-9: " +
                    std::to_string(options.level));
  }
  if (options.solid_block_size == 0) {
    return Fail(Error::kInvalidArgument, "нулевой размер сплошного блока");
  }

  auto impl = std::make_unique<Impl>(output, options);
  ZORCRATE_RETURN_IF_ERROR(impl->Begin());
  return std::unique_ptr<SevenZipWriter>(new SevenZipWriter(std::move(impl)));
}

Status SevenZipWriter::AddFile(const EntryRequest& request, Reader* content) {
  return impl_->AddFile(request, content);
}

Status SevenZipWriter::AddDirectory(const EntryRequest& request) {
  return impl_->AddDirectory(request);
}

Status SevenZipWriter::AddSymlink(const EntryRequest& request,
                                  const std::string& target) {
  // Ссылка хранится как файл, содержимым которого служит её цель, а
  // признаком — права POSIX в атрибутах. Так делает p7zip, и так же это
  // читает наш разбор.
  EntryRequest copy = request;
  copy.kind = EntryKind::kSymlink;
  if (!copy.unix_mode.has_value()) {
    copy.unix_mode = 0120777;   // S_IFLNK с правами 777
  }
  MemoryReader content(target.data(), target.size());
  return impl_->AddFile(copy, &content);
}

Status SevenZipWriter::Finish() { return impl_->Finish(); }

size_t SevenZipWriter::entry_count() const { return impl_->entry_count(); }

}  // namespace zorcrate::sevenzip
