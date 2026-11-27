#include "cab_reader.h"

#include <algorithm>
#include <cstring>
#include <memory>
#include <vector>

#include "zorcrate/archive/dos_time.h"
#include "zorcrate/archive/limits.h"
#include "zorcrate/codec/charset.h"
#include "zorcrate/codec/inflate.h"
#include "zorcrate/codec/lzx.h"

namespace zorcrate::cab {
namespace {

constexpr uint8_t kSignature[4] = {'M', 'S', 'C', 'F'};
constexpr size_t kHeaderSize = 36;
constexpr size_t kFolderSize = 8;
constexpr size_t kFileSize = 16;
constexpr size_t kDataHeaderSize = 8;

// Длина распакованного блока ограничена форматом: 32 КБ ровно столько же,
// сколько окно deflate, и это не совпадение — MSZIP переносит окно между
// блоками.
constexpr size_t kMaxBlockSize = 32768;

constexpr uint16_t kFlagPrevCabinet = 0x0001;
constexpr uint16_t kFlagNextCabinet = 0x0002;
constexpr uint16_t kFlagReservePresent = 0x0004;

constexpr uint16_t kCompressionMask = 0x000F;
constexpr uint16_t kCompressionNone = 0;
constexpr uint16_t kCompressionMsZip = 1;
constexpr uint16_t kCompressionQuantum = 2;
constexpr uint16_t kCompressionLzx = 3;

// Особые номера папки у файла: он начался в предыдущем архиве, продолжится
// в следующем, или и то и другое.
constexpr uint16_t kFolderContinuedFrom = 0xFFFD;
constexpr uint16_t kFolderContinuedTo = 0xFFFE;
constexpr uint16_t kFolderContinuedBoth = 0xFFFF;

// Атрибут, которым помечено имя в UTF-8: без него имя записано в кодовой
// странице системы, где собирался архив.
constexpr uint16_t kAttributeNameIsUtf8 = 0x80;

std::string MethodName(uint16_t compression) {
  switch (compression & kCompressionMask) {
    case kCompressionNone:    return "Store";
    case kCompressionMsZip:   return "MSZIP";
    case kCompressionQuantum: return "Quantum";
    case kCompressionLzx:     return "LZX";
    default:                  return "метод " +
                                     std::to_string(compression & kCompressionMask);
  }
}

struct Folder {
  uint32_t data_offset = 0;    // где лежит первый блок
  uint16_t block_count = 0;
  uint16_t compression = 0;
};

struct FileRecord {
  std::string name;
  uint32_t size = 0;
  uint32_t offset_in_folder = 0;
  uint16_t folder = 0;
  uint16_t date = 0;
  uint16_t time = 0;
  uint16_t attributes = 0;
};

// --------------------------------------------------------------------------
// Распаковка папки
// --------------------------------------------------------------------------

// Поток сжатых данных папки, склеенный из блоков.
//
// MSZIP устроен так, что каждый блок — самостоятельный поток, а LZX идёт
// сплошняком через все блоки сразу. Поэтому для него нужен источник,
// который переходит от блока к блоку, снимая их заголовки.
class BlockChainReader : public Reader {
 public:
  BlockChainReader(SeekableReader* source, const Folder& folder,
                   uint16_t data_reserve)
      : source_(source), folder_(folder), data_reserve_(data_reserve),
        position_(folder.data_offset) {}

  Result<size_t> Read(void* buffer, size_t size) override {
    auto* out = static_cast<uint8_t*>(buffer);
    size_t produced = 0;

    while (produced < size) {
      if (block_left_ == 0) {
        if (blocks_done_ >= folder_.block_count) break;

        uint8_t header[kDataHeaderSize];
        ZORCRATE_RETURN_IF_ERROR(
            source_->ReadExactAt(position_, header, sizeof(header)));
        position_ += sizeof(header) + data_reserve_;

        block_left_ = ReadLe16(header + 4);
        last_unpacked_ = ReadLe16(header + 6);
        ++blocks_done_;
        if (block_left_ == 0) continue;
      }

      size_t take = size - produced;
      if (take > block_left_) take = block_left_;
      ZORCRATE_RETURN_IF_ERROR(source_->ReadExactAt(position_, out + produced, take));
      position_ += take;
      block_left_ -= static_cast<uint16_t>(take);
      produced += take;
    }
    return produced;
  }

  uint16_t last_unpacked() const { return last_unpacked_; }

 private:
  SeekableReader* source_;
  Folder folder_;
  uint16_t data_reserve_;
  uint64_t position_;
  uint16_t blocks_done_ = 0;
  uint16_t block_left_ = 0;
  uint16_t last_unpacked_ = 0;
};

// Папка читается целиком и последовательно: формат не даёт добраться до
// середины. Данные отдаются порциями по мере распаковки блоков, чтобы в
// памяти не держать весь поток.
class FolderStream {
 public:
  FolderStream(SeekableReader* source, const Folder& folder,
               uint16_t data_reserve)
      : source_(source), folder_(folder), data_reserve_(data_reserve),
        position_(folder.data_offset) {}

  // Готовит распаковщик. Отдельно от конструктора, потому что для LZX
  // приходится заранее обойти заголовки блоков.
  Status Prepare();

  // Распаковывает следующий блок в buffer. Возвращает 0, когда блоки
  // кончились.
  Result<size_t> NextBlock(std::vector<uint8_t>* buffer);

 private:
  SeekableReader* source_;
  Folder folder_;
  uint16_t data_reserve_;
  uint64_t position_;
  uint16_t blocks_done_ = 0;

  // Хвост предыдущего блока: MSZIP ссылается на него назад.
  std::vector<uint8_t> history_;

  // Для LZX: сплошной поток через все блоки и размеры кадров.
  std::unique_ptr<BlockChainReader> chain_;
  std::unique_ptr<LzxDecoder> lzx_;
  std::vector<uint16_t> frame_sizes_;
};

Status FolderStream::Prepare() {
  if ((folder_.compression & kCompressionMask) != kCompressionLzx) {
    return Status::Ok();
  }

  // Размер окна записан в старшем байте поля метода.
  const uint32_t window_bits = (folder_.compression >> 8) & 0x1F;
  auto decoder = LzxDecoder::Create(window_bits);
  ZORCRATE_RETURN_IF_ERROR(decoder.status());
  lzx_ = std::move(decoder.value());

  // Длины кадров известны только из заголовков блоков, а распаковщику
  // нужно знать заранее, сколько байт просить: последний кадр короче.
  uint64_t scan = folder_.data_offset;
  frame_sizes_.reserve(folder_.block_count);
  for (uint16_t i = 0; i < folder_.block_count; ++i) {
    uint8_t header[kDataHeaderSize];
    ZORCRATE_RETURN_IF_ERROR(source_->ReadExactAt(scan, header, sizeof(header)));
    const uint16_t packed = ReadLe16(header + 4);
    const uint16_t unpacked = ReadLe16(header + 6);
    if (unpacked > kMaxBlockSize) {
      return Fail(Error::kBadFormat, "блок cab длиннее допустимого");
    }
    frame_sizes_.push_back(unpacked);
    scan += kDataHeaderSize + data_reserve_ + packed;
  }

  chain_ = std::make_unique<BlockChainReader>(source_, folder_, data_reserve_);
  return Status::Ok();
}

Result<size_t> FolderStream::NextBlock(std::vector<uint8_t>* buffer) {
  if (blocks_done_ >= folder_.block_count) return size_t{0};

  // LZX читает сплошной поток, а не отдельные блоки: заголовки снимает
  // склеивающий источник, а распаковщик выдаёт кадры по 32 КБ.
  if (lzx_ != nullptr) {
    const size_t frame = frame_sizes_[blocks_done_];
    ++blocks_done_;
    if (frame == 0) {
      return Fail(Error::kUnsupported,
                  "архив cab продолжается в следующем файле");
    }
    buffer->assign(frame, 0);
    ZORCRATE_RETURN_IF_ERROR(lzx_->DecodeFrame(chain_.get(), buffer->data(), frame));
    return buffer->size();
  }

  uint8_t header[kDataHeaderSize];
  ZORCRATE_RETURN_IF_ERROR(source_->ReadExactAt(position_, header, sizeof(header)));
  position_ += sizeof(header) + data_reserve_;

  const uint16_t packed = ReadLe16(header + 4);
  const uint16_t unpacked = ReadLe16(header + 6);
  ++blocks_done_;

  if (unpacked > kMaxBlockSize) {
    return Fail(Error::kBadFormat, "блок cab длиннее допустимого");
  }
  if (unpacked == 0) {
    // Нулевая длина означает, что данные продолжаются в следующем файле
    // архива — для нас это конец.
    return Fail(Error::kUnsupported,
                "архив cab продолжается в следующем файле");
  }

  std::vector<uint8_t> compressed(packed);
  ZORCRATE_RETURN_IF_ERROR(
      source_->ReadExactAt(position_, compressed.data(), compressed.size()));
  position_ += packed;

  buffer->clear();

  const uint16_t method = folder_.compression & kCompressionMask;
  if (method == kCompressionNone) {
    if (packed != unpacked) {
      return Fail(Error::kBadFormat, "несжатый блок cab неверной длины");
    }
    buffer->swap(compressed);
  } else if (method == kCompressionMsZip) {
    // Каждый блок MSZIP начинается с двух букв «CK» — по ним и отличают
    // этот метод от обычного deflate.
    if (compressed.size() < 2 || compressed[0] != 'C' || compressed[1] != 'K') {
      return Fail(Error::kBadFormat, "блок MSZIP без признака CK");
    }

    MemoryReader input(compressed.data() + 2, compressed.size() - 2);
    MemoryWriter output;

    InflateOptions options;
    options.wrapper = DeflateWrapper::kRaw;
    options.output_limit = unpacked;
    if (!history_.empty()) {
      options.dictionary = history_.data();
      options.dictionary_size = history_.size();
    }

    auto stats = Inflate(&input, &output, options);
    ZORCRATE_RETURN_IF_ERROR(stats.status());
    *buffer = output.TakeData();
  } else {
    return Fail(Error::kUnsupportedMethod,
                "метод " + MethodName(folder_.compression) +
                    " в архивах cab пока не поддержан");
  }

  if (buffer->size() != unpacked) {
    return Fail(Error::kDataError,
                "блок cab распакован не в заявленный размер");
  }

  // Готовим окно для следующего блока.
  if (method == kCompressionMsZip) {
    history_.insert(history_.end(), buffer->begin(), buffer->end());
    if (history_.size() > kMaxBlockSize) {
      history_.erase(history_.begin(),
                     history_.end() - static_cast<long>(kMaxBlockSize));
    }
  }
  return buffer->size();
}

// --------------------------------------------------------------------------
// Читатель архива
// --------------------------------------------------------------------------

class CabReader : public ArchiveReader {
 public:
  CabReader(SeekableReader* source, const OpenOptions& options)
      : source_(source), options_(options) {}

  Status Load();

  const ArchiveInfo& info() const override { return info_; }
  size_t EntryCount() const override { return entries_.size(); }
  const Entry& EntryAt(size_t index) const override { return entries_[index]; }

  Status Extract(const std::vector<size_t>& indices,
                 ExtractSink* sink) override;

 private:
  Status ExtractFolder(size_t folder_index, const std::vector<size_t>& wanted,
                       ExtractSink* sink, uint64_t* done, uint64_t total);

  SeekableReader* source_;
  OpenOptions options_;
  ArchiveInfo info_;

  std::vector<Folder> folders_;
  std::vector<Entry> entries_;
  std::vector<FileRecord> files_;
  std::vector<std::vector<size_t>> folder_entries_;
  uint16_t folder_reserve_ = 0;
  uint16_t data_reserve_ = 0;
};

Status CabReader::Load() {
  const uint64_t size = source_->Size();
  if (size < kHeaderSize) {
    return Fail(Error::kNotArchive, "файл слишком мал для архива cab");
  }

  uint8_t header[kHeaderSize];
  ZORCRATE_RETURN_IF_ERROR(source_->ReadExactAt(0, header, sizeof(header)));
  if (std::memcmp(header, kSignature, sizeof(kSignature)) != 0) {
    return Fail(Error::kNotArchive, "не архив cab");
  }

  const uint32_t files_offset = ReadLe32(header + 16);
  const uint16_t folder_count = ReadLe16(header + 26);
  const uint16_t file_count = ReadLe16(header + 28);
  const uint16_t flags = ReadLe16(header + 30);

  info_.format_name = "cab";
  info_.solid = true;   // файлы одной папки сжаты общим потоком

  if ((flags & (kFlagPrevCabinet | kFlagNextCabinet)) != 0) {
    info_.multivolume = true;
    return Fail(Error::kUnsupported,
                "архивы cab из нескольких файлов пока не поддержаны");
  }
  if (folder_count == 0 || file_count == 0) {
    return Fail(Error::kBadFormat, "в архиве cab нет папок или файлов");
  }
  if (folder_count > options_.limits.max_entries ||
      file_count > options_.limits.max_entries) {
    return Fail(Error::kLimitExceeded, "слишком много элементов в архиве cab");
  }

  uint64_t position = kHeaderSize;

  // Необязательные поля заголовка идут сразу за ним, и без их учёта
  // сместится всё остальное.
  if ((flags & kFlagReservePresent) != 0) {
    uint8_t reserve[4];
    ZORCRATE_RETURN_IF_ERROR(source_->ReadExactAt(position, reserve, 4));
    const uint16_t header_reserve = ReadLe16(reserve);
    folder_reserve_ = reserve[2];
    data_reserve_ = reserve[3];
    position += 4 + header_reserve;
  }

  // Папки.
  folders_.resize(folder_count);
  for (Folder& folder : folders_) {
    uint8_t raw[kFolderSize];
    ZORCRATE_RETURN_IF_ERROR(source_->ReadExactAt(position, raw, sizeof(raw)));
    position += kFolderSize + folder_reserve_;

    folder.data_offset = ReadLe32(raw);
    folder.block_count = ReadLe16(raw + 4);
    folder.compression = ReadLe16(raw + 6);

    if (folder.data_offset >= size) {
      return Fail(Error::kBadFormat, "папка cab указывает за пределы файла");
    }
  }

  // Файлы.
  position = files_offset;
  files_.resize(file_count);
  folder_entries_.assign(folder_count, {});

  for (FileRecord& file : files_) {
    uint8_t raw[kFileSize];
    ZORCRATE_RETURN_IF_ERROR(source_->ReadExactAt(position, raw, sizeof(raw)));
    position += kFileSize;

    file.size = ReadLe32(raw);
    file.offset_in_folder = ReadLe32(raw + 4);
    file.folder = ReadLe16(raw + 8);
    file.date = ReadLe16(raw + 10);
    file.time = ReadLe16(raw + 12);
    file.attributes = ReadLe16(raw + 14);

    // Имя оканчивается нулём, длина заранее неизвестна.
    std::string name;
    for (;;) {
      uint8_t byte = 0;
      ZORCRATE_RETURN_IF_ERROR(source_->ReadExactAt(position, &byte, 1));
      ++position;
      if (byte == 0) break;
      name.push_back(static_cast<char>(byte));
      if (name.size() > options_.limits.max_path_length) {
        return Fail(Error::kLimitExceeded, "слишком длинное имя в архиве cab");
      }
    }

    // Признак в атрибутах говорит, что имя уже в UTF-8; иначе это кодовая
    // страница системы, где собирали архив.
    if ((file.attributes & kAttributeNameIsUtf8) != 0) {
      file.name = name;
    } else if (IsValidUtf8(name)) {
      file.name = name;
    } else {
      file.name = DecodeToUtf8(name, Charset::kCp1251);
    }
  }

  // Сжатый размер папки: её данные занимают всё от начала до начала
  // следующей папки. Точное значение потребовало бы обойти заголовки всех
  // блоков, а разница с этой оценкой — несколько байт на блок.
  std::vector<uint64_t> folder_packed(folders_.size(), 0);
  std::vector<uint64_t> folder_unpacked(folders_.size(), 0);
  for (size_t i = 0; i < folders_.size(); ++i) {
    const uint64_t end = (i + 1 < folders_.size())
                             ? folders_[i + 1].data_offset
                             : size;
    folder_packed[i] = end > folders_[i].data_offset
                           ? end - folders_[i].data_offset
                           : 0;
  }
  for (const FileRecord& file : files_) {
    if (file.folder < folders_.size()) folder_unpacked[file.folder] += file.size;
  }

  // Элементы в том же порядке, в каком они лежат в архиве.
  entries_.reserve(files_.size());
  for (size_t index = 0; index < files_.size(); ++index) {
    const FileRecord& file = files_[index];

    Entry entry;
    entry.path = file.name;
    std::replace(entry.path.begin(), entry.path.end(), '\\', '/');
    entry.size = file.size;
    entry.windows_attributes = file.attributes & 0x3F;   // без служебных бит
    entry.modified = DosTimeToTimestamp(file.date, file.time);

    if (file.folder >= folders_.size()) {
      if (file.folder == kFolderContinuedFrom ||
          file.folder == kFolderContinuedTo ||
          file.folder == kFolderContinuedBoth) {
        return Fail(Error::kUnsupported,
                    "файл \"" + file.name +
                        "\" продолжается в другом файле архива cab");
      }
      return Fail(Error::kBadFormat, "файл cab указывает на несуществующую папку");
    }

    entry.method = MethodName(folders_[file.folder].compression);

    // Внутри папки файлы сжаты общим потоком, и своего сжатого размера у
    // каждого нет. Показываем долю, пропорциональную распакованному
    // размеру: ноль выглядел бы ошибкой.
    if (folder_unpacked[file.folder] > 0) {
      entry.packed_size = static_cast<uint64_t>(
          static_cast<double>(folder_packed[file.folder]) *
          (static_cast<double>(file.size) /
           static_cast<double>(folder_unpacked[file.folder])));
    }
    folder_entries_[file.folder].push_back(index);
    entries_.push_back(std::move(entry));
  }

  // Внутри папки файлы обязаны идти по возрастанию смещения: распаковка
  // последовательная, и вернуться назад нельзя.
  for (std::vector<size_t>& group : folder_entries_) {
    std::sort(group.begin(), group.end(), [this](size_t a, size_t b) {
      return files_[a].offset_in_folder < files_[b].offset_in_folder;
    });
  }
  return Status::Ok();
}

Status CabReader::ExtractFolder(size_t folder_index,
                                const std::vector<size_t>& wanted,
                                ExtractSink* sink, uint64_t* done,
                                uint64_t total) {
  FolderStream stream(source_, folders_[folder_index], data_reserve_);
  ZORCRATE_RETURN_IF_ERROR(stream.Prepare());

  std::vector<uint8_t> block;
  uint64_t stream_position = 0;   // сколько распакованного уже прочитано
  size_t block_used = 0;
  bool stream_ended = false;

  // Читает ровно size байт потока папки, выдавая их по частям.
  auto read_stream = [&](auto&& consume, uint64_t size) -> Status {
    uint64_t left = size;
    while (left > 0) {
      if (block_used >= block.size()) {
        if (stream_ended) {
          return Fail(Error::kUnexpectedEnd,
                      "данные папки cab кончились раньше срока");
        }
        auto got = stream.NextBlock(&block);
        ZORCRATE_RETURN_IF_ERROR(got.status());
        block_used = 0;
        if (got.value() == 0) {
          stream_ended = true;
          continue;
        }
      }

      size_t take = block.size() - block_used;
      if (take > left) take = static_cast<size_t>(left);
      ZORCRATE_RETURN_IF_ERROR(consume(block.data() + block_used, take));
      block_used += take;
      stream_position += take;
      left -= take;
    }
    return Status::Ok();
  };

  auto skip = [](const uint8_t*, size_t) { return Status::Ok(); };

  size_t next_wanted = 0;
  for (size_t entry_index : folder_entries_[folder_index]) {
    const Entry& entry = entries_[entry_index];
    const uint64_t start = files_[entry_index].offset_in_folder;

    if (start < stream_position) {
      return Fail(Error::kBadFormat,
                  "файлы в папке cab идут не по порядку: " + entry.path);
    }
    // Промежуток до начала файла всё равно приходится распаковать: это
    // свойство сплошного потока, а не нашего кода.
    ZORCRATE_RETURN_IF_ERROR(read_stream(skip, start - stream_position));

    const bool needed = next_wanted < wanted.size() &&
                        wanted[next_wanted] == entry_index;
    if (!needed) {
      ZORCRATE_RETURN_IF_ERROR(read_stream(skip, entry.size));
      continue;
    }
    ++next_wanted;

    auto target = sink->BeginEntry(entry_index, entry);
    ZORCRATE_RETURN_IF_ERROR(target.status());
    Writer* out = target.value();

    Status result = read_stream(
        [&](const uint8_t* data, size_t size) -> Status {
          if (out != nullptr) ZORCRATE_RETURN_IF_ERROR(out->Write(data, size));
          *done += size;
          if (!sink->ReportProgress(*done, total)) {
            return Fail(Error::kCancelled, "операцию прервал пользователь");
          }
          return Status::Ok();
        },
        entry.size);

    ZORCRATE_RETURN_IF_ERROR(sink->EndEntry(entry_index, entry, result));
    ZORCRATE_RETURN_IF_ERROR(result);

    if (next_wanted >= wanted.size()) break;
  }
  return Status::Ok();
}

Status CabReader::Extract(const std::vector<size_t>& indices,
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

  // Разложить по папкам и внутри каждой — по порядку в потоке.
  std::vector<std::vector<size_t>> by_folder(folders_.size());
  for (size_t index : targets) {
    by_folder[files_[index].folder].push_back(index);
  }
  for (size_t folder = 0; folder < by_folder.size(); ++folder) {
    std::sort(by_folder[folder].begin(), by_folder[folder].end(),
              [this](size_t a, size_t b) {
                return files_[a].offset_in_folder < files_[b].offset_in_folder;
              });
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

bool LooksLikeCab(const uint8_t* data, size_t size) {
  return size >= sizeof(kSignature) &&
         std::memcmp(data, kSignature, sizeof(kSignature)) == 0;
}

Result<ArchiveReaderPtr> Open(SeekableReader* source,
                              const OpenOptions& options) {
  if (source == nullptr) return Fail(Error::kInvalidArgument, "нет источника");

  auto reader = std::make_unique<CabReader>(source, options);
  ZORCRATE_RETURN_IF_ERROR(reader->Load());
  return ArchiveReaderPtr(std::move(reader));
}

}  // namespace zorcrate::cab
