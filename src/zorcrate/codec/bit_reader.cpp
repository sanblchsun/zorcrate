#include "bit_reader.h"

#include <algorithm>
#include <cstring>

namespace zorcrate {

Status BitReader::Refill(unsigned needed) {
  while (bit_count_ < needed) {
    if (chunk_position_ >= chunk_size_) {
      if (source_done_) {
        return Fail(Error::kUnexpectedEnd,
                    "сжатые данные закончились раньше времени");
      }
      Result<size_t> got = source_->Read(chunk_, kChunkSize);
      if (!got.ok()) return got.status();
      if (got.value() == 0) {
        source_done_ = true;
        return Fail(Error::kUnexpectedEnd,
                    "сжатые данные закончились раньше времени");
      }
      chunk_size_ = got.value();
      chunk_position_ = 0;
    }

    bit_buffer_ |= static_cast<uint64_t>(chunk_[chunk_position_++])
                   << bit_count_;
    bit_count_ += 8;
    ++bytes_read_;
  }
  return Status::Ok();
}

Status BitReader::FillSoft(unsigned needed) {
  while (bit_count_ < needed) {
    if (chunk_position_ >= chunk_size_) {
      if (source_done_) return Status::Ok();  // данные кончились — это не ошибка
      Result<size_t> got = source_->Read(chunk_, kChunkSize);
      if (!got.ok()) return got.status();
      if (got.value() == 0) {
        source_done_ = true;
        return Status::Ok();
      }
      chunk_size_ = got.value();
      chunk_position_ = 0;
    }

    bit_buffer_ |= static_cast<uint64_t>(chunk_[chunk_position_++])
                   << bit_count_;
    bit_count_ += 8;
    ++bytes_read_;
  }
  return Status::Ok();
}

Status BitReader::Ensure(unsigned count) {
  // Предел 56 выбран так, чтобы очередной байт всегда влезал в накопитель:
  // при 56 набранных битах он занимает разряды 56..63.
  if (count > 56) {
    return Fail(Error::kInternal, "запрошено больше 56 битов за раз");
  }
  return FillSoft(count);
}

Result<uint32_t> BitReader::PeekBits(unsigned count) {
  if (count == 0) return uint32_t{0};
  if (count > 32) {
    return Fail(Error::kInternal, "запрошено больше 32 битов за раз");
  }

  ZORCRATE_RETURN_IF_ERROR(FillSoft(count));

  // Недостающие у конца данных биты остаются нулями: буфер обнулён выше
  // накопленных битов.
  return static_cast<uint32_t>(bit_buffer_ & ((uint64_t{1} << count) - 1));
}

Status BitReader::ConsumeBits(unsigned count) {
  if (count == 0) return Status::Ok();
  if (bit_count_ < count) {
    return Fail(Error::kUnexpectedEnd,
                "сжатые данные закончились внутри кода Хаффмана");
  }
  bit_buffer_ >>= count;
  bit_count_ -= count;
  return Status::Ok();
}

Result<uint32_t> BitReader::ReadBits(unsigned count) {
  if (count == 0) return uint32_t{0};
  if (count > 32) {
    return Fail(Error::kInternal, "запрошено больше 32 битов за раз");
  }

  ZORCRATE_RETURN_IF_ERROR(Refill(count));

  const uint32_t value =
      static_cast<uint32_t>(bit_buffer_ & ((uint64_t{1} << count) - 1));
  bit_buffer_ >>= count;
  bit_count_ -= count;
  return value;
}

Result<unsigned> BitReader::ReadBit() {
  ZORCRATE_RETURN_IF_ERROR(Refill(1));

  const unsigned value = static_cast<unsigned>(bit_buffer_ & 1);
  bit_buffer_ >>= 1;
  bit_count_ -= 1;
  return value;
}

Status BitReader::ReadAlignedBytes(uint8_t* destination, size_t size) {
  // Сначала отдаём целые байты, уже лежащие в накопителе.
  while (size > 0 && bit_count_ >= 8) {
    *destination++ = static_cast<uint8_t>(bit_buffer_ & 0xFF);
    bit_buffer_ >>= 8;
    bit_count_ -= 8;
    --size;
  }

  while (size > 0) {
    if (chunk_position_ < chunk_size_) {
      // Затем то, что осталось во внутреннем буфере.
      const size_t available = chunk_size_ - chunk_position_;
      const size_t take = std::min(size, available);
      std::memcpy(destination, chunk_ + chunk_position_, take);
      chunk_position_ += take;
      destination += take;
      bytes_read_ += take;
      size -= take;
      continue;
    }

    if (source_done_) {
      return Fail(Error::kUnexpectedEnd,
                  "данные блока без сжатия закончились раньше времени");
    }

    if (size >= kChunkSize) {
      // Крупный запрос читаем прямо в приёмник, без промежуточного буфера.
      Result<size_t> got = source_->Read(destination, size);
      if (!got.ok()) return got.status();
      if (got.value() == 0) {
        source_done_ = true;
        continue;  // следующая итерация сообщит об обрыве
      }
      destination += got.value();
      bytes_read_ += got.value();
      size -= got.value();
      continue;
    }

    Result<size_t> got = source_->Read(chunk_, kChunkSize);
    if (!got.ok()) return got.status();
    if (got.value() == 0) {
      source_done_ = true;
      continue;
    }
    chunk_size_ = got.value();
    chunk_position_ = 0;
  }
  return Status::Ok();
}

void BitReader::AlignToByte() {
  const unsigned extra = bit_count_ % 8;
  bit_buffer_ >>= extra;
  bit_count_ -= extra;
}

}  // namespace zorcrate
