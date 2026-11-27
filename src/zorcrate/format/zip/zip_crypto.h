// zip_crypto.h — шифрование в архивах ZIP.
//
// В формате сосуществуют два несовместимых способа, и поддержать нужно оба.
//
// 1. Устаревший, от PKWARE. Поточный шифр на основе преобразования CRC,
//    появившийся в 1990 году. Вскрывается за минуты при наличии нескольких
//    килобайт известного содержимого, а при полном переборе коротких
//    паролей — ещё быстрее. Поддерживается только ради чтения старых
//    архивов; создавать такие Zorcrate не будет.
//
// 2. Шифрование WinZip на основе AES. Ключ выводится из пароля через
//    PBKDF2 с тысячей повторений, данные шифруются в режиме счётчика,
//    целостность подтверждается кодом HMAC-SHA1. Это пригодный способ,
//    и именно его Zorcrate применяет при создании архивов.
//
// Важная особенность второго способа: правильность пароля проверяется
// двумя байтами, то есть каждый двухсотпятидесятишеститысячный неверный
// пароль проходит эту проверку. Окончательный ответ даёт только код
// целостности в конце данных.

#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "zorcrate/crypto/aes.h"
#include "zorcrate/crypto/sha1.h"
#include "zorcrate/io/stream.h"
#include "zorcrate/zorcrate_status.h"

namespace zorcrate::zip {

// --------------------------------------------------------------------------
// Устаревшее шифрование PKWARE
// --------------------------------------------------------------------------

class LegacyDecryptor {
 public:
  // Размер заголовка, предшествующего зашифрованным данным.
  static constexpr size_t kHeaderSize = 12;

  explicit LegacyDecryptor(const std::string& password);

  // Проверяет заголовок и готовит шифр к работе.
  //
  // check_value — значение, с которым сверяется последний байт заголовка:
  // старший байт контрольной суммы либо старший байт времени, если размеры
  // вынесены в описатель за данными. Совпадение одного байта означает лишь,
  // что пароль похож на правильный.
  Status Start(const uint8_t header[kHeaderSize], uint8_t check_value);

  void Decrypt(uint8_t* data, size_t size);

 private:
  void UpdateKeys(uint8_t value);
  uint8_t NextKeystreamByte() const;

  uint32_t keys_[3] = {};
};

// --------------------------------------------------------------------------
// Шифрование WinZip на основе AES
// --------------------------------------------------------------------------

// Стойкость, как она записана в дополнительном поле архива.
enum class AesStrength : uint8_t {
  kAes128 = 1,
  kAes192 = 2,
  kAes256 = 3,
};

// Длина соли зависит от выбранной стойкости.
size_t AesSaltSize(AesStrength strength);
size_t AesKeySize(AesStrength strength);

// Длина кода целостности, дописываемого после данных.
constexpr size_t kAesAuthCodeSize = 10;
// Длина поля проверки пароля, идущего сразу за солью.
constexpr size_t kAesPasswordCheckSize = 2;
// Число повторений при выводе ключа задано форматом.
constexpr uint32_t kAesIterations = 1000;

class AesDecryptor {
 public:
  // salt и password_check читаются из начала данных элемента.
  Status Start(const std::string& password, AesStrength strength,
               const uint8_t* salt, const uint8_t password_check[2]);

  void Decrypt(uint8_t* data, size_t size);

  // Сверяет накопленный код целостности с записанным в архиве.
  //
  // Это единственная настоящая проверка: несовпадение означает либо
  // неверный пароль, либо повреждение данных, и отличить одно от другого
  // формат не позволяет.
  Status Verify(const uint8_t stored_code[kAesAuthCodeSize]) const;

 private:
  AesCtr cipher_;
  std::unique_ptr<HmacSha1> mac_;
};

class AesEncryptor {
 public:
  // Соль берётся из источника случайных чисел и возвращается наружу:
  // её нужно записать в архив перед данными.
  Status Start(const std::string& password, AesStrength strength,
               std::vector<uint8_t>* salt, uint8_t password_check[2]);

  void Encrypt(uint8_t* data, size_t size);

  // Код целостности, который дописывается после зашифрованных данных.
  void Finish(uint8_t code[kAesAuthCodeSize]);

 private:
  AesCtr cipher_;
  std::unique_ptr<HmacSha1> mac_;
};

// Источник случайных чисел для соли.
//
// Качество здесь важно: повторная соль при том же пароле даёт одинаковый
// ключевой поток, а в режиме счётчика это полностью раскрывает оба
// зашифрованных файла.
Status FillRandomBytes(uint8_t* buffer, size_t size);

}  // namespace zorcrate::zip
