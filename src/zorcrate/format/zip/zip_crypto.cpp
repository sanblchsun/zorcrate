#include "zip_crypto.h"

#include <algorithm>
#include <cstring>

#include "zorcrate/codec/crc32.h"

#if defined(_WIN32)
#include <windows.h>
#include <bcrypt.h>
#else
#include <cstdio>
#endif

namespace zorcrate::zip {

// --------------------------------------------------------------------------
// Устаревшее шифрование PKWARE
// --------------------------------------------------------------------------

LegacyDecryptor::LegacyDecryptor(const std::string& password) {
  // Начальные значения ключей заданы форматом.
  keys_[0] = 305419896u;
  keys_[1] = 591751049u;
  keys_[2] = 878082192u;

  for (const char c : password) {
    UpdateKeys(static_cast<uint8_t>(c));
  }
}

void LegacyDecryptor::UpdateKeys(uint8_t value) {
  keys_[0] = Crc32UpdateByte(keys_[0], value);
  keys_[1] += keys_[0] & 0xFF;
  keys_[1] = keys_[1] * 134775813u + 1u;
  keys_[2] = Crc32UpdateByte(keys_[2], static_cast<uint8_t>(keys_[1] >> 24));
}

uint8_t LegacyDecryptor::NextKeystreamByte() const {
  const uint32_t temp = (keys_[2] & 0xFFFF) | 2u;
  return static_cast<uint8_t>(((temp * (temp ^ 1u)) >> 8) & 0xFF);
}

Status LegacyDecryptor::Start(const uint8_t header[kHeaderSize],
                              uint8_t check_value) {
  uint8_t decrypted[kHeaderSize];
  std::memcpy(decrypted, header, kHeaderSize);
  Decrypt(decrypted, kHeaderSize);

  // Последний байт заголовка сверяется с известным значением. Совпадение
  // одного байта ещё не доказывает правильность пароля: каждый двести
  // пятьдесят шестой неверный пароль пройдёт эту проверку. Окончательный
  // ответ даст контрольная сумма распакованных данных.
  if (decrypted[kHeaderSize - 1] != check_value) {
    return Fail(Error::kWrongPassword, "неверный пароль");
  }
  return Status::Ok();
}

void LegacyDecryptor::Decrypt(uint8_t* data, size_t size) {
  for (size_t i = 0; i < size; ++i) {
    data[i] = static_cast<uint8_t>(data[i] ^ NextKeystreamByte());
    UpdateKeys(data[i]);
  }
}

// --------------------------------------------------------------------------
// Шифрование WinZip
// --------------------------------------------------------------------------

size_t AesSaltSize(AesStrength strength) {
  switch (strength) {
    case AesStrength::kAes128: return 8;
    case AesStrength::kAes192: return 12;
    case AesStrength::kAes256: return 16;
  }
  return 16;
}

size_t AesKeySize(AesStrength strength) {
  switch (strength) {
    case AesStrength::kAes128: return 16;
    case AesStrength::kAes192: return 24;
    case AesStrength::kAes256: return 32;
  }
  return 32;
}

namespace {

// Выводит из пароля всё необходимое: ключ шифрования, ключ для кода
// целостности и два байта для быстрой проверки пароля.
struct DerivedKeys {
  std::vector<uint8_t> cipher_key;
  std::vector<uint8_t> mac_key;
  uint8_t password_check[2] = {};
};

DerivedKeys DeriveKeys(const std::string& password, AesStrength strength,
                       const uint8_t* salt) {
  const size_t key_size = AesKeySize(strength);
  const size_t salt_size = AesSaltSize(strength);

  std::vector<uint8_t> material(key_size * 2 + 2);
  Pbkdf2HmacSha1(password.data(), password.size(), salt, salt_size,
                 kAesIterations, material.data(), material.size());

  DerivedKeys keys;
  keys.cipher_key.assign(material.begin(), material.begin() +
                                               static_cast<ptrdiff_t>(key_size));
  keys.mac_key.assign(material.begin() + static_cast<ptrdiff_t>(key_size),
                      material.begin() + static_cast<ptrdiff_t>(key_size * 2));
  keys.password_check[0] = material[key_size * 2];
  keys.password_check[1] = material[key_size * 2 + 1];
  return keys;
}

}  // namespace

Status AesDecryptor::Start(const std::string& password, AesStrength strength,
                           const uint8_t* salt,
                           const uint8_t password_check[2]) {
  const DerivedKeys keys = DeriveKeys(password, strength, salt);

  // Быстрая проверка: отсеивает почти все неверные пароли, не читая данных.
  if (keys.password_check[0] != password_check[0] ||
      keys.password_check[1] != password_check[1]) {
    return Fail(Error::kWrongPassword, "неверный пароль");
  }

  ZORCRATE_RETURN_IF_ERROR(
      cipher_.InitForZip(keys.cipher_key.data(), keys.cipher_key.size()));
  mac_ = std::make_unique<HmacSha1>(keys.mac_key.data(), keys.mac_key.size());
  return Status::Ok();
}

void AesDecryptor::Decrypt(uint8_t* data, size_t size) {
  // Код целостности считается от зашифрованных данных, поэтому его нужно
  // обновить до расшифровки.
  mac_->Update(data, size);
  cipher_.Process(data, data, size);
}

Status AesDecryptor::Verify(const uint8_t stored_code[kAesAuthCodeSize]) const {
  const HmacSha1::Digest computed =
      const_cast<HmacSha1*>(mac_.get())->Finish();

  // Сравнение за постоянное время: по времени отказа не должно быть видно,
  // сколько байт совпало.
  uint8_t difference = 0;
  for (size_t i = 0; i < kAesAuthCodeSize; ++i) {
    difference = static_cast<uint8_t>(difference |
                                      (computed[i] ^ stored_code[i]));
  }

  if (difference != 0) {
    return Fail(Error::kCrcMismatch,
                "проверка целостности не пройдена: неверный пароль либо "
                "повреждённые данные");
  }
  return Status::Ok();
}

Status AesEncryptor::Start(const std::string& password, AesStrength strength,
                           std::vector<uint8_t>* salt,
                           uint8_t password_check[2]) {
  if (salt == nullptr) return Fail(Error::kInvalidArgument, "соль не задана");

  salt->resize(AesSaltSize(strength));
  ZORCRATE_RETURN_IF_ERROR(FillRandomBytes(salt->data(), salt->size()));

  const DerivedKeys keys = DeriveKeys(password, strength, salt->data());
  password_check[0] = keys.password_check[0];
  password_check[1] = keys.password_check[1];

  ZORCRATE_RETURN_IF_ERROR(
      cipher_.InitForZip(keys.cipher_key.data(), keys.cipher_key.size()));
  mac_ = std::make_unique<HmacSha1>(keys.mac_key.data(), keys.mac_key.size());
  return Status::Ok();
}

void AesEncryptor::Encrypt(uint8_t* data, size_t size) {
  cipher_.Process(data, data, size);
  // Код целостности считается от зашифрованных данных.
  mac_->Update(data, size);
}

void AesEncryptor::Finish(uint8_t code[kAesAuthCodeSize]) {
  const HmacSha1::Digest digest = mac_->Finish();
  std::memcpy(code, digest.data(), kAesAuthCodeSize);
}

// --------------------------------------------------------------------------
// Случайные числа
// --------------------------------------------------------------------------

Status FillRandomBytes(uint8_t* buffer, size_t size) {
  if (buffer == nullptr || size == 0) return Status::Ok();

#if defined(_WIN32)
  // Системный источник: качество здесь определяет стойкость шифрования,
  // и подменять его собственным генератором нельзя.
  const NTSTATUS status = BCryptGenRandom(
      nullptr, buffer, static_cast<ULONG>(size),
      BCRYPT_USE_SYSTEM_PREFERRED_RNG);
  if (status != 0) {
    return Fail(Error::kInternal,
                "не удалось получить случайные данные от системы");
  }
  return Status::Ok();
#else
  std::FILE* source = std::fopen("/dev/urandom", "rb");
  if (source == nullptr) {
    return Fail(Error::kInternal, "нет доступа к источнику случайных данных");
  }
  const size_t got = std::fread(buffer, 1, size, source);
  std::fclose(source);
  if (got != size) {
    return Fail(Error::kInternal,
                "источник случайных данных вернул меньше запрошенного");
  }
  return Status::Ok();
#endif
}

}  // namespace zorcrate::zip
