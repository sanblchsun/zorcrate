#include "aes.h"

#include <algorithm>
#include <cstring>

namespace zorcrate {
namespace {

// Таблица замены, заданная стандартом FIPS-197.
constexpr uint8_t kSBox[256] = {
    0x63, 0x7C, 0x77, 0x7B, 0xF2, 0x6B, 0x6F, 0xC5, 0x30, 0x01, 0x67, 0x2B,
    0xFE, 0xD7, 0xAB, 0x76, 0xCA, 0x82, 0xC9, 0x7D, 0xFA, 0x59, 0x47, 0xF0,
    0xAD, 0xD4, 0xA2, 0xAF, 0x9C, 0xA4, 0x72, 0xC0, 0xB7, 0xFD, 0x93, 0x26,
    0x36, 0x3F, 0xF7, 0xCC, 0x34, 0xA5, 0xE5, 0xF1, 0x71, 0xD8, 0x31, 0x15,
    0x04, 0xC7, 0x23, 0xC3, 0x18, 0x96, 0x05, 0x9A, 0x07, 0x12, 0x80, 0xE2,
    0xEB, 0x27, 0xB2, 0x75, 0x09, 0x83, 0x2C, 0x1A, 0x1B, 0x6E, 0x5A, 0xA0,
    0x52, 0x3B, 0xD6, 0xB3, 0x29, 0xE3, 0x2F, 0x84, 0x53, 0xD1, 0x00, 0xED,
    0x20, 0xFC, 0xB1, 0x5B, 0x6A, 0xCB, 0xBE, 0x39, 0x4A, 0x4C, 0x58, 0xCF,
    0xD0, 0xEF, 0xAA, 0xFB, 0x43, 0x4D, 0x33, 0x85, 0x45, 0xF9, 0x02, 0x7F,
    0x50, 0x3C, 0x9F, 0xA8, 0x51, 0xA3, 0x40, 0x8F, 0x92, 0x9D, 0x38, 0xF5,
    0xBC, 0xB6, 0xDA, 0x21, 0x10, 0xFF, 0xF3, 0xD2, 0xCD, 0x0C, 0x13, 0xEC,
    0x5F, 0x97, 0x44, 0x17, 0xC4, 0xA7, 0x7E, 0x3D, 0x64, 0x5D, 0x19, 0x73,
    0x60, 0x81, 0x4F, 0xDC, 0x22, 0x2A, 0x90, 0x88, 0x46, 0xEE, 0xB8, 0x14,
    0xDE, 0x5E, 0x0B, 0xDB, 0xE0, 0x32, 0x3A, 0x0A, 0x49, 0x06, 0x24, 0x5C,
    0xC2, 0xD3, 0xAC, 0x62, 0x91, 0x95, 0xE4, 0x79, 0xE7, 0xC8, 0x37, 0x6D,
    0x8D, 0xD5, 0x4E, 0xA9, 0x6C, 0x56, 0xF4, 0xEA, 0x65, 0x7A, 0xAE, 0x08,
    0xBA, 0x78, 0x25, 0x2E, 0x1C, 0xA6, 0xB4, 0xC6, 0xE8, 0xDD, 0x74, 0x1F,
    0x4B, 0xBD, 0x8B, 0x8A, 0x70, 0x3E, 0xB5, 0x66, 0x48, 0x03, 0xF6, 0x0E,
    0x61, 0x35, 0x57, 0xB9, 0x86, 0xC1, 0x1D, 0x9E, 0xE1, 0xF8, 0x98, 0x11,
    0x69, 0xD9, 0x8E, 0x94, 0x9B, 0x1E, 0x87, 0xE9, 0xCE, 0x55, 0x28, 0xDF,
    0x8C, 0xA1, 0x89, 0x0D, 0xBF, 0xE6, 0x42, 0x68, 0x41, 0x99, 0x2D, 0x0F,
    0xB0, 0x54, 0xBB, 0x16};

// Константы раундов для развёртывания ключа.
constexpr uint8_t kRcon[11] = {0x00, 0x01, 0x02, 0x04, 0x08, 0x10,
                               0x20, 0x40, 0x80, 0x1B, 0x36};

uint32_t RotateWordLeft(uint32_t word) {
  return (word << 8) | (word >> 24);
}

uint32_t SubstituteWord(uint32_t word) {
  return (static_cast<uint32_t>(kSBox[(word >> 24) & 0xFF]) << 24) |
         (static_cast<uint32_t>(kSBox[(word >> 16) & 0xFF]) << 16) |
         (static_cast<uint32_t>(kSBox[(word >> 8) & 0xFF]) << 8) |
         static_cast<uint32_t>(kSBox[word & 0xFF]);
}

// Умножение на 2 в поле, заданном стандартом: сдвиг с приведением по
// неприводимому многочлену.
uint8_t Double(uint8_t value) {
  return static_cast<uint8_t>((value << 1) ^ ((value & 0x80) ? 0x1B : 0x00));
}

uint32_t LoadBe32(const uint8_t* p) {
  return (static_cast<uint32_t>(p[0]) << 24) |
         (static_cast<uint32_t>(p[1]) << 16) |
         (static_cast<uint32_t>(p[2]) << 8) | static_cast<uint32_t>(p[3]);
}

}  // namespace

Status Aes::SetKey(const uint8_t* key, size_t key_size) {
  unsigned key_words = 0;
  switch (key_size) {
    case 16: key_words = 4; rounds_ = 10; break;
    case 24: key_words = 6; rounds_ = 12; break;
    case 32: key_words = 8; rounds_ = 14; break;
    default:
      return Fail(Error::kInvalidArgument,
                  "длина ключа AES должна быть 16, 24 или 32 байта, задано " +
                      std::to_string(key_size));
  }

  for (unsigned i = 0; i < key_words; ++i) {
    round_keys_[i] = LoadBe32(key + i * 4);
  }

  const unsigned total_words = 4 * (rounds_ + 1);
  for (unsigned i = key_words; i < total_words; ++i) {
    uint32_t temp = round_keys_[i - 1];

    if (i % key_words == 0) {
      temp = SubstituteWord(RotateWordLeft(temp)) ^
             (static_cast<uint32_t>(kRcon[i / key_words]) << 24);
    } else if (key_words > 6 && i % key_words == 4) {
      // Дополнительная замена для ключа в 256 бит.
      temp = SubstituteWord(temp);
    }

    round_keys_[i] = round_keys_[i - key_words] ^ temp;
  }
  return Status::Ok();
}

void Aes::EncryptBlock(const uint8_t input[kBlockSize],
                       uint8_t output[kBlockSize]) const {
  // Состояние хранится как 16 байт по столбцам, как задано стандартом.
  uint8_t state[16];
  std::memcpy(state, input, 16);

  const auto add_round_key = [this, &state](unsigned round) {
    for (unsigned column = 0; column < 4; ++column) {
      const uint32_t key_word = round_keys_[round * 4 + column];
      state[column * 4 + 0] ^= static_cast<uint8_t>(key_word >> 24);
      state[column * 4 + 1] ^= static_cast<uint8_t>(key_word >> 16);
      state[column * 4 + 2] ^= static_cast<uint8_t>(key_word >> 8);
      state[column * 4 + 3] ^= static_cast<uint8_t>(key_word);
    }
  };

  add_round_key(0);

  for (unsigned round = 1; round <= rounds_; ++round) {
    // Замена байтов.
    for (unsigned i = 0; i < 16; ++i) state[i] = kSBox[state[i]];

    // Сдвиг строк: вторая на один байт, третья на два, четвёртая на три.
    uint8_t shifted[16];
    for (unsigned column = 0; column < 4; ++column) {
      for (unsigned row = 0; row < 4; ++row) {
        shifted[column * 4 + row] = state[((column + row) % 4) * 4 + row];
      }
    }
    std::memcpy(state, shifted, 16);

    // Перемешивание столбцов — во всех раундах, кроме последнего.
    if (round != rounds_) {
      for (unsigned column = 0; column < 4; ++column) {
        uint8_t* c = state + column * 4;
        const uint8_t a0 = c[0], a1 = c[1], a2 = c[2], a3 = c[3];
        const uint8_t all = static_cast<uint8_t>(a0 ^ a1 ^ a2 ^ a3);
        c[0] = static_cast<uint8_t>(a0 ^ all ^ Double(a0 ^ a1));
        c[1] = static_cast<uint8_t>(a1 ^ all ^ Double(a1 ^ a2));
        c[2] = static_cast<uint8_t>(a2 ^ all ^ Double(a2 ^ a3));
        c[3] = static_cast<uint8_t>(a3 ^ all ^ Double(a3 ^ a0));
      }
    }

    add_round_key(round);
  }

  std::memcpy(output, state, 16);
}

// --------------------------------------------------------------------------

Status AesCtr::Init(const uint8_t* key, size_t key_size,
                    const uint8_t counter[Aes::kBlockSize]) {
  ZORCRATE_RETURN_IF_ERROR(cipher_.SetKey(key, key_size));
  std::memcpy(counter_.data(), counter, Aes::kBlockSize);
  keystream_used_ = Aes::kBlockSize;
  little_endian_counter_ = false;
  return Status::Ok();
}

Status AesCtr::InitForZip(const uint8_t* key, size_t key_size) {
  ZORCRATE_RETURN_IF_ERROR(cipher_.SetKey(key, key_size));
  // В zip счётчик начинается с единицы и наращивается от младшего байта.
  counter_.fill(0);
  counter_[0] = 1;
  keystream_used_ = Aes::kBlockSize;
  little_endian_counter_ = true;
  return Status::Ok();
}

void AesCtr::NextKeystreamBlock() {
  cipher_.EncryptBlock(counter_.data(), keystream_.data());
  keystream_used_ = 0;

  // Увеличение счётчика на единицу с переносом.
  if (little_endian_counter_) {
    for (size_t i = 0; i < counter_.size(); ++i) {
      if (++counter_[i] != 0) break;
    }
  } else {
    for (size_t i = counter_.size(); i-- > 0;) {
      if (++counter_[i] != 0) break;
    }
  }
}

void AesCtr::Process(const uint8_t* input, uint8_t* output, size_t size) {
  size_t done = 0;
  while (done < size) {
    if (keystream_used_ == Aes::kBlockSize) NextKeystreamBlock();

    const size_t available = Aes::kBlockSize - keystream_used_;
    const size_t chunk = std::min(available, size - done);
    for (size_t i = 0; i < chunk; ++i) {
      output[done + i] =
          static_cast<uint8_t>(input[done + i] ^ keystream_[keystream_used_ + i]);
    }
    keystream_used_ += chunk;
    done += chunk;
  }
}


// --------------------------------------------------------------------------
// Обратное преобразование
// --------------------------------------------------------------------------

namespace {

// Обратная таблица замены строится из прямой: так она заведомо ей
// соответствует, а две сотни чисел, набранные вручную, — хорошее место
// для опечатки, которую не поймает ни один тест, кроме сверки с эталоном.
const uint8_t* InverseSBox() {
  static const auto table = [] {
    std::array<uint8_t, 256> inverse{};
    for (unsigned i = 0; i < 256; ++i) {
      inverse[kSBox[i]] = static_cast<uint8_t>(i);
    }
    return inverse;
  }();
  return table.data();
}

// Умножение в поле, заданном стандартом.
uint8_t Multiply(uint8_t a, uint8_t b) {
  uint8_t result = 0;
  while (b != 0) {
    if ((b & 1) != 0) result ^= a;
    a = Double(a);
    b >>= 1;
  }
  return result;
}

}  // namespace

void Aes::DecryptBlock(const uint8_t input[kBlockSize],
                       uint8_t output[kBlockSize]) const {
  const uint8_t* inverse_sbox = InverseSBox();

  uint8_t state[16];
  std::memcpy(state, input, 16);

  const auto add_round_key = [this, &state](unsigned round) {
    for (unsigned column = 0; column < 4; ++column) {
      const uint32_t key_word = round_keys_[round * 4 + column];
      state[column * 4 + 0] ^= static_cast<uint8_t>(key_word >> 24);
      state[column * 4 + 1] ^= static_cast<uint8_t>(key_word >> 16);
      state[column * 4 + 2] ^= static_cast<uint8_t>(key_word >> 8);
      state[column * 4 + 3] ^= static_cast<uint8_t>(key_word);
    }
  };

  add_round_key(rounds_);

  for (unsigned round = rounds_; round-- > 0;) {
    // Обратный сдвиг строк: вправо на номер строки.
    uint8_t shifted[16];
    for (unsigned column = 0; column < 4; ++column) {
      for (unsigned row = 0; row < 4; ++row) {
        shifted[column * 4 + row] = state[((column + 4 - row) % 4) * 4 + row];
      }
    }
    std::memcpy(state, shifted, 16);

    // Обратная замена байтов.
    for (unsigned i = 0; i < 16; ++i) state[i] = inverse_sbox[state[i]];

    add_round_key(round);

    // Обратное перемешивание столбцов — во всех раундах, кроме последнего.
    if (round != 0) {
      for (unsigned column = 0; column < 4; ++column) {
        uint8_t* c = state + column * 4;
        const uint8_t a0 = c[0], a1 = c[1], a2 = c[2], a3 = c[3];
        c[0] = static_cast<uint8_t>(Multiply(a0, 0x0E) ^ Multiply(a1, 0x0B) ^
                                    Multiply(a2, 0x0D) ^ Multiply(a3, 0x09));
        c[1] = static_cast<uint8_t>(Multiply(a0, 0x09) ^ Multiply(a1, 0x0E) ^
                                    Multiply(a2, 0x0B) ^ Multiply(a3, 0x0D));
        c[2] = static_cast<uint8_t>(Multiply(a0, 0x0D) ^ Multiply(a1, 0x09) ^
                                    Multiply(a2, 0x0E) ^ Multiply(a3, 0x0B));
        c[3] = static_cast<uint8_t>(Multiply(a0, 0x0B) ^ Multiply(a1, 0x0D) ^
                                    Multiply(a2, 0x09) ^ Multiply(a3, 0x0E));
      }
    }
  }

  std::memcpy(output, state, 16);
}

// --------------------------------------------------------------------------

Status AesCbcDecryptor::Init(const uint8_t* key, size_t key_size,
                             const uint8_t iv[Aes::kBlockSize]) {
  ZORCRATE_RETURN_IF_ERROR(cipher_.SetKey(key, key_size));
  std::memcpy(previous_.data(), iv, Aes::kBlockSize);
  return Status::Ok();
}

Status AesCbcDecryptor::Process(const uint8_t* input, uint8_t* output,
                                size_t size) {
  if (size % Aes::kBlockSize != 0) {
    return Fail(Error::kInvalidArgument,
                "длина данных для AES-CBC должна быть кратна размеру блока");
  }

  uint8_t saved[Aes::kBlockSize];
  for (size_t offset = 0; offset < size; offset += Aes::kBlockSize) {
    // Исходный зашифрованный блок понадобится следующему, а выход может
    // указывать на тот же буфер, что и вход.
    std::memcpy(saved, input + offset, Aes::kBlockSize);
    cipher_.DecryptBlock(input + offset, output + offset);
    for (size_t i = 0; i < Aes::kBlockSize; ++i) {
      output[offset + i] ^= previous_[i];
    }
    std::memcpy(previous_.data(), saved, Aes::kBlockSize);
  }
  return Status::Ok();
}

}  // namespace zorcrate
