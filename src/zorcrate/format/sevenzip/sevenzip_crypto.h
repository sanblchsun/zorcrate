// sevenzip_crypto.h — расшифровка данных в архивах 7z.
//
// Ключ выводится из пароля не хешированием «в один проход», а многократным
// повторением SHA-256 — по умолчанию 524288 раз. Это намеренное
// замедление: оно почти не заметно при открытии одного архива, но делает
// перебор паролей во столько же раз дороже. Число повторений записано в
// самом архиве, и менять его нельзя — иначе ключ получится другим.
//
// Сам шифр — AES-256 в режиме сцепления блоков. Отсюда свойство, важное
// для устройства кода: данные читаются только подряд, с начала потока.

#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "zorcrate/io/stream.h"
#include "zorcrate/zorcrate_status.h"

namespace zorcrate::sevenzip {

// Разобранные свойства шифрования из заголовка архива.
struct AesProperties {
  uint32_t cycles_power = 19;     // повторений: 1 << cycles_power
  std::vector<uint8_t> salt;
  std::vector<uint8_t> iv;        // дополняется нулями до размера блока
};

Result<AesProperties> ParseAesProperties(const uint8_t* data, size_t size);

// Вывод ключа. Пароль переводится в UTF-16 с младшим байтом вперёд: именно
// в таком виде его хеширует 7-Zip.
Result<std::vector<uint8_t>> DeriveAesKey(const std::string& password,
                                          const AesProperties& properties);

// Поток, расшифровывающий данные по мере чтения.
Result<ReaderPtr> CreateAesReader(Reader* source, const AesProperties& properties,
                                  const std::vector<uint8_t>& key);

}  // namespace zorcrate::sevenzip
