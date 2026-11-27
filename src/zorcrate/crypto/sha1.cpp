#include "sha1.h"

#include <algorithm>
#include <cstring>

namespace zorcrate {
namespace {

uint32_t RotateLeft(uint32_t value, unsigned bits) {
  return (value << bits) | (value >> (32 - bits));
}

uint32_t LoadBe32(const uint8_t* p) {
  return (static_cast<uint32_t>(p[0]) << 24) |
         (static_cast<uint32_t>(p[1]) << 16) |
         (static_cast<uint32_t>(p[2]) << 8) | static_cast<uint32_t>(p[3]);
}

void StoreBe32(uint8_t* p, uint32_t value) {
  p[0] = static_cast<uint8_t>(value >> 24);
  p[1] = static_cast<uint8_t>(value >> 16);
  p[2] = static_cast<uint8_t>(value >> 8);
  p[3] = static_cast<uint8_t>(value);
}

}  // namespace

void Sha1::Reset() {
  // Начальные значения заданы стандартом.
  state_ = {0x67452301u, 0xEFCDAB89u, 0x98BADCFEu, 0x10325476u, 0xC3D2E1F0u};
  buffered_ = 0;
  total_bits_ = 0;
}

void Sha1::ProcessBlock(const uint8_t* block) {
  std::array<uint32_t, 80> w{};
  for (size_t i = 0; i < 16; ++i) w[i] = LoadBe32(block + i * 4);
  for (size_t i = 16; i < 80; ++i) {
    w[i] = RotateLeft(w[i - 3] ^ w[i - 8] ^ w[i - 14] ^ w[i - 16], 1);
  }

  uint32_t a = state_[0];
  uint32_t b = state_[1];
  uint32_t c = state_[2];
  uint32_t d = state_[3];
  uint32_t e = state_[4];

  for (size_t i = 0; i < 80; ++i) {
    uint32_t f = 0;
    uint32_t k = 0;
    // Четыре четверти раундов отличаются только функцией и константой.
    if (i < 20) {
      f = (b & c) | (~b & d);
      k = 0x5A827999u;
    } else if (i < 40) {
      f = b ^ c ^ d;
      k = 0x6ED9EBA1u;
    } else if (i < 60) {
      f = (b & c) | (b & d) | (c & d);
      k = 0x8F1BBCDCu;
    } else {
      f = b ^ c ^ d;
      k = 0xCA62C1D6u;
    }

    const uint32_t temp = RotateLeft(a, 5) + f + e + k + w[i];
    e = d;
    d = c;
    c = RotateLeft(b, 30);
    b = a;
    a = temp;
  }

  state_[0] += a;
  state_[1] += b;
  state_[2] += c;
  state_[3] += d;
  state_[4] += e;
}

void Sha1::Update(const void* data, size_t size) {
  const auto* input = static_cast<const uint8_t*>(data);
  total_bits_ += static_cast<uint64_t>(size) * 8;

  // Дополняем неполный блок, оставшийся с прошлого вызова.
  if (buffered_ != 0) {
    const size_t need = std::min(kBlockSize - buffered_, size);
    std::memcpy(buffer_.data() + buffered_, input, need);
    buffered_ += need;
    input += need;
    size -= need;

    if (buffered_ == kBlockSize) {
      ProcessBlock(buffer_.data());
      buffered_ = 0;
    }
  }

  while (size >= kBlockSize) {
    ProcessBlock(input);
    input += kBlockSize;
    size -= kBlockSize;
  }

  if (size != 0) {
    std::memcpy(buffer_.data(), input, size);
    buffered_ = size;
  }
}

Sha1::Digest Sha1::Finish() {
  // Дополнение: единичный бит, нули и длина в битах в последних восьми
  // байтах.
  const uint64_t length = total_bits_;

  uint8_t padding[kBlockSize * 2] = {0x80};
  const size_t padding_size =
      (buffered_ < 56) ? (56 - buffered_) : (120 - buffered_);
  Update(padding, padding_size);

  uint8_t length_bytes[8];
  StoreBe32(length_bytes, static_cast<uint32_t>(length >> 32));
  StoreBe32(length_bytes + 4, static_cast<uint32_t>(length));
  // Update увеличил бы счётчик, поэтому последний блок обрабатываем сами.
  std::memcpy(buffer_.data() + buffered_, length_bytes, 8);
  ProcessBlock(buffer_.data());

  Digest digest{};
  for (size_t i = 0; i < 5; ++i) StoreBe32(digest.data() + i * 4, state_[i]);
  return digest;
}

Sha1::Digest Sha1::Compute(const void* data, size_t size) {
  Sha1 hash;
  hash.Update(data, size);
  return hash.Finish();
}

// --------------------------------------------------------------------------

HmacSha1::HmacSha1(const void* key, size_t key_size) {
  std::array<uint8_t, Sha1::kBlockSize> key_block{};

  // Ключ длиннее блока заменяется своим хешем, короткий дополняется нулями.
  if (key_size > Sha1::kBlockSize) {
    const Sha1::Digest hashed = Sha1::Compute(key, key_size);
    std::memcpy(key_block.data(), hashed.data(), hashed.size());
  } else if (key_size != 0) {
    std::memcpy(key_block.data(), key, key_size);
  }

  std::array<uint8_t, Sha1::kBlockSize> inner_pad{};
  for (size_t i = 0; i < Sha1::kBlockSize; ++i) {
    inner_pad[i] = static_cast<uint8_t>(key_block[i] ^ 0x36);
    outer_pad_[i] = static_cast<uint8_t>(key_block[i] ^ 0x5C);
  }

  inner_.Update(inner_pad.data(), inner_pad.size());
}

void HmacSha1::Update(const void* data, size_t size) {
  inner_.Update(data, size);
}

HmacSha1::Digest HmacSha1::Finish() {
  const Sha1::Digest inner_digest = inner_.Finish();

  Sha1 outer;
  outer.Update(outer_pad_.data(), outer_pad_.size());
  outer.Update(inner_digest.data(), inner_digest.size());
  return outer.Finish();
}

HmacSha1::Digest HmacSha1::Compute(const void* key, size_t key_size,
                                   const void* data, size_t size) {
  HmacSha1 mac(key, key_size);
  mac.Update(data, size);
  return mac.Finish();
}

// --------------------------------------------------------------------------

void Pbkdf2HmacSha1(const void* password, size_t password_size,
                    const void* salt, size_t salt_size, uint32_t iterations,
                    uint8_t* output, size_t output_size) {
  size_t produced = 0;
  uint32_t block_index = 1;

  while (produced < output_size) {
    // Первый проход считается от соли с номером блока, остальные — от
    // предыдущего результата.
    uint8_t counter[4];
    StoreBe32(counter, block_index);

    HmacSha1 first(password, password_size);
    first.Update(salt, salt_size);
    first.Update(counter, sizeof(counter));
    Sha1::Digest current = first.Finish();

    Sha1::Digest accumulated = current;
    for (uint32_t i = 1; i < iterations; ++i) {
      current = HmacSha1::Compute(password, password_size, current.data(),
                                  current.size());
      for (size_t k = 0; k < accumulated.size(); ++k) {
        accumulated[k] ^= current[k];
      }
    }

    const size_t take = std::min(output_size - produced, accumulated.size());
    std::memcpy(output + produced, accumulated.data(), take);
    produced += take;
    ++block_index;
  }
}

}  // namespace zorcrate
