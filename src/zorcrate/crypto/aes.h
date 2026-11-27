// aes.h — шифр AES в режимах счётчика (CTR) и сцепления блоков (CBC).
//
// Два режима нужны потому, что их выбрали авторы двух форматов: zip с
// шифрованием WinZip использует счётчик, 7z — сцепление блоков.
//
// Разница существенна для устройства кода. В режиме счётчика расшифровка
// устроена так же, как шифрование, и обратное преобразование блока не
// нужно вовсе. В режиме сцепления оно необходимо, поэтому здесь есть и
// прямое, и обратное.
//
// Ограничение, о котором стоит знать: реализация табличная, а значит время
// её работы зависит от содержимого кэша процессора. Для архиватора,
// который шифрует локальные файлы, это не создаёт угрозы, но для защиты
// сетевого обмена такую реализацию брать нельзя.

#pragma once

#include <array>
#include <cstddef>
#include <cstdint>

#include "../zorcrate_status.h"

namespace zorcrate {

class Aes {
 public:
  static constexpr size_t kBlockSize = 16;

  // Длина ключа: 16, 24 или 32 байта.
  Status SetKey(const uint8_t* key, size_t key_size);

  void EncryptBlock(const uint8_t input[kBlockSize],
                    uint8_t output[kBlockSize]) const;

  // Обратное преобразование: нужно только для режима сцепления блоков.
  void DecryptBlock(const uint8_t input[kBlockSize],
                    uint8_t output[kBlockSize]) const;

 private:
  // Развёрнутый ключ: по четыре слова на раунд плюс начальный.
  std::array<uint32_t, 60> round_keys_{};
  unsigned rounds_ = 0;
};

// Поточное шифрование в режиме счётчика.
class AesCtr {
 public:
  AesCtr() = default;

  // counter — начальное значение счётчика, 16 байт.
  Status Init(const uint8_t* key, size_t key_size,
              const uint8_t counter[Aes::kBlockSize]);

  // Преобразует данные порциями любого размера; состояние сохраняется
  // между вызовами, поэтому поток можно обрабатывать по кускам.
  void Process(const uint8_t* input, uint8_t* output, size_t size);

  // Вариант для zip: счётчик — 16-байтовое число, младшие байты впереди,
  // отсчёт начинается с единицы.
  Status InitForZip(const uint8_t* key, size_t key_size);

 private:
  void NextKeystreamBlock();

  Aes cipher_;
  std::array<uint8_t, Aes::kBlockSize> counter_{};
  std::array<uint8_t, Aes::kBlockSize> keystream_{};
  size_t keystream_used_ = Aes::kBlockSize;
  bool little_endian_counter_ = false;
};

// Расшифровка в режиме сцепления блоков.
//
// Каждый блок перед расшифровкой складывается по модулю два с предыдущим
// зашифрованным блоком, а самый первый — с начальным значением из архива.
// Поэтому данные можно читать только подряд, с начала потока.
class AesCbcDecryptor {
 public:
  Status Init(const uint8_t* key, size_t key_size,
              const uint8_t iv[Aes::kBlockSize]);

  // size обязан быть кратен размеру блока: шифр работает только целыми
  // блоками, и формат это обеспечивает дополнением.
  Status Process(const uint8_t* input, uint8_t* output, size_t size);

 private:
  Aes cipher_;
  std::array<uint8_t, Aes::kBlockSize> previous_{};
};

}  // namespace zorcrate
