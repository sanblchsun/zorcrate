#include "bit_writer.h"

#include <cstring>

namespace zorcrate {

Status BitWriter::FlushIfNeeded() {
  if (buffer_.size() < kFlushThreshold) return Status::Ok();
  ZORCRATE_RETURN_IF_ERROR(output_->Write(buffer_.data(), buffer_.size()));
  flushed_bytes_ += buffer_.size();
  buffer_.clear();
  return Status::Ok();
}

Status BitWriter::WriteBits(uint32_t value, unsigned count) {
  if (count == 0) return Status::Ok();
  if (count > 32) {
    return Fail(Error::kInternal, "запрошена запись больше 32 битов");
  }

  // Лишние старшие биты отбрасываем: иначе они попали бы в соседнее поле.
  const uint64_t masked =
      count == 32 ? value : (value & ((uint32_t{1} << count) - 1));

  bit_buffer_ |= masked << bit_count_;
  bit_count_ += count;

  while (bit_count_ >= 8) {
    buffer_.push_back(static_cast<uint8_t>(bit_buffer_ & 0xFF));
    bit_buffer_ >>= 8;
    bit_count_ -= 8;
  }
  return FlushIfNeeded();
}

Status BitWriter::WriteCode(uint16_t code, unsigned length) {
  // Код Хаффмана читается от старшего бита, а в поток биты уходят от
  // младшего, поэтому порядок обращается.
  return WriteBits(ReverseCodeBits(code, length), length);
}

Status BitWriter::AlignToByte() {
  if (bit_count_ == 0) return Status::Ok();
  // Дополняем нулями до целого байта.
  return WriteBits(0, 8 - bit_count_);
}

Status BitWriter::WriteBytes(const void* data, size_t size) {
  if (bit_count_ != 0) {
    return Fail(Error::kInternal,
                "запись байтов без выравнивания по границе байта");
  }
  const auto* bytes = static_cast<const uint8_t*>(data);
  buffer_.insert(buffer_.end(), bytes, bytes + size);
  return FlushIfNeeded();
}

Status BitWriter::Finish() {
  ZORCRATE_RETURN_IF_ERROR(AlignToByte());
  if (!buffer_.empty()) {
    ZORCRATE_RETURN_IF_ERROR(output_->Write(buffer_.data(), buffer_.size()));
    flushed_bytes_ += buffer_.size();
    buffer_.clear();
  }
  return Status::Ok();
}

}  // namespace zorcrate
