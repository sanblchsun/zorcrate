#include "zorcrate/format/tar/tar_writer.h"

#include <algorithm>
#include <cstring>
#include <vector>

namespace zorcrate::tar {
namespace {

constexpr size_t kBlock = 512;
constexpr size_t kRecordBlocks = 20;   // запись GNU tar по умолчанию

// Смещения и длины полей заголовка ustar. Числа восьмеричные, строки
// дополнены нулями.
constexpr size_t kOffName = 0,      kLenName = 100;
constexpr size_t kOffMode = 100,    kLenMode = 8;
constexpr size_t kOffUid = 108,     kLenUid = 8;
constexpr size_t kOffGid = 116,     kLenGid = 8;
constexpr size_t kOffSize = 124,    kLenSize = 12;
constexpr size_t kOffMtime = 136,   kLenMtime = 12;
constexpr size_t kOffChecksum = 148, kLenChecksum = 8;
constexpr size_t kOffTypeFlag = 156;
constexpr size_t kOffLinkName = 157, kLenLinkName = 100;
constexpr size_t kOffMagic = 257,   kLenMagic = 6;
constexpr size_t kOffVersion = 263, kLenVersion = 2;
constexpr size_t kOffPrefix = 345,  kLenPrefix = 155;

// Наибольшее, что влезает в восьмеричное поле: длина поля минус место
// под завершающий ноль.
uint64_t OctalLimit(size_t field_length) {
  uint64_t limit = 1;
  for (size_t i = 0; i + 1 < field_length; ++i) limit *= 8;
  return limit - 1;
}

void PutString(char* header, size_t offset, size_t length,
               const std::string& text) {
  const size_t count = std::min(text.size(), length);
  std::memcpy(header + offset, text.data(), count);
}

void PutOctal(char* header, size_t offset, size_t length, uint64_t value) {
  // Поле заполняется справа налево, свободное слева — нулями, последний
  // байт остаётся нулевым.
  for (size_t i = length - 1; i-- > 0;) {
    header[offset + i] = static_cast<char>('0' + (value & 7));
    value >>= 3;
  }
}

// Контрольная сумма считается так, будто её собственное поле заполнено
// пробелами, — иначе она зависела бы от самой себя.
void PutChecksum(char* header) {
  std::memset(header + kOffChecksum, ' ', kLenChecksum);
  unsigned sum = 0;
  for (size_t i = 0; i < kBlock; ++i) {
    sum += static_cast<unsigned char>(header[i]);
  }
  // Шесть восьмеричных цифр, ноль, пробел — так записывают все.
  PutOctal(header, kOffChecksum, 7, sum);
  header[kOffChecksum + 6] = '\0';
  header[kOffChecksum + 7] = ' ';
}

// Приводит путь к виду, допустимому в архиве.
std::string NormalizePath(const std::string& path, bool is_directory) {
  std::string result = path;
  std::replace(result.begin(), result.end(), '\\', '/');

  size_t start = 0;
  while (start < result.size() && result[start] == '/') ++start;
  result.erase(0, start);

  std::string compact;
  compact.reserve(result.size());
  bool previous_was_slash = false;
  for (const char symbol : result) {
    if (symbol == '/' && previous_was_slash) continue;
    compact.push_back(symbol);
    previous_was_slash = symbol == '/';
  }

  while (!compact.empty() && compact.back() == '/') compact.pop_back();
  // Каталог обозначается завершающим слэшем: по нему его и узнаю́т
  // распаковщики, не смотрящие на тип записи.
  if (is_directory && !compact.empty()) compact.push_back('/');
  return compact;
}

// Делит имя на prefix и name так, как предписывает ustar: по слэшу,
// prefix до 155 байт, name до 100. Возвращает false, если не вышло —
// тогда имя уходит в запись PAX.
bool SplitName(const std::string& path, std::string* prefix,
               std::string* name) {
  if (path.size() <= kLenName) {
    prefix->clear();
    *name = path;
    return true;
  }
  if (path.size() > kLenPrefix + 1 + kLenName) return false;

  // Ищем самый правый слэш, после которого остаток влезает в name.
  for (size_t i = path.size() - 1; i > 0; --i) {
    if (path[i] != '/') continue;
    const size_t tail = path.size() - i - 1;
    if (tail == 0 || tail > kLenName) continue;
    if (i > kLenPrefix) continue;
    *prefix = path.substr(0, i);
    *name = path.substr(i + 1);
    return true;
  }
  return false;
}

// Запись PAX: «длина ключ=значение\n», где длина включает саму себя.
std::string PaxRecord(const std::string& key, const std::string& value) {
  const std::string tail = " " + key + "=" + value + "\n";
  size_t length = tail.size() + 1;
  for (;;) {
    const std::string digits = std::to_string(length);
    if (digits.size() + tail.size() == length) return digits + tail;
    length = digits.size() + tail.size();
  }
}

class TarWriter : public ArchiveWriter {
 public:
  TarWriter(Writer* output, const WriteOptions& options)
      : output_(output), options_(options) {}

  Status AddFile(const EntryRequest& request, Reader* content) override;
  Status AddDirectory(const EntryRequest& request) override;
  Status AddSymlink(const EntryRequest& request,
                    const std::string& target) override;
  Status Finish() override;
  size_t entry_count() const override { return entry_count_; }

 private:
  Status WriteBlock(const char* data);
  Status WritePadding(uint64_t written);
  Status WritePax(const std::string& path, const std::string& payload);
  Status WriteHeader(const EntryRequest& request, const std::string& path,
                     char type_flag, const std::string& link_target,
                     uint64_t size);

  Writer* output_;
  WriteOptions options_;
  size_t entry_count_ = 0;
  uint64_t blocks_written_ = 0;
  bool finished_ = false;
};

Status TarWriter::WriteBlock(const char* data) {
  ZORCRATE_RETURN_IF_ERROR(output_->Write(data, kBlock));
  ++blocks_written_;
  return Status::Ok();
}

Status TarWriter::WritePadding(uint64_t written) {
  const uint64_t tail = written % kBlock;
  if (tail == 0) return Status::Ok();
  char zeros[kBlock] = {};
  ZORCRATE_RETURN_IF_ERROR(output_->Write(zeros, static_cast<size_t>(kBlock - tail)));
  ++blocks_written_;
  return Status::Ok();
}

Status TarWriter::WritePax(const std::string& path,
                           const std::string& payload) {
  char header[kBlock] = {};

  // Имя у записи PAX служебное; таким его пишет GNU tar, и по нему
  // распаковщики её узнаю́т, даже не разбирая тип записи.
  std::string name = "PaxHeaders/" + path;
  if (name.size() > kLenName) name.resize(kLenName);

  PutString(header, kOffName, kLenName, name);
  PutOctal(header, kOffMode, kLenMode, 0644);
  PutOctal(header, kOffUid, kLenUid, 0);
  PutOctal(header, kOffGid, kLenGid, 0);
  PutOctal(header, kOffSize, kLenSize, payload.size());
  PutOctal(header, kOffMtime, kLenMtime, 0);
  header[kOffTypeFlag] = 'x';
  PutString(header, kOffMagic, kLenMagic, "ustar");
  PutString(header, kOffVersion, kLenVersion, "00");
  PutChecksum(header);

  ZORCRATE_RETURN_IF_ERROR(WriteBlock(header));
  ZORCRATE_RETURN_IF_ERROR(output_->Write(payload.data(), payload.size()));
  blocks_written_ += payload.size() / kBlock;
  return WritePadding(payload.size());
}

Status TarWriter::WriteHeader(const EntryRequest& request,
                              const std::string& path, char type_flag,
                              const std::string& link_target, uint64_t size) {
  // Что не влезает в заголовок ustar, уходит в запись PAX перед ним.
  std::string pax;
  std::string prefix;
  std::string name;
  if (!SplitName(path, &prefix, &name)) {
    pax += PaxRecord("path", path);
    // В самом заголовке остаётся усечённое имя: его увидят средства, не
    // знающие PAX, и по нему хотя бы понятно, что это за файл.
    prefix.clear();
    name = path.substr(0, kLenName);
  }

  if (link_target.size() > kLenLinkName) {
    pax += PaxRecord("linkpath", link_target);
  }

  const uint64_t size_limit = OctalLimit(kLenSize);
  if (size > size_limit) pax += PaxRecord("size", std::to_string(size));

  int64_t seconds = 0;
  if (request.modified.has_value()) seconds = request.modified->unix_seconds;
  const bool stamp_fits =
      seconds >= 0 && static_cast<uint64_t>(seconds) <= OctalLimit(kLenMtime);
  if (!stamp_fits) {
    pax += PaxRecord("mtime", std::to_string(seconds));
  }

  if (!pax.empty()) ZORCRATE_RETURN_IF_ERROR(WritePax(path, pax));

  char header[kBlock] = {};
  PutString(header, kOffName, kLenName, name);
  PutString(header, kOffPrefix, kLenPrefix, prefix);

  uint32_t mode = type_flag == '5' ? options_.default_directory_mode
                                   : options_.default_file_mode;
  if (request.unix_mode.has_value()) mode = *request.unix_mode & 07777;
  PutOctal(header, kOffMode, kLenMode, mode);

  // Владелец не записывается: архив собран на Windows, и выдумывать
  // номера чужой системы незачем — распаковщик подставит свои.
  PutOctal(header, kOffUid, kLenUid, 0);
  PutOctal(header, kOffGid, kLenGid, 0);
  PutOctal(header, kOffSize, kLenSize, size > size_limit ? 0 : size);
  PutOctal(header, kOffMtime, kLenMtime,
           stamp_fits ? static_cast<uint64_t>(seconds) : 0);
  header[kOffTypeFlag] = type_flag;
  PutString(header, kOffLinkName, kLenLinkName,
            link_target.substr(0, std::min(link_target.size(), kLenLinkName)));
  PutString(header, kOffMagic, kLenMagic, "ustar");
  PutString(header, kOffVersion, kLenVersion, "00");
  PutChecksum(header);
  return WriteBlock(header);
}

Status TarWriter::AddFile(const EntryRequest& request, Reader* content) {
  if (finished_) {
    return Fail(Error::kInvalidArgument, "архив уже завершён");
  }
  if (content == nullptr) {
    return Fail(Error::kInvalidArgument, "нет содержимого элемента");
  }
  if (!request.size.has_value()) {
    return Fail(Error::kInvalidArgument,
                "для tar нужен размер файла заранее: он стоит в заголовке "
                "перед данными, а вернуться назад поток не даёт");
  }

  const std::string path = NormalizePath(request.path, false);
  if (path.empty()) return Fail(Error::kInvalidArgument, "пустое имя элемента");

  const uint64_t size = *request.size;
  ZORCRATE_RETURN_IF_ERROR(WriteHeader(request, path, '0', std::string(), size));

  std::vector<uint8_t> buffer(64 * 1024);
  uint64_t left = size;
  while (left > 0) {
    const size_t want = static_cast<size_t>(
        std::min<uint64_t>(left, buffer.size()));
    auto got = content->Read(buffer.data(), want);
    if (!got.ok()) return got.status();
    if (got.value() == 0) {
      // Заголовок уже записан и обещает size байт. Молчать нельзя:
      // получился бы архив, который не читается.
      return Fail(Error::kUnexpectedEnd,
                  "файл " + path + " оказался короче заявленного размера");
    }
    ZORCRATE_RETURN_IF_ERROR(output_->Write(buffer.data(), got.value()));
    left -= got.value();
  }
  blocks_written_ += size / kBlock;
  ZORCRATE_RETURN_IF_ERROR(WritePadding(size));

  ++entry_count_;
  return Status::Ok();
}

Status TarWriter::AddDirectory(const EntryRequest& request) {
  if (finished_) return Fail(Error::kInvalidArgument, "архив уже завершён");

  const std::string path = NormalizePath(request.path, true);
  if (path.empty()) return Status::Ok();   // корень обхода записывать нечего

  ZORCRATE_RETURN_IF_ERROR(WriteHeader(request, path, '5', std::string(), 0));
  ++entry_count_;
  return Status::Ok();
}

Status TarWriter::AddSymlink(const EntryRequest& request,
                             const std::string& target) {
  if (finished_) return Fail(Error::kInvalidArgument, "архив уже завершён");

  const std::string path = NormalizePath(request.path, false);
  if (path.empty()) return Fail(Error::kInvalidArgument, "пустое имя ссылки");

  ZORCRATE_RETURN_IF_ERROR(WriteHeader(request, path, '2', target, 0));
  ++entry_count_;
  return Status::Ok();
}

Status TarWriter::Finish() {
  if (finished_) return Status::Ok();
  finished_ = true;

  // Конец архива — два нулевых блока.
  char zeros[kBlock] = {};
  ZORCRATE_RETURN_IF_ERROR(WriteBlock(zeros));
  ZORCRATE_RETURN_IF_ERROR(WriteBlock(zeros));

  if (options_.pad_to_record) {
    while (blocks_written_ % kRecordBlocks != 0) {
      ZORCRATE_RETURN_IF_ERROR(WriteBlock(zeros));
    }
  }
  return output_->Flush();
}

}  // namespace

Result<ArchiveWriterPtr> Create(Writer* output, const WriteOptions& options) {
  if (output == nullptr) {
    return Fail(Error::kInvalidArgument, "поток записи не задан");
  }
  return ArchiveWriterPtr(std::make_unique<TarWriter>(output, options));
}

}  // namespace zorcrate::tar
