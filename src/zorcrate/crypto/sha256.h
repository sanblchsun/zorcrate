// sha256.h — хеш SHA-256.
//
// Нужен как часть устройства формата 7z: шифрование AES выводит там ключ
// многократным хешированием пароля с солью. Количество повторений задаётся
// архивом и по умолчанию равно 524288 — это намеренное замедление, чтобы
// перебор паролей обходился дорого.

#pragma once

#include <array>
#include <cstddef>
#include <cstdint>

namespace zorcrate {

class Sha256 {
 public:
  static constexpr size_t kDigestSize = 32;
  static constexpr size_t kBlockSize = 64;

  using Digest = std::array<uint8_t, kDigestSize>;

  Sha256() { Reset(); }

  void Reset();
  void Update(const void* data, size_t size);
  Digest Finish();

  // Разовое вычисление.
  static Digest Compute(const void* data, size_t size);

 private:
  void ProcessBlock(const uint8_t* block);

  std::array<uint32_t, 8> state_{};
  std::array<uint8_t, kBlockSize> buffer_{};
  size_t buffered_ = 0;
  uint64_t total_bits_ = 0;
};

}  // namespace zorcrate
