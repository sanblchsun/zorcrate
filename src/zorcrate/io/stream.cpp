#include "stream.h"

#include <algorithm>
#include <cstring>

namespace zorcrate {
namespace {

// Размер буфера для пропуска данных в потоке без перемещения.
constexpr size_t kSkipChunk = 64 * 1024;

}  // namespace

// --------------------------------------------------------------------------
// Reader
// --------------------------------------------------------------------------

Status Reader::ReadExact(void* buffer, size_t size) {
  auto* out = static_cast<uint8_t*>(buffer);
  size_t done = 0;

  while (done < size) {
    Result<size_t> got = Read(out + done, size - done);
    if (!got.ok()) return got.status();
    if (got.value() == 0) {
      return Fail(Error::kUnexpectedEnd,
                  "ожидалось " + std::to_string(size) + " байт, получено " +
                      std::to_string(done));
    }
    done += got.value();
  }
  return Status::Ok();
}

Status Reader::Skip(uint64_t size) {
  std::vector<uint8_t> scratch(static_cast<size_t>(
      std::min<uint64_t>(size, kSkipChunk)));

  uint64_t left = size;
  while (left > 0) {
    const size_t chunk =
        static_cast<size_t>(std::min<uint64_t>(left, scratch.size()));
    Result<size_t> got = Read(scratch.data(), chunk);
    if (!got.ok()) return got.status();
    if (got.value() == 0) {
      return Fail(Error::kUnexpectedEnd,
                  "не удалось пропустить " + std::to_string(size) + " байт");
    }
    left -= got.value();
  }
  return Status::Ok();
}

// --------------------------------------------------------------------------
// SeekableReader
// --------------------------------------------------------------------------

Status SeekableReader::ReadExactAt(uint64_t position, void* buffer,
                                   size_t size) {
  ZORCRATE_RETURN_IF_ERROR(Seek(position));
  return ReadExact(buffer, size);
}

Status SeekableReader::Skip(uint64_t size) {
  // Перемещение дешевле чтения, но за конец потока уходить нельзя: иначе
  // повреждённый архив с огромным полем длины увёл бы разбор в пустоту.
  const uint64_t target = Position() + size;
  if (target > Size()) {
    return Fail(Error::kUnexpectedEnd,
                "попытка пропустить за конец данных: смещение " +
                    std::to_string(target) + ", размер " +
                    std::to_string(Size()));
  }
  return Seek(target);
}

// --------------------------------------------------------------------------
// MemoryReader
// --------------------------------------------------------------------------

Result<size_t> MemoryReader::Read(void* buffer, size_t size) {
  if (position_ >= size_) return size_t{0};

  const size_t available = static_cast<size_t>(size_ - position_);
  const size_t chunk = std::min(size, available);
  std::memcpy(buffer, data_ + position_, chunk);
  position_ += chunk;
  return chunk;
}

Status MemoryReader::Seek(uint64_t position) {
  // Перемещение ровно на конец допустимо: так проверяют, что данные кончились.
  if (position > size_) {
    return Fail(Error::kIoSeek,
                "смещение " + std::to_string(position) + " вне данных размером " +
                    std::to_string(size_));
  }
  position_ = position;
  return Status::Ok();
}

// --------------------------------------------------------------------------
// MemoryWriter
// --------------------------------------------------------------------------

Status MemoryWriter::Write(const void* buffer, size_t size) {
  if (size == 0) return Status::Ok();
  const auto* in = static_cast<const uint8_t*>(buffer);

  // Запись после возврата назад перекрывает уже записанное, а не вставляет.
  if (position_ + size > data_.size()) {
    data_.resize(static_cast<size_t>(position_ + size));
  }
  std::memcpy(data_.data() + position_, in, size);
  position_ += size;
  return Status::Ok();
}

Status MemoryWriter::Seek(uint64_t position) {
  // Перемещение за конец допустимо: промежуток заполнится при записи.
  if (position > data_.size()) data_.resize(static_cast<size_t>(position), 0);
  position_ = position;
  return Status::Ok();
}

// --------------------------------------------------------------------------
// NullWriter
// --------------------------------------------------------------------------

Status NullWriter::Write(const void* buffer, size_t size) {
  (void)buffer;
  written_ += size;
  return Status::Ok();
}

// --------------------------------------------------------------------------
// LimitedReader
// --------------------------------------------------------------------------

Result<size_t> LimitedReader::Read(void* buffer, size_t size) {
  if (remaining_ == 0) return size_t{0};

  const size_t chunk =
      static_cast<size_t>(std::min<uint64_t>(size, remaining_));
  Result<size_t> got = source_->Read(buffer, chunk);
  if (!got.ok()) return got;
  remaining_ -= got.value();
  return got;
}

}  // namespace zorcrate
