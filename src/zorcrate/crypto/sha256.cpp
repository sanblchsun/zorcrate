#include "sha256.h"

#include <cstring>

namespace zorcrate {
namespace {

// Дробные части кубических корней первых 64 простых чисел.
constexpr uint32_t kRoundConstants[64] = {
    0x428A2F98, 0x71374491, 0xB5C0FBCF, 0xE9B5DBA5, 0x3956C25B, 0x59F111F1,
    0x923F82A4, 0xAB1C5ED5, 0xD807AA98, 0x12835B01, 0x243185BE, 0x550C7DC3,
    0x72BE5D74, 0x80DEB1FE, 0x9BDC06A7, 0xC19BF174, 0xE49B69C1, 0xEFBE4786,
    0x0FC19DC6, 0x240CA1CC, 0x2DE92C6F, 0x4A7484AA, 0x5CB0A9DC, 0x76F988DA,
    0x983E5152, 0xA831C66D, 0xB00327C8, 0xBF597FC7, 0xC6E00BF3, 0xD5A79147,
    0x06CA6351, 0x14292967, 0x27B70A85, 0x2E1B2138, 0x4D2C6DFC, 0x53380D13,
    0x650A7354, 0x766A0ABB, 0x81C2C92E, 0x92722C85, 0xA2BFE8A1, 0xA81A664B,
    0xC24B8B70, 0xC76C51A3, 0xD192E819, 0xD6990624, 0xF40E3585, 0x106AA070,
    0x19A4C116, 0x1E376C08, 0x2748774C, 0x34B0BCB5, 0x391C0CB3, 0x4ED8AA4A,
    0x5B9CCA4F, 0x682E6FF3, 0x748F82EE, 0x78A5636F, 0x84C87814, 0x8CC70208,
    0x90BEFFFA, 0xA4506CEB, 0xBEF9A3F7, 0xC67178F2};

uint32_t RotateRight(uint32_t value, unsigned count) {
  return (value >> count) | (value << (32 - count));
}

}  // namespace

void Sha256::Reset() {
  // Дробные части квадратных корней первых восьми простых чисел.
  state_ = {0x6A09E667, 0xBB67AE85, 0x3C6EF372, 0xA54FF53A,
            0x510E527F, 0x9B05688C, 0x1F83D9AB, 0x5BE0CD19};
  buffered_ = 0;
  total_bits_ = 0;
}

void Sha256::ProcessBlock(const uint8_t* block) {
  uint32_t words[64];
  for (unsigned i = 0; i < 16; ++i) {
    words[i] = (static_cast<uint32_t>(block[i * 4]) << 24) |
               (static_cast<uint32_t>(block[i * 4 + 1]) << 16) |
               (static_cast<uint32_t>(block[i * 4 + 2]) << 8) |
               static_cast<uint32_t>(block[i * 4 + 3]);
  }
  for (unsigned i = 16; i < 64; ++i) {
    const uint32_t s0 = RotateRight(words[i - 15], 7) ^
                        RotateRight(words[i - 15], 18) ^ (words[i - 15] >> 3);
    const uint32_t s1 = RotateRight(words[i - 2], 17) ^
                        RotateRight(words[i - 2], 19) ^ (words[i - 2] >> 10);
    words[i] = words[i - 16] + s0 + words[i - 7] + s1;
  }

  uint32_t a = state_[0], b = state_[1], c = state_[2], d = state_[3];
  uint32_t e = state_[4], f = state_[5], g = state_[6], h = state_[7];

  for (unsigned i = 0; i < 64; ++i) {
    const uint32_t s1 =
        RotateRight(e, 6) ^ RotateRight(e, 11) ^ RotateRight(e, 25);
    const uint32_t choice = (e & f) ^ (~e & g);
    const uint32_t temp1 = h + s1 + choice + kRoundConstants[i] + words[i];
    const uint32_t s0 =
        RotateRight(a, 2) ^ RotateRight(a, 13) ^ RotateRight(a, 22);
    const uint32_t majority = (a & b) ^ (a & c) ^ (b & c);
    const uint32_t temp2 = s0 + majority;

    h = g; g = f; f = e;
    e = d + temp1;
    d = c; c = b; b = a;
    a = temp1 + temp2;
  }

  state_[0] += a; state_[1] += b; state_[2] += c; state_[3] += d;
  state_[4] += e; state_[5] += f; state_[6] += g; state_[7] += h;
}

void Sha256::Update(const void* data, size_t size) {
  const auto* input = static_cast<const uint8_t*>(data);
  total_bits_ += static_cast<uint64_t>(size) * 8;

  if (buffered_ > 0) {
    const size_t need = kBlockSize - buffered_;
    const size_t take = size < need ? size : need;
    std::memcpy(buffer_.data() + buffered_, input, take);
    buffered_ += take;
    input += take;
    size -= take;
    if (buffered_ < kBlockSize) return;
    ProcessBlock(buffer_.data());
    buffered_ = 0;
  }

  while (size >= kBlockSize) {
    ProcessBlock(input);
    input += kBlockSize;
    size -= kBlockSize;
  }

  if (size > 0) {
    std::memcpy(buffer_.data(), input, size);
    buffered_ = size;
  }
}

Sha256::Digest Sha256::Finish() {
  // Дополнение: единичный бит, нули и длина в битах старшим байтом вперёд.
  const uint64_t length = total_bits_;
  uint8_t padding[kBlockSize * 2] = {0x80};
  const size_t padding_size = (buffered_ < 56) ? (56 - buffered_)
                                               : (120 - buffered_);
  uint8_t tail[8];
  for (int i = 7; i >= 0; --i) {
    tail[7 - static_cast<size_t>(i)] =
        static_cast<uint8_t>(length >> (i * 8));
  }
  Update(padding, padding_size);
  Update(tail, sizeof(tail));

  Digest digest{};
  for (unsigned i = 0; i < 8; ++i) {
    digest[i * 4 + 0] = static_cast<uint8_t>(state_[i] >> 24);
    digest[i * 4 + 1] = static_cast<uint8_t>(state_[i] >> 16);
    digest[i * 4 + 2] = static_cast<uint8_t>(state_[i] >> 8);
    digest[i * 4 + 3] = static_cast<uint8_t>(state_[i]);
  }
  return digest;
}

Sha256::Digest Sha256::Compute(const void* data, size_t size) {
  Sha256 hash;
  hash.Update(data, size);
  return hash.Finish();
}

}  // namespace zorcrate
