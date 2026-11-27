#include "zorcrate/format/packed/packed_reader.h"

#include <algorithm>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "zorcrate/codec/bzip2.h"
#include "zorcrate/codec/charset.h"
#include "zorcrate/codec/inflate.h"
#include "zorcrate/format/tar/tar_reader.h"

namespace zorcrate::packed {
namespace {

// Признака tar в первых байтах нет, но метка ustar лежит на смещении 257,
// поэтому для опознания нужен полный блок.
constexpr size_t kTarProbeSize = 512;

// Флаги в заголовке gzip.
constexpr uint8_t kFlagHeaderCrc = 0x02;
constexpr uint8_t kFlagExtra = 0x04;
constexpr uint8_t kFlagName = 0x08;
constexpr uint8_t kFlagComment = 0x10;

std::string ToLowerAscii(const std::string& text) {
  std::string out = text;
  for (char& symbol : out) {
    if (symbol >= 'A' && symbol <= 'Z') symbol = static_cast<char>(symbol + 32);
  }
  return out;
}

bool EndsWith(const std::string& text, const std::string& suffix) {
  return text.size() >= suffix.size() &&
         text.compare(text.size() - suffix.size(), suffix.size(), suffix) == 0;
}

// Имя файла из заголовка gzip.
//
// Формат предписывает ISO 8859-1, но современные программы пишут туда
// UTF-8, и имя с буквами вне латиницы иначе рассыпалось бы. Поэтому
// сначала проверяется UTF-8, и лишь затем применяется предписанное.
std::string DecodeStoredName(const std::string& bytes) {
  if (IsValidUtf8(bytes)) return bytes;
  return DecodeToUtf8(bytes, Charset::kLatin1);
}

// Имя без каталога: в заголовке gzip его быть не должно, но попадается.
std::string StripDirectory(const std::string& name) {
  const size_t slash = name.find_last_of("/\\");
  return slash == std::string::npos ? name : name.substr(slash + 1);
}

struct GzipHeader {
  std::string name;
  std::optional<Timestamp> modified;
};

Result<GzipHeader> ReadGzipHeader(SeekableReader* source) {
  ZORCRATE_RETURN_IF_ERROR(source->Seek(0));

  uint8_t fixed[10] = {};
  ZORCRATE_RETURN_IF_ERROR(source->ReadExact(fixed, sizeof(fixed)));
  if (fixed[0] != 0x1F || fixed[1] != 0x8B) {
    return Fail(Error::kNotArchive, "это не gzip: нет признака 1f 8b");
  }
  if (fixed[2] != 8) {
    return Fail(Error::kUnsupportedMethod,
                "в gzip метод сжатия " + std::to_string(fixed[2]) +
                    ", а бывает только 8 (deflate)");
  }

  GzipHeader header;
  const uint8_t flags = fixed[3];

  const uint32_t stamp = static_cast<uint32_t>(fixed[4]) |
                         (static_cast<uint32_t>(fixed[5]) << 8) |
                         (static_cast<uint32_t>(fixed[6]) << 16) |
                         (static_cast<uint32_t>(fixed[7]) << 24);
  // Ноль означает «время не записано», а не 1970 год.
  if (stamp != 0) {
    Timestamp moment;
    moment.unix_seconds = static_cast<int64_t>(stamp);
    moment.precision = Timestamp::Precision::kSecond;
    header.modified = moment;
  }

  if ((flags & kFlagExtra) != 0) {
    uint8_t length[2] = {};
    ZORCRATE_RETURN_IF_ERROR(source->ReadExact(length, sizeof(length)));
    const uint64_t extra =
        static_cast<uint64_t>(length[0]) | (static_cast<uint64_t>(length[1]) << 8);
    ZORCRATE_RETURN_IF_ERROR(source->Skip(extra));
  }

  // Имя и примечание — строки, завершённые нулём. Предел нужен потому, что
  // в повреждённом файле нуля может не оказаться вовсе.
  const auto read_string = [source](std::string* out) -> Status {
    constexpr size_t kMaxLength = 4096;
    for (size_t i = 0; i < kMaxLength; ++i) {
      uint8_t symbol = 0;
      ZORCRATE_RETURN_IF_ERROR(source->ReadExact(&symbol, 1));
      if (symbol == 0) return Status::Ok();
      if (out != nullptr) out->push_back(static_cast<char>(symbol));
    }
    return Fail(Error::kBadFormat,
                "строка в заголовке gzip не кончается нулём");
  };

  if ((flags & kFlagName) != 0) {
    std::string raw;
    ZORCRATE_RETURN_IF_ERROR(read_string(&raw));
    header.name = StripDirectory(DecodeStoredName(raw));
  }
  if ((flags & kFlagComment) != 0) {
    ZORCRATE_RETURN_IF_ERROR(read_string(nullptr));
  }
  if ((flags & kFlagHeaderCrc) != 0) {
    ZORCRATE_RETURN_IF_ERROR(source->Skip(2));
  }
  return header;
}

// Размер распакованных данных, записанный в конце gzip.
//
// Значение по модулю 2^32 и только последнего члена потока, поэтому это
// подсказка, а не истина; см. заголовок.
uint64_t GzipSizeHint(SeekableReader* source) {
  const uint64_t size = source->Size();
  if (size < 8) return 0;
  uint8_t tail[4] = {};
  if (!source->ReadExactAt(size - 4, tail, sizeof(tail)).ok()) return 0;
  return static_cast<uint64_t>(tail[0]) |
         (static_cast<uint64_t>(tail[1]) << 8) |
         (static_cast<uint64_t>(tail[2]) << 16) |
         (static_cast<uint64_t>(tail[3]) << 24);
}

// --------------------------------------------------------------------------
// Приёмники распаковки
// --------------------------------------------------------------------------

// Считает байты, следит за пределами и сообщает о ходе работы.
class ProgressWriter : public Writer {
 public:
  ProgressWriter(Writer* out, LimitTracker* tracker, ExtractSink* sink,
                 uint64_t total)
      : out_(out), tracker_(tracker), sink_(sink), total_(total) {}

  Status Write(const void* data, size_t size) override {
    if (out_ != nullptr) ZORCRATE_RETURN_IF_ERROR(out_->Write(data, size));
    written_ += size;
    ZORCRATE_RETURN_IF_ERROR(tracker_->AddUnpacked(size));
    if (sink_ != nullptr) {
      // Размер известен лишь приблизительно, и полоса хода не должна
      // уходить за свой конец.
      const uint64_t total = std::max(total_, written_);
      if (!sink_->ReportProgress(written_, total)) {
        return Fail(Error::kCancelled, "операция прервана");
      }
    }
    return Status::Ok();
  }

  uint64_t written() const { return written_; }

 private:
  Writer* out_;
  LimitTracker* tracker_;
  ExtractSink* sink_;
  uint64_t total_;
  uint64_t written_ = 0;
};

// Собирает данные в памяти, пока их не больше предела.
class CappedBuffer : public Writer {
 public:
  explicit CappedBuffer(uint64_t cap) : cap_(cap) {}

  Status Write(const void* data, size_t size) override {
    if (data_.size() + size > cap_) {
      return Fail(Error::kLimitExceeded, "распакованные данные не помещаются "
                                         "в отведённую память");
    }
    const auto* bytes = static_cast<const uint8_t*>(data);
    data_.insert(data_.end(), bytes, bytes + size);
    return Status::Ok();
  }

  std::vector<uint8_t>& data() { return data_; }

 private:
  uint64_t cap_;
  std::vector<uint8_t> data_;
};

// Берёт только начало потока и прекращает распаковку.
//
// Прекращение выражено ошибкой kCancelled: другого способа остановить
// распаковщик на середине нет, а разворачивать весь архив, чтобы
// посмотреть на первые 512 байт, недопустимо — он бывает гигабайтным.
class PrefixBuffer : public Writer {
 public:
  explicit PrefixBuffer(size_t wanted) : wanted_(wanted) {}

  Status Write(const void* data, size_t size) override {
    const auto* bytes = static_cast<const uint8_t*>(data);
    const size_t take = std::min(size, wanted_ - data_.size());
    data_.insert(data_.end(), bytes, bytes + take);
    if (data_.size() >= wanted_) {
      return Fail(Error::kCancelled, "начала потока достаточно");
    }
    return Status::Ok();
  }

  const std::vector<uint8_t>& data() const { return data_; }

 private:
  size_t wanted_;
  std::vector<uint8_t> data_;
};

// --------------------------------------------------------------------------
// Читатель сжатого файла
// --------------------------------------------------------------------------

class PackedReader : public ArchiveReader {
 public:
  PackedReader(SeekableReader* source, Method method,
               const PackedOpenOptions& options)
      : source_(source),
        method_(method),
        options_(options),
        tracker_(options.common.limits) {}

  Status Prepare();

  // Распаковывает поток целиком. out может быть nullptr — тогда данные
  // только пересчитываются.
  Status Decompress(Writer* out, ExtractSink* sink, uint64_t total);

  // Начало распакованных данных, не разворачивая весь поток.
  Result<std::vector<uint8_t>> Prefix(size_t wanted);

  const ArchiveInfo& info() const override { return info_; }
  size_t EntryCount() const override { return 1; }
  const Entry& EntryAt(size_t) const override { return entry_; }
  Status Extract(const std::vector<size_t>& indices,
                 ExtractSink* sink) override;

  const PackedOpenOptions& options() const { return options_; }
  LimitTracker* tracker() { return &tracker_; }
  void AddWarning(const std::string& text) { info_.warnings.push_back(text); }

 private:
  Status DecompressGzip(Writer* out);
  Status DecompressBzip2(Writer* out);

  SeekableReader* source_;
  Method method_;
  PackedOpenOptions options_;
  LimitTracker tracker_;
  ArchiveInfo info_;
  Entry entry_;
  bool trailing_warned_ = false;
};

Status PackedReader::Prepare() {
  info_.format_name = method_ == Method::kGzip ? "gz" : "bz2";
  entry_.kind = EntryKind::kFile;
  entry_.method = method_ == Method::kGzip ? "Deflate" : "BZip2";
  entry_.packed_size = source_->Size();

  std::string name;
  if (method_ == Method::kBzip2) {
    uint8_t magic[4] = {};
    ZORCRATE_RETURN_IF_ERROR(source_->ReadExactAt(0, magic, sizeof(magic)));
    if (!LooksLikeBzip2(magic, sizeof(magic))) {
      return Fail(Error::kNotArchive, "это не bzip2: нет признака BZh");
    }
  }
  if (method_ == Method::kGzip) {
    auto header = ReadGzipHeader(source_);
    if (!header.ok()) return header.status();
    name = header.value().name;
    entry_.modified = header.value().modified;
    entry_.size = GzipSizeHint(source_);
  }

  if (name.empty()) {
    name = EntryNameFromArchiveName(options_.archive_name, method_);
  }
  entry_.path = name;
  return Status::Ok();
}

Status PackedReader::DecompressGzip(Writer* out) {
  // Членов в потоке бывает несколько: так пишет pigz, так же получается
  // от склейки файлов. Каждый член — отдельный заголовок, отдельный
  // поток deflate и своя контрольная сумма, которую проверяет Inflate.
  uint64_t position = 0;
  const uint64_t size = source_->Size();

  for (;;) {
    ZORCRATE_RETURN_IF_ERROR(source_->Seek(position));

    InflateOptions inflate;
    inflate.wrapper = DeflateWrapper::kGzip;
    inflate.verify_checksum = true;
    auto stats = Inflate(source_, out, inflate);
    if (!stats.ok()) return stats.status();

    position += stats.value().bytes_in;
    if (position + 2 > size) break;

    uint8_t magic[2] = {};
    if (!source_->ReadExactAt(position, magic, sizeof(magic)).ok()) break;
    if (magic[0] != 0x1F || magic[1] != 0x8B) {
      // За потоком идёт что-то постороннее. Данные целы, но об этом стоит
      // сказать: обычно так выглядит слипшийся при пересылке файл.
      //
      // Поток распаковывается не один раз (заглянуть в начало, раскрыть
      // tar, выдать данные), а сказать об этом нужно единожды.
      if (!trailing_warned_) {
        trailing_warned_ = true;
        info_.warnings.push_back("после сжатых данных осталось " +
                                 std::to_string(size - position) +
                                 " посторонних байт");
      }
      break;
    }
  }
  return Status::Ok();
}

Status PackedReader::DecompressBzip2(Writer* out) {
  ZORCRATE_RETURN_IF_ERROR(source_->Seek(0));
  auto decoder = Bzip2Decoder::Create(source_);
  if (!decoder.ok()) return decoder.status();

  std::vector<uint8_t> buffer(256 * 1024);
  for (;;) {
    auto got = decoder.value()->Read(buffer.data(), buffer.size());
    if (!got.ok()) return got.status();
    if (got.value() == 0) break;
    if (out != nullptr) {
      ZORCRATE_RETURN_IF_ERROR(out->Write(buffer.data(), got.value()));
    }
  }
  return Status::Ok();
}

Status PackedReader::Decompress(Writer* out, ExtractSink* sink,
                                uint64_t total) {
  ProgressWriter counter(out, &tracker_, sink, total);
  const Status result = method_ == Method::kGzip ? DecompressGzip(&counter)
                                                 : DecompressBzip2(&counter);
  if (!result.ok()) return result;

  // Размер был известен лишь по подсказке из конца файла, а теперь известен
  // точно. Пусть повторный показ содержимого будет честным.
  entry_.size = counter.written();
  return Status::Ok();
}

Result<std::vector<uint8_t>> PackedReader::Prefix(size_t wanted) {
  PrefixBuffer prefix(wanted);
  const Status result = method_ == Method::kGzip ? DecompressGzip(&prefix)
                                                 : DecompressBzip2(&prefix);
  // Прекращение по своей же просьбе — не ошибка. И конец коротких данных
  // раньше предела тоже: файл просто меньше, чем мы хотели прочесть.
  if (!result.ok() && result.code() != Error::kCancelled) {
    return result;
  }
  return prefix.data();
}

Status PackedReader::Extract(const std::vector<size_t>& indices,
                             ExtractSink* sink) {
  if (sink == nullptr) return Fail(Error::kInvalidArgument, "приёмник не задан");
  for (const size_t index : indices) {
    if (index != 0) {
      return Fail(Error::kInvalidArgument,
                  "элемент " + std::to_string(index) + " вне архива");
    }
  }

  Result<Writer*> writer = sink->BeginEntry(0, entry_);
  if (!writer.ok()) return writer.status();

  Status result = Status::Ok();
  if (writer.value() != nullptr) {
    result = Decompress(writer.value(), sink, entry_.size);
  }
  ZORCRATE_RETURN_IF_ERROR(sink->EndEntry(0, entry_, result));
  if (!result.ok() && !options_.common.tolerate_errors) return result;
  return Status::Ok();
}

// --------------------------------------------------------------------------
// tar внутри
// --------------------------------------------------------------------------

// Читатель tar над распакованными в память данными.
//
// Порядок полей важен: поток ссылается на данные, а читатель — на поток,
// и разрушаться они обязаны в обратном порядке.
class UnwrappedReader : public ArchiveReader {
 public:
  UnwrappedReader(std::vector<uint8_t> data, std::string format_name,
                  std::vector<std::string> warnings)
      : data_(std::move(data)),
        format_name_(std::move(format_name)),
        warnings_(std::move(warnings)) {}

  Status Prepare(const OpenOptions& options) {
    stream_ = std::make_unique<MemoryReader>(data_.data(), data_.size());
    auto inner = tar::Open(stream_.get(), options);
    if (!inner.ok()) return inner.status();
    inner_ = std::move(inner.value());

    info_ = inner_->info();
    info_.format_name = format_name_;
    info_.warnings.insert(info_.warnings.begin(), warnings_.begin(),
                          warnings_.end());
    return Status::Ok();
  }

  const ArchiveInfo& info() const override { return info_; }
  size_t EntryCount() const override { return inner_->EntryCount(); }
  const Entry& EntryAt(size_t index) const override {
    return inner_->EntryAt(index);
  }
  Status Extract(const std::vector<size_t>& indices,
                 ExtractSink* sink) override {
    return inner_->Extract(indices, sink);
  }
  Result<std::string> ReadLinkTarget(size_t index) override {
    return inner_->ReadLinkTarget(index);
  }

 private:
  std::vector<uint8_t> data_;
  std::string format_name_;
  std::vector<std::string> warnings_;
  std::unique_ptr<MemoryReader> stream_;
  ArchiveReaderPtr inner_;
  ArchiveInfo info_;
};

// Пытается показать tar вместо одного элемента.
//
// Возвращает пустой указатель, если внутри не tar или если он не влезает
// в отведённую память: это не ошибка, а обычный исход — тогда архив
// показывается одним элементом, как и устроен на самом деле.
Result<ArchiveReaderPtr> TryUnwrapTar(PackedReader* packed, Method method,
                                      std::vector<std::string>* warnings) {
  auto prefix = packed->Prefix(kTarProbeSize);
  if (!prefix.ok()) return prefix.status();
  if (prefix.value().size() < kTarProbeSize ||
      !tar::LooksLikeTar(prefix.value().data(), prefix.value().size())) {
    return ArchiveReaderPtr();
  }

  const PackedOpenOptions& options = packed->options();
  ZORCRATE_RETURN_IF_ERROR(
      packed->tracker()->CheckNesting(options.common.nesting_depth + 1));

  const uint64_t cap = std::min(options.max_unwrap_bytes,
                                options.common.limits.max_entry_unpacked);
  CappedBuffer buffer(cap);
  const Status filled = packed->Decompress(&buffer, nullptr, 0);
  if (!filled.ok()) {
    if (filled.code() == Error::kLimitExceeded) {
      warnings->push_back(
          "внутри tar, но он больше " + std::to_string(cap >> 20) +
          " МБ и показан одним элементом: распакуйте его, чтобы открыть");
      return ArchiveReaderPtr();
    }
    return filled;
  }

  OpenOptions inner = options.common;
  inner.nesting_depth = options.common.nesting_depth + 1;

  auto reader = std::make_unique<UnwrappedReader>(
      std::move(buffer.data()),
      method == Method::kGzip ? "tar.gz" : "tar.bz2", *warnings);
  ZORCRATE_RETURN_IF_ERROR(reader->Prepare(inner));
  return ArchiveReaderPtr(std::move(reader));
}

}  // namespace

bool LooksLikeGzip(const uint8_t* data, size_t size) {
  // Третий байт — метод сжатия, и он всегда 8: других gzip не знает.
  return data != nullptr && size >= 3 && data[0] == 0x1F && data[1] == 0x8B &&
         data[2] == 8;
}

bool LooksLikeBzip2(const uint8_t* data, size_t size) {
  // "BZh" и цифра размера блока от 1 до 9.
  return data != nullptr && size >= 4 && data[0] == 'B' && data[1] == 'Z' &&
         data[2] == 'h' && data[3] >= '1' && data[3] <= '9';
}

bool LooksLikePacked(const uint8_t* data, size_t size, Method* method) {
  if (LooksLikeGzip(data, size)) {
    if (method != nullptr) *method = Method::kGzip;
    return true;
  }
  if (LooksLikeBzip2(data, size)) {
    if (method != nullptr) *method = Method::kBzip2;
    return true;
  }
  return false;
}

std::string EntryNameFromArchiveName(const std::string& archive_name,
                                     Method method) {
  const std::string name = StripDirectory(archive_name);
  const std::string lower = ToLowerAscii(name);

  // Сокращённые имена: .tgz — это .tar.gz, .tbz2 — .tar.bz2.
  struct Rule {
    const char* suffix;
    const char* replacement;
  };
  static const Rule kGzipRules[] = {
      {".tgz", ".tar"}, {".taz", ".tar"}, {".gz", ""}, {".gzip", ""},
      {".z", ""},
  };
  static const Rule kBzip2Rules[] = {
      {".tbz2", ".tar"}, {".tbz", ".tar"}, {".tb2", ".tar"},
      {".bz2", ""},      {".bz", ""},
  };

  const Rule* rules = method == Method::kGzip ? kGzipRules : kBzip2Rules;
  const size_t count = method == Method::kGzip
                           ? sizeof(kGzipRules) / sizeof(kGzipRules[0])
                           : sizeof(kBzip2Rules) / sizeof(kBzip2Rules[0]);

  for (size_t i = 0; i < count; ++i) {
    const std::string suffix = rules[i].suffix;
    if (!EndsWith(lower, suffix)) continue;
    std::string stripped = name.substr(0, name.size() - suffix.size());
    stripped += rules[i].replacement;
    if (!stripped.empty()) return stripped;
    break;
  }

  if (name.empty()) return "данные";

  // Знакомого расширения нет: файл переименовали или его и не было.
  // Отдать элементу то же имя, что у архива, нельзя — распаковка рядом с
  // архивом попыталась бы записать поверх него самого.
  return name + ".out";
}

Result<ArchiveReaderPtr> Open(SeekableReader* source, Method method,
                              const PackedOpenOptions& options) {
  if (source == nullptr) {
    return Fail(Error::kInvalidArgument, "источник данных не задан");
  }

  auto packed = std::make_unique<PackedReader>(source, method, options);
  ZORCRATE_RETURN_IF_ERROR(packed->Prepare());

  if (options.unwrap_tar) {
    std::vector<std::string> warnings;
    auto unwrapped = TryUnwrapTar(packed.get(), method, &warnings);
    if (!unwrapped.ok()) return unwrapped.status();
    if (unwrapped.value() != nullptr) {
      return ArchiveReaderPtr(std::move(unwrapped.value()));
    }
    // Не tar или слишком велик: показываем одним элементом, но причину
    // называем.
    for (const std::string& warning : warnings) {
      packed->AddWarning(warning);
    }
  }
  return ArchiveReaderPtr(std::move(packed));
}

}  // namespace zorcrate::packed
