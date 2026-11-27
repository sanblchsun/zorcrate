// sha1.h — хеш SHA-1.
//
// Нужен не как средство защиты, а как часть устройства формата: шифрование
// AES в zip выводит ключ через PBKDF2-HMAC-SHA1 и проверяет целостность
// через HMAC-SHA1. Заменить его нельзя — иначе архивы перестанут
// открываться другими программами.
//
// Сам SHA-1 для подписей давно непригоден, но в составе HMAC известные
// атаки на него неприменимы.

#pragma once

#include <array>
#include <cstddef>
#include <cstdint>

namespace zorcrate {

class Sha1 {
 public:
  static constexpr size_t kDigestSize = 20;
  static constexpr size_t kBlockSize = 64;

  using Digest = std::array<uint8_t, kDigestSize>;

  Sha1() { Reset(); }

  void Reset();
  void Update(const void* data, size_t size);
  Digest Finish();

  // Разовое вычисление.
  static Digest Compute(const void* data, size_t size);

 private:
  void ProcessBlock(const uint8_t* block);

  std::array<uint32_t, 5> state_{};
  std::array<uint8_t, kBlockSize> buffer_{};
  size_t buffered_ = 0;
  uint64_t total_bits_ = 0;
};

// Код проверки подлинности на основе хеша (RFC 2104).
class HmacSha1 {
 public:
  static constexpr size_t kDigestSize = Sha1::kDigestSize;
  using Digest = Sha1::Digest;

  HmacSha1(const void* key, size_t key_size);

  void Update(const void* data, size_t size);
  Digest Finish();

  static Digest Compute(const void* key, size_t key_size, const void* data,
                        size_t size);

 private:
  Sha1 inner_;
  std::array<uint8_t, Sha1::kBlockSize> outer_pad_{};
};

// Вывод ключа из пароля (RFC 2898).
//
// Смысл в намеренном замедлении: перебор паролей становится дороже во
// столько раз, сколько задано повторений. В zip с AES их 1000 — значение
// задано форматом и менять его нельзя.
void Pbkdf2HmacSha1(const void* password, size_t password_size,
                    const void* salt, size_t salt_size, uint32_t iterations,
                    uint8_t* output, size_t output_size);

}  // namespace zorcrate
