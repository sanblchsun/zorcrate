// lzma.h — распаковка LZMA и LZMA2.
//
// Сам алгоритм взят из LZMA SDK (общественное достояние): повторять его с
// нуля смысла нет — пользователь сравнивает степень сжатия с 7-Zip, а не
// происхождение кода. Наш здесь только контейнер и увязка с потоками.
//
// Поток вытягивающий: данные читаются из источника по мере надобности. Для
// 7z это обязательно — элементы внутри солид-блока лежат одним потоком, и
// распаковывать блок целиком в память нельзя.

#pragma once

#include <cstdint>
#include <memory>

#include "../io/stream.h"
#include "../zorcrate_status.h"

namespace zorcrate {

class LzmaDecoder : public Reader {
 public:
  enum class Variant {
    kLzma,    // свойства — 5 байт: один байт lc/lp/pb и размер словаря
    kLzma2,   // свойства — один байт: размер словаря
  };

  // unpacked_size — сколько байт должно получиться; в 7z это известно из
  // оглавления, а поток может не иметь признака конца.
  //
  // max_dictionary — предохранитель: размер словаря задаётся заголовком
  // архива, и ничто не мешает объявить там четыре гигабайта.
  static Result<std::unique_ptr<LzmaDecoder>> Create(Reader* source,
                                                     Variant variant,
                                                     const uint8_t* properties,
                                                     size_t properties_size,
                                                     uint64_t unpacked_size,
                                                     uint64_t max_dictionary);

  ~LzmaDecoder() override;

  LzmaDecoder(const LzmaDecoder&) = delete;
  LzmaDecoder& operator=(const LzmaDecoder&) = delete;

  Result<size_t> Read(void* buffer, size_t size) override;

 private:
  struct State;
  explicit LzmaDecoder(std::unique_ptr<State> state);

  std::unique_ptr<State> state_;
};

// Размер словаря, заявленный свойствами. Нужен до создания распаковщика:
// проверить предел дешевле, чем выделить память и упасть.
Result<uint64_t> LzmaDictionarySize(LzmaDecoder::Variant variant,
                                    const uint8_t* properties,
                                    size_t properties_size);

}  // namespace zorcrate
