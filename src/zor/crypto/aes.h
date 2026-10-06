// aes.h — шифр AES в режиме счётчика (CTR).
//
// В zip с шифрованием WinZip применяется именно этот режим. Его свойство,
// важное для устройства кода: расшифровка устроена ровно так же, как
// шифрование — данные складываются по модулю два с потоком, полученным
// шифрованием последовательных значений счётчика. Поэтому обратное
// преобразование блока здесь не реализовано вовсе: оно не нужно, а чем
// меньше кода в шифре, тем меньше в нём места для ошибки.
//
// Ограничение, о котором стоит знать: реализация табличная, а значит время
// её работы зависит от содержимого кэша процессора. Для архиватора,
// который шифрует локальные файлы, это не создаёт угрозы, но для защиты
// сетевого обмена такую реализацию брать нельзя.

#pragma once

#include <array>
#include <cstddef>
#include <cstdint>

#include "../zor_status.h"

namespace zor {

class Aes {
 public:
  static constexpr size_t kBlockSize = 16;

  // Длина ключа: 16, 24 или 32 байта.
  Status SetKey(const uint8_t* key, size_t key_size);

  void EncryptBlock(const uint8_t input[kBlockSize],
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

}  // namespace zor
